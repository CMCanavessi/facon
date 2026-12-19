// =============================================================================
// Last modified: 2026-11-12 13:50
// tt.cpp -- Transposition Table implementation
//
// Facon 1.0 -- Oxido
//   - Initial implementation: resize() (the table rounded down to a power of
//     two entries, indexed with a bit mask), clear(), store() -- always
//     replacing the slot's entry, and keeping the stored move when the new
//     result has none for the same position --, probe() with the full hash
//     verified, probe_move() and hashfull() (a sample of the first 1000
//     entries).
//
// Facon 1.4 -- Hoja
//   - Depth-preferred replacement: store() now refuses to overwrite a deeper
//     entry for a different position. Only overwrites if the slot is empty,
//     the hash matches (same position, newer data), or the new depth >=
//     the stored depth. Prevents shallow searches from evicting expensive
//     deep results.
//
// Facon 1.5 -- Espiga
//   - Generation-based aging: store() and probe() now use a generation
//     counter to identify stale entries. The counter advances once per
//     Search::go() via new_search(). store() may now replace an entry even
//     if the new depth is shallower, provided the stored entry is from a
//     generation that is sufficiently old. probe() refreshes the generation
//     of a hit entry to keep it from being aged out while still useful.
//     hashfull() now reports only entries from the current generation.
//
// Facon 1.7 -- Filo
//   - resize() hardened. Pipeline, in order: the request is clamped to
//     [HASH_MIN_MB, HASH_MAX_MB] (defense in depth -- the UCI parser clamps
//     first and reports to the user), capped so that at least
//     HASH_RAM_RESERVE_MB of physical RAM stays free (a table that lands in
//     swap turns TT probes into disk seeks), rounded down to a power of two,
//     and only then allocated. The old table is freed before the new one is
//     allocated so peak memory never holds both. Allocation uses
//     new(std::nothrow); on failure the size is halved and retried down to
//     a 1 MB floor. No Hash request can terminate the process anymore
//     (previously, an unsatisfiable size aborted via std::terminate under
//     -fno-exceptions). mb_ now records the size actually allocated, so
//     print_info() reports the truth (it used to echo the request even
//     when the table was rounded down).
//   - available_physical_mb(): new file-local helper reading MemAvailable
//     on Linux and GlobalMemoryStatusEx() on Windows. Returns 0 when it
//     cannot tell, in which case no RAM cap is applied.
//   - Size adjustments are reported as UCI "info string Hash ..." lines on
//     stdout (rounding, RAM cap, allocation fallback).
//   - store() carries the node's static evaluation into the entry
//     (entry.eval, EVAL_NONE for in-check nodes); the stored move shrank
//     to 16 bits (entry.move16) to make room without growing the entry.
//     Move preservation on same-hash refresh uses best_move().
//
// Facon 1.8 -- Cabo
//   - resize() gives the table exactly the size requested. The cap to the
//     available physical RAM is gone, with its reserve, the helper that
//     read the RAM (available_physical_mb()) and its "exceeds available
//     RAM" message; so is the halving on allocation failure, with its
//     "allocation failed, reduced to" message. Whether the machine can
//     hold the table is for whoever configures the engine to decide: if
//     the system refuses the memory, the engine says so and exits, where it
//     used to fall back to ever smaller tables (and if even 1 MB failed,
//     keep none and crash at the first probe). Without the cap, re-sending
//     a large Hash value no longer makes the size oscillate: the cap
//     measured the RAM with the old table still allocated, so each re-send
//     -- several GUIs re-send the option before every game -- cut the table
//     down or grew it back.
//   - A resize that lands on the current size only clears the table in
//     place: same result (all entries empty, generation 0), without
//     returning the memory to the system and claiming it again.
//   - The members start empty before the first resize(), which now reads
//     the current size (default member initializers in tt.h, since the
//     bucket rebuild below).
//   - The table is rebuilt on buckets (tt.h has the design):
//       * store() and probe() work on the four entries of a key's bucket.
//         An entry is read and written as two relaxed atomic 64-bit words
//         (load_word(), store_word()), its data and its key XOR its data,
//         and an entry is accepted only when the two give back the key.
//         Same position, empty entry and least valuable entry decide where
//         a store goes; store() returns which it was.
//       * The data word packs the fields (layout below); the generation
//         and bound byte keeps its 1.5 layout in the top 8 bits.
//       * probe() writes only when it moves an entry of an earlier search
//         to the current generation.
//       * store() clamps the evaluation into the 16-bit field, keeping
//         EVAL_NONE apart, and the depth to TT_DEPTH_MAX.
//       * resize() uses the size requested: no rounding down to a power of
//         two, so its "not a power of two" message is gone.
//       * allocate(): the table starts on a cache line -- on Linux on a
//         2 MB boundary, with huge pages requested from the kernel -- and
//         is zeroed by clear() rather than by value-initialization, so
//         that the huge-page advice comes before the pages are touched.
//       * print_info() reports the entries and the buckets.
//   - The clear is deferred and shared among the search threads (tt.h):
//     allocate() no longer zeroes the table and resize() marks it to be
//     cleared instead; clear_part() zeroes one thread's part, in whole 2 MB
//     blocks, and clear_done() completes the clear. clear() keeps clearing
//     everything at once.
//
// Facon 1.9 -- Vaina
//   - Header only: the 1.0 section, which this file lacked, added. The code
//     is unchanged.
// =============================================================================

#include "tt.h"
#include <algorithm> // std::clamp(), std::min()
#include <cstdint>   // uintptr_t in allocate()
#include <cstdlib>   // std::exit() in resize()
#include <cstring>   // std::memset() in clear() and clear_part()
#include <iostream>
#include <new>       // std::nothrow

#if defined(__linux__)
#include <sys/mman.h> // madvise() in allocate()
#endif

// Global TT instance
TranspositionTable TT;

// =============================================================================
// ENTRY LAYOUT
// =============================================================================
// The 64-bit data word of an entry:
//
//   bits  0-15  move        (the engine's Move uses exactly bits 0..15:
//                            from | to<<6 | type<<12 | promo<<14, types.h)
//   bits 16-31  score       (int16, mate scores relative to the TT)
//   bits 32-47  eval        (int16, raw static evaluation; EVAL_NONE in check)
//   bits 48-55  depth       (0..TT_DEPTH_MAX)
//   bits 56-57  bound       (BoundType)
//   bits 58-63  generation  (6 bits, wraps at 64)
//
// The top byte is the generation and bound byte of 1.5: GGGGGG BB. An empty
// entry is all zeros, so its bound reads BOUND_NONE.

constexpr int SCORE_SHIFT     = 16;
constexpr int EVAL_SHIFT      = 32;
constexpr int DEPTH_SHIFT     = 48;
constexpr int BOUND_SHIFT     = 56;
constexpr int GEN_SHIFT       = 58;
constexpr uint64_t GEN_MASK   = 0x3F;  // 6 bits of generation: 64 values
constexpr uint64_t BOUND_MASK = 0x3;   // 2 bits of bound: 4 values

// 64 generations are enough: a generation is one search, and the age
// arithmetic below is modular, so the wrap from 63 to 0 needs no care. An
// entry would have to survive 64 searches untouched to look young again,
// and an entry that old is the first to be replaced long before.

// Packs the fields into a data word. score is already relative to the TT
// (score_to_tt()); eval and depth are already within their fields (store()).
static inline uint64_t pack(Move move, Score score, Score eval, int depth,
                            BoundType bound, uint8_t generation) {
    return  uint64_t(uint16_t(move))
         | (uint64_t(uint16_t(int16_t(score))) << SCORE_SHIFT)
         | (uint64_t(uint16_t(int16_t(eval)))  << EVAL_SHIFT)
         | (uint64_t(uint8_t(depth))           << DEPTH_SHIFT)
         | (uint64_t(bound)                    << BOUND_SHIFT)
         | (uint64_t(generation & GEN_MASK)    << GEN_SHIFT);
}

// The fields of a data word. MOVE_NONE round-trips as 0.
static inline Move      move_of(uint64_t d)  { return Move(uint16_t(d)); }
static inline Score     score_of(uint64_t d) { return Score(int16_t(uint16_t(d >> SCORE_SHIFT))); }
static inline Score     eval_of(uint64_t d)  { return Score(int16_t(uint16_t(d >> EVAL_SHIFT))); }
static inline int       depth_of(uint64_t d) { return int(uint8_t(d >> DEPTH_SHIFT)); }
static inline BoundType bound_of(uint64_t d) { return BoundType((d >> BOUND_SHIFT) & BOUND_MASK); }
static inline uint8_t   gen_of(uint64_t d)   { return uint8_t((d >> GEN_SHIFT) & GEN_MASK); }

// The same data word in another generation.
static inline uint64_t with_generation(uint64_t d, uint8_t generation) {
    return (d & ~(GEN_MASK << GEN_SHIFT))
         | (uint64_t(generation & GEN_MASK) << GEN_SHIFT);
}

// =============================================================================
// WORD ACCESS
// =============================================================================
// Every read and write of an entry word during a search goes through these:
// relaxed atomic accesses (GCC/Clang builtins on plain 64-bit words). They
// compile to ordinary loads and stores on x86-64 -- an aligned 64-bit access
// is indivisible there anyway -- but they tell the compiler, and
// ThreadSanitizer, that other threads may read and write the same word, so
// that sharing the table between search threads is not a data race. No
// ordering is needed between the two words: the XOR check catches any mix
// (TTEntry, tt.h). clear() and clear_part() zero the words directly, with no
// search running.

static inline uint64_t load_word(const uint64_t& word) {
    return __atomic_load_n(&word, __ATOMIC_RELAXED);
}

static inline void store_word(uint64_t& word, uint64_t value) {
    __atomic_store_n(&word, value, __ATOMIC_RELAXED);
}

// Writes an entry: the data, then the key folded into it.
static inline void write_entry(TTEntry& e, uint64_t key, uint64_t data) {
    store_word(e.data, data);
    store_word(e.key, key ^ data);
}

// =============================================================================
// ALLOCATION
// =============================================================================
// Where the table starts. A bucket must start on a cache line, so the table
// starts at least on a 64-byte boundary (alignof(TTBucket)). On Linux it
// starts on a 2 MB boundary instead, the size of a huge page, and madvise()
// asks the kernel to back it with huge pages: the processor caches address
// translations in its TLB, and with 4 KB pages a table of several gigabytes
// makes nearly every probe miss it as well as the data cache. Windows grants
// large pages only to a process the user has given a privilege, so there the
// table keeps normal pages.
#if defined(__linux__)
constexpr uint64_t TABLE_ALIGNMENT = 2 * 1024 * 1024;
#else
constexpr uint64_t TABLE_ALIGNMENT = alignof(TTBucket);
#endif

bool TranspositionTable::allocate(uint64_t mb) {
    const uint64_t bytes = mb * 1024 * 1024;

    // Room for the table plus the alignment, so an aligned start always fits
    // inside. Not value-initialized: the clear the caller asks for zeroes
    // the table later, after the huge-page advice, and the slack before the
    // aligned start is never used. Until then the system has only reserved
    // the pages: it provides each one when it is first written.
    unsigned char* raw = new (std::nothrow) unsigned char[bytes + TABLE_ALIGNMENT];
    if (!raw)
        return false;

    const uintptr_t start = (reinterpret_cast<uintptr_t>(raw) + TABLE_ALIGNMENT - 1)
                          & ~uintptr_t(TABLE_ALIGNMENT - 1);

#if defined(__linux__)
    // Advice, not a request that can fail the allocation: if huge pages are
    // disabled or unavailable, the table keeps normal pages. It is given
    // before the clear first touches the pages, which is when the kernel
    // picks their size -- and, on a machine with several memory nodes, the
    // node of each page: the one of the thread that writes it first.
    (void)madvise(reinterpret_cast<void*>(start), bytes, MADV_HUGEPAGE);
#endif

    memory_.reset(raw);
    buckets_      = reinterpret_cast<TTBucket*>(start);
    bucket_count_ = bytes / sizeof(TTBucket);
    mb_           = int(mb);
    return true;
}

// =============================================================================
// CONSTRUCTOR / RESIZE
// =============================================================================

TranspositionTable::TranspositionTable(int mb) {
    // No table yet (the members start empty, tt.h): resize() allocates the
    // first one.
    resize(mb, /*silent=*/true);
}

void TranspositionTable::resize(int mb, bool silent) {
    // Defense in depth: cmd_setoption() clamps and reports out-of-range
    // values before calling us, but no caller -- present or future -- gets
    // to reintroduce an out-of-range size. Silent by design: user-facing
    // range messages belong to the parser, which knows what the user typed.
    if (mb < HASH_MIN_MB) mb = HASH_MIN_MB;
    if (mb > HASH_MAX_MB) mb = HASH_MAX_MB;

    if (memory_ && mb == mb_) {
        // Same size as the table already allocated: it is only cleared, in
        // place, by the clear marked below. The result is the same as a
        // fresh allocation (every entry empty, generation 0) without handing
        // the memory back to the system and claiming it again.
    } else {
        // Free the old table BEFORE allocating the new one, so peak memory
        // never holds both tables at once. With large tables this is the
        // difference between a resize that fits and one that fails: growing
        // from 8 GB to 16 GB must not require 24 GB.
        memory_.reset();
        buckets_      = nullptr;
        bucket_count_ = 0;
        mb_           = 0;

        // The table gets exactly the size requested. Whether the machine
        // can hold it, next to everything else running on it, is for
        // whoever configures the engine to decide -- the user, the GUI, the
        // tester, the tournament -- not for the engine, which does not
        // second-guess the value. If the system refuses the memory, the
        // engine says so and exits, rather than play on with a table it was
        // not asked for; printed whatever 'silent' says, since it is the
        // last thing the engine prints. allocate() uses new(std::nothrow):
        // under -fno-exceptions an ordinary failed allocation would call
        // std::terminate() and abort without a word.
        //
        // The system refuses only what it can tell it cannot provide.
        // Linux, by default, refuses a request larger than its RAM and swap
        // together, or than the process's address-space limit (ulimit -v),
        // and grants anything smaller, even memory that is not free: if it
        // runs short later, it kills a process -- this one or another --
        // when the clear first writes the pages, and no program can catch
        // that. Windows refuses what exceeds its RAM and page file together,
        // and pages the rest out to disk.
        if (!allocate(uint64_t(mb))) {
            std::cout << "info string Hash " << mb
                      << " MB could not be allocated (not enough memory), exiting\n"
                      << std::flush;
            std::exit(EXIT_FAILURE);
        }
    }

    // Either way the table is zeroed by the clear this asks for: at
    // "isready" or before the next search, by every search thread
    // (Search::clear_tt_if_pending()), or by clear().
    clear_pending_ = true;

    // Diagnostic output goes to stderr -- stdout is reserved for UCI protocol.
    // Suppressed with silent=true: during initial construction, because
    // global objects are constructed before main() runs, before the banner
    // is printed; and by bench, whose size changes are its own business.
    if (!silent)
        print_info();
}

void TranspositionTable::clear() {
    // No search is running (the callers stop it and wait for it first), so
    // the words are zeroed directly rather than through store_word().
    std::memset(buckets_, 0, bucket_count_ * sizeof(TTBucket));
    clear_done();
}

// One part of the deferred clear, for one search thread. The table is cut
// into blocks of 2 MB, the size of a huge page, and each of the 'parts'
// parts gets the same number of whole blocks, rounded up, so that no two
// threads write the same page first and the last parts may get fewer
// blocks or none (a 16 MB table has 8 blocks for any number of threads).
// On Linux the table starts on a 2 MB boundary (allocate()), so the blocks
// are its huge pages; elsewhere the cut is only a convenient size. Like
// clear(), it writes the words directly: no search is running.
void TranspositionTable::clear_part(int part, int parts) {
    constexpr uint64_t BLOCK = 2 * 1024 * 1024;

    const uint64_t bytes     = bucket_count_ * sizeof(TTBucket);
    const uint64_t blocks    = (bytes + BLOCK - 1) / BLOCK;
    const uint64_t per_part  = (blocks + uint64_t(parts) - 1) / uint64_t(parts);
    const uint64_t begin     = std::min(bytes, uint64_t(part) * per_part * BLOCK);
    const uint64_t end       = std::min(bytes, begin + per_part * BLOCK);

    if (end > begin)
        std::memset(reinterpret_cast<unsigned char*>(buckets_) + begin, 0,
                    end - begin);
}

// What completes a clear, after every part (or clear()'s single pass): the
// generation counter restarts (a new game) and the mark is gone.
void TranspositionTable::clear_done() {
    generation_    = 0;
    clear_pending_ = false;
}

// Increment the generation counter. Wraps cyclically at 64 (6-bit field).
// The modular arithmetic in store()'s age computation handles the wrap
// correctly, so we don't need to do anything special when wrapping.
void TranspositionTable::new_search() {
    generation_ = uint8_t((generation_ + 1) & GEN_MASK);
}

// =============================================================================
// STORE
// =============================================================================

TTStore TranspositionTable::store(uint64_t key, Move move, Score score,
                                  Score eval, int depth, BoundType bound,
                                  int ply) {
    // A depth below 0 would wrap to 255 in the 8-bit field and look deeper
    // than anything; the shallowest result a search stores has depth 0.
    assert(depth >= 0);
    assert(bound != BOUND_NONE);

    // Every field within its range (FIELD RANGES, tt.h): the evaluation
    // above EVAL_NONE, which it must never read as, and the depth within
    // 8 bits. Both hold by a wide margin in practice; the clamps make it a
    // guarantee.
    if (eval != Score(EVAL_NONE))
        eval = std::clamp(eval, -Score(INT16_MAX), Score(INT16_MAX));
    depth = std::min(depth, TT_DEPTH_MAX);

    TTBucket& bucket = buckets_[index(key)];

    // The same position, if the bucket holds it: newer data replaces the
    // old, unless the old entry is from this search, deeper by more than
    // TT_SAME_POSITION_MARGIN, and the new result is not exact.
    for (TTEntry& e : bucket.entry) {
        const uint64_t data = load_word(e.data);
        if ((load_word(e.key) ^ data) != key || bound_of(data) == BOUND_NONE)
            continue;

        if (   gen_of(data) == generation_
            && depth_of(data) > depth + TT_SAME_POSITION_MARGIN
            && bound != BOUND_EXACT)
            return TTStore::SAME_KEPT;

        // Move preservation: a result without a best move (a fail-low,
        // BOUND_UPPER) keeps the move already stored for this position.
        if (move == MOVE_NONE)
            move = move_of(data);
        write_entry(e, key, pack(move, score_to_tt(score, ply), eval, depth,
                                 bound, generation_));
        return TTStore::SAME_REPLACED;
    }

    // Another position: the first empty entry, or else the one worth least --
    // its depth minus TT_AGE_WEIGHT plies per search of age. Age is the
    // number of generations since it was written or last probed, modulo 64:
    // if the counter wrapped from 63 to 0 and the entry's is 62, 0 - 62
    // gives 2 after the mask -- correct.
    TTEntry* victim       = nullptr;
    int      victim_worth = 0;
    int      victim_age   = 0;
    for (TTEntry& e : bucket.entry) {
        const uint64_t data = load_word(e.data);
        if (bound_of(data) == BOUND_NONE) {
            write_entry(e, key, pack(move, score_to_tt(score, ply), eval, depth,
                                     bound, generation_));
            return TTStore::EMPTY;
        }
        const int age   = int((generation_ - gen_of(data)) & GEN_MASK);
        const int worth = depth_of(data) - TT_AGE_WEIGHT * age;
        if (!victim || worth < victim_worth) {
            victim       = &e;
            victim_worth = worth;
            victim_age   = age;
        }
    }

    write_entry(*victim, key, pack(move, score_to_tt(score, ply), eval, depth,
                                   bound, generation_));
    return victim_age > 0 ? TTStore::OLDER_SEARCH : TTStore::THIS_SEARCH;
}

// =============================================================================
// PROBE
// =============================================================================

bool TranspositionTable::probe(uint64_t key, TTData& out) {
    TTBucket& bucket = buckets_[index(key)];

    for (TTEntry& e : bucket.entry) {
        // The key folded into the data must give back this key: a different
        // position (whose bucket this also is), an empty entry, and an entry
        // written halfway by two threads all fail here.
        uint64_t data = load_word(e.data);
        if ((load_word(e.key) ^ data) != key || bound_of(data) == BOUND_NONE)
            continue;

        // An entry from an earlier search is moved to the current
        // generation, so that the replacement policy sees it as in use.
        // Only then does the probe write: most hits are already current.
        if (gen_of(data) != generation_) {
            data = with_generation(data, generation_);
            write_entry(e, key, data);
        }

        out.move  = move_of(data);
        out.score = score_of(data);
        out.eval  = eval_of(data);
        out.depth = depth_of(data);
        out.bound = bound_of(data);
        return true;
    }
    return false;
}

// =============================================================================
// PRINT INFO
// =============================================================================

void TranspositionTable::print_info() const {
    std::cerr << "Setting Transposition Table (Hash) size to "
              << mb_ << " MB ("
              << bucket_count_ * TT_BUCKET_ENTRIES << " entries in "
              << bucket_count_ << " buckets of " << TT_BUCKET_ENTRIES << ", "
              << sizeof(TTEntry) << " bytes each)\n";
}

// =============================================================================
// HASHFULL
// =============================================================================
// Sample the first HASHFULL_SAMPLE entries (250 buckets) to estimate table
// occupancy. Returns per-mille (0..1000) for the UCI "info hashfull" field.
// The smallest table, 1 MB, has 16,384 buckets, so the sample always fits.
//
// Counts only entries from the CURRENT generation. This makes the value a
// meaningful indicator of how much of the TT contains data relevant to the
// search in progress -- entries from previous moves of the same game (still
// physically in the table but stale) are not counted.

constexpr int HASHFULL_SAMPLE = 1000;  // Entries; the UCI field is per mille

int TranspositionTable::hashfull() const {
    const uint64_t buckets = std::min(bucket_count_,
                                      uint64_t(HASHFULL_SAMPLE / TT_BUCKET_ENTRIES));
    int used = 0;
    for (uint64_t b = 0; b < buckets; b++) {
        for (const TTEntry& e : buckets_[b].entry) {
            const uint64_t data = load_word(e.data);
            if (bound_of(data) != BOUND_NONE && gen_of(data) == generation_)
                used++;
        }
    }
    return (used * 1000) / int(buckets * TT_BUCKET_ENTRIES);
}
