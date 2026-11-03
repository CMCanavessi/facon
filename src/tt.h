// =============================================================================
// Last modified: 2026-10-25 01:15
// tt.h -- Transposition Table
//
// A hash table that caches search results to avoid re-searching positions
// we've already analyzed. Indexed by the Zobrist hash of the position.
//
// The table is an array of buckets, each one a 64-byte cache line holding
// four entries, so a probe costs one memory access whatever entry it finds.
// A position may sit in any entry of its bucket: a store replaces the same
// position, an empty entry or the least valuable one (deep and recent beats
// shallow and old). Each entry carries the position's full key folded into
// its data, so an entry two threads wrote at once never passes for a valid
// one. The bucket of a key is chosen by multiply-shift, so the table can
// have any size, not only a power of two.
//
// Facon 1.0 -- Oxido
//   - Initial implementation: Zobrist-indexed fixed-size hash table, always-
//     replace strategy, probe()/store() interface, configurable size via
//     UCI setoption Hash.
//
// Facon 1.1 -- Herrumbre
//   - Removed probe_move(): dead code. The root no longer relies on TT probes
//     for bestmove -- root_best_move_ is set directly in negamax(). Keeping
//     an unused public method that exposes internal table access was
//     unnecessary and misleading.
//
// Facon 1.2 -- Rojo Vivo
//   - Silent constructor: TT is a global object initialized before main().
//     The constructor now calls resize(mb, silent=true) so no output is
//     emitted during static initialization. print_info() is called explicitly
//     from main() after the banner, gated behind isatty().
//   - print_info(): new method that emits the TT size message on demand,
//     replacing the output that was previously in the constructor.
//   - resize(mb, silent=false): added silent parameter so the constructor
//     can suppress output while callers from setoption still get feedback.
//
// Facon 1.4 -- Hoja
//   - TTEntry::depth changed from int8_t (max 127) to uint8_t (max 255).
//     MAX_PLY is 128, which overflows int8_t but fits in uint8_t. The old
//     type was a latent bug -- depth 128 would store as -128, corrupting
//     the depth comparison in probe(). Entry size unchanged (16 bytes).
//   - Depth-preferred replacement in store(): shallow entries for different
//     positions no longer evict deeper entries. Overwrite only if the slot
//     is empty, same position, or new depth >= stored depth.
//
// Facon 1.5 -- Espiga
//   - Generation-based aging: TTEntry now packs a 6-bit generation counter
//     and a 2-bit bound type into a single byte (gen_bound), keeping the
//     entry size at 16 bytes. A generation counter advances once per search
//     (new_search()), and the replacement policy now allows overwriting an
//     entry from an old generation even if its depth is greater. This
//     reclaims slots occupied by stale data from earlier moves of the same
//     game, which were previously protected by depth-preferred replacement
//     even though they were no longer relevant.
//   - probe() is no longer const: it refreshes the generation of a hit
//     entry to the current generation, protecting entries actively used in
//     the current search from being aged out.
//   - hashfull() now counts only entries from the current generation, so
//     the value reflects how much of the TT contains data relevant to the
//     search in progress (not stale data from earlier moves).
//
// Facon 1.7 -- Filo
//   - Hash option limits centralized: HASH_MIN_MB, HASH_MAX_MB,
//     HASH_DEFAULT_MB and HASH_RAM_RESERVE_MB are the single source of
//     truth for the UCI Hash option. The option declaration (uci.cpp), the
//     parser clamps and the enforcement in resize() all read these
//     constants, so the advertised range and the enforced range can no
//     longer diverge. Maximum raised from 1024 MB to 1 TiB.
//   - table_ changed from std::vector<TTEntry> to std::unique_ptr<TTEntry[]>
//     so storage can be allocated with new(std::nothrow). Under
//     -fno-exceptions a failed vector allocation called std::terminate()
//     and aborted the engine; a failed nothrow allocation returns nullptr
//     and resize() recovers gracefully (see tt.cpp).
//   - TTEntry gained a static-eval field at zero size cost: the stored
//     move shrank to its natural 16 bits (move16, see the struct comment),
//     and the freed bytes hold the node's evaluation (EVAL_NONE for
//     in-check nodes). store() takes the eval; probe() returns it with the
//     entry. Entries remain exactly 16 bytes (static_assert enforced).
//
// Facon 1.8 -- Cabo
//   - The Hash option is obeyed as given: resize() allocates exactly the
//     size requested, with no cap to the available RAM, and a request the
//     system refuses ends the engine with a message (tt.cpp).
//     HASH_RAM_RESERVE_MB, the RAM the cap left free, is gone with it. A
//     resize that lands on the current size only clears the table in
//     place.
//   - HASH_MAX_MB raised from 1 TiB to 64 TiB, the largest power of two
//     below the address space of an x86-64 process.
//   - size_mb(): the size allocated now, which bench saves before setting
//     its own and gives back afterwards.
//   - new_search()'s comment names its caller as it is now,
//     SearchWorker::go() (the search functions moved into SearchWorker).
//   - The table is rebuilt once for what it has to serve: several search
//     threads sharing it, and tables of hundreds of gigabytes.
//       * Buckets: four 16-byte entries in one 64-byte cache line, aligned
//         to it (TTBucket). Each position had one possible slot, and every
//         collision evicted something; now it has four, at the same cost
//         of one cache miss per probe.
//       * An entry is two 64-bit words, its data and its key XOR its data
//         (TTEntry). A probe accepts an entry only if the two words give
//         back the key: an entry one thread wrote half of while another
//         wrote the other half reads as absent, instead of handing the
//         search a score of one position with the move of another. The
//         words are read and written as relaxed atomics (tt.cpp), which on
//         x86-64 are plain loads and stores, so concurrent threads never
//         race in the sense of the language. The full key stays: a 16-bit
//         key would fit more entries in a line, but this one also tells
//         torn entries apart and makes a false match practically
//         impossible.
//       * The bucket of a key is the high half of key * bucket count, in
//         128 bits (index()): any number of buckets works, so the table
//         uses the size requested instead of rounding it down to a power of
//         two (Hash 1000 used to give 512 MB).
//       * Replacement: the same position is overwritten unless its entry is
//         from this search and deeper by more than TT_SAME_POSITION_MARGIN
//         plies, and the new result is not exact -- so a shallow result,
//         a depth-0 one included, cannot wipe out a deep one. Another
//         position takes an empty entry, or else the one worth least: depth
//         minus TT_AGE_WEIGHT per search of age. A store always lands
//         somewhere unless the same position keeps its entry.
//         store() returns what it did (TTStore) for the search profile.
//       * probe() refreshes the generation only of an entry from an earlier
//         search, so most hits write nothing.
//       * prefetch(): the search asks for the bucket of a child position as
//         soon as its key is known, so the child's probe finds it in cache.
//       * probe() returns the entry decoded (TTData); the stored layout is
//         private to tt.cpp.
//       * Every field is guaranteed to fit: static_asserts on the scores,
//         and store() clamps the evaluation and the depth.
//       * score_to_tt() and score_from_tt() test the mate range by name
//         (SCORE_MATE_MIN, types.h) instead of repeating it as a literal.
//   - The clear is deferred and shared among the search threads. resize()
//     allocates the table without writing to it and marks it to be cleared
//     (clear_pending()), and request_clear() marks it too ("ucinewgame").
//     The search's pool clears a marked table at "isready" or before its
//     next search (Search::clear_tt_if_pending(), search.h), each thread
//     zeroing a part of it (clear_part(), then clear_done()): a table of
//     hundreds of gigabytes is cleared in a fraction of the time one thread
//     takes, whatever order the "Hash" and "Threads" options come in, and
//     each part is first written by the thread that clears it, which on a
//     machine with several memory nodes spreads the table over them.
//     clear() still clears the whole table at once, on the calling thread
//     ("bench", "precision").
//   - score_to_tt() and score_from_tt() adjust every decisive score by the
//     ply: the tablebase band's (types.h) as well as the mates'.
// =============================================================================

#pragma once

#include "types.h"
#include <cstring>
#include <memory>

// =============================================================================
// HASH OPTION LIMITS
// =============================================================================
// Single source of truth for the UCI "Hash" option (sizes in megabytes).
// The option declaration in uci.cpp, the range clamps in cmd_setoption()
// and the enforcement in resize() all read these constants, so the range
// the engine advertises and the range it enforces cannot diverge.

constexpr int HASH_MIN_MB     = 1;   // Smallest usable table
constexpr int HASH_DEFAULT_MB = 16;  // Constructor and UCI option default

// 64 TiB (2^26 MB). No table can outgrow the address space of the process:
// 128 TiB on x86-64 (47-bit user addresses, on Linux and on Windows),
// shared with everything else the process maps. 2^26 MB is the largest
// power of two below it. Every quantity derived from it fits its type: the
// size in an int (testers such as fastchess also read a UCI spin value as
// a 32-bit int), 2^40 buckets for index(), 2^46 bytes in 64-bit arithmetic.
constexpr int HASH_MAX_MB = 67108864;

// =============================================================================
// BOUND TYPE
// =============================================================================
// Describes what kind of score bound is stored in a TT entry.

enum BoundType : uint8_t {
    BOUND_NONE  = 0,  // Entry is empty / invalid
    BOUND_EXACT = 1,  // Score is exact (all moves were searched)
    BOUND_LOWER = 2,  // Score is a lower bound (beta cutoff occurred)
    BOUND_UPPER = 3   // Score is an upper bound (all moves failed low)
};

// =============================================================================
// FIELD RANGES
// =============================================================================
// The stored score and evaluation are 16-bit fields, and the depth an 8-bit
// one. Every score the search produces is within +/-SCORE_INFINITE, and
// score_to_tt() moves a mate score by at most the ply, below MAX_PLY: both
// together fit an int16. store() clamps the evaluation into the field and
// the depth to its maximum (tt.cpp), so no value can wrap around.

static_assert(SCORE_INFINITE + MAX_PLY <= INT16_MAX,
              "a stored score must fit the 16-bit score field");

// Sentinel for "no static eval stored" (nodes in check do not evaluate).
// INT16_MIN is far outside any legal score, mate range included, and store()
// keeps every real evaluation above it.
constexpr int16_t EVAL_NONE = INT16_MIN;

// The deepest depth the 8-bit field holds. Searches never come near it
// (the iterative deepening stops at MAX_PLY - 1); store() clamps to it.
constexpr int TT_DEPTH_MAX = 255;

// =============================================================================
// REPLACEMENT PARAMETERS
// =============================================================================
// Starting values, to be tuned with the other search parameters.

// A store for a position already in the bucket keeps the old entry when the
// old one is from the current search and was searched more than this many
// plies deeper -- unless the new result is exact. A shallow result, even
// one of depth 0, then cannot erase a deep result of the same search;
// within this margin the newer result wins, as it always did.
constexpr int TT_SAME_POSITION_MARGIN = 3;

// Choosing which entry of a full bucket to replace, an entry is worth its
// depth minus this many plies per search of age: an entry two searches old
// counts as 16 plies shallower than it is. Entries still in use do not age,
// since probe() refreshes them.
constexpr int TT_AGE_WEIGHT = 8;

// =============================================================================
// TT DATA -- one entry, decoded
// =============================================================================
// What probe() hands the search. The stored form is two packed 64-bit words
// (TTEntry below); this is the same content as plain fields.

struct TTData {
    Move      move;   // Best move found, or MOVE_NONE
    Score     score;  // Search score as stored: score_from_tt() makes it
                      // relative to the probing node's ply
    Score     eval;   // Raw static evaluation of the node; EVAL_NONE in check
    int       depth;  // Depth the score was searched to (0..TT_DEPTH_MAX)
    BoundType bound;  // EXACT, LOWER or UPPER (never NONE on a hit)
};

// =============================================================================
// STORE OUTCOME
// =============================================================================
// What a store() did, for the search profile (search.h): the counters there
// follow this order.

enum class TTStore : uint8_t {
    EMPTY,          // Wrote into an empty entry
    SAME_REPLACED,  // Overwrote the entry of the same position
    SAME_KEPT,      // Left the same position's deeper entry as it was
    OLDER_SEARCH,   // Replaced another position's entry from an earlier search
    THIS_SEARCH     // Replaced another position's entry from this search
};

// =============================================================================
// TT ENTRY AND BUCKET -- the stored form
// =============================================================================
// An entry is two 64-bit words. 'data' packs the fields (layout in tt.cpp:
// move, score, eval, depth, generation and bound, exactly 64 bits); 'key'
// holds the position's full Zobrist key XOR data. A probe accepts the entry
// only when key ^ data gives back the key it looks for. An empty entry is
// all zeros, whose bound reads BOUND_NONE.
//
// The two words are written one after the other, and with several threads
// another one may write the same entry in between: a reader can then see
// one word of each write. The XOR ties them together, so such an entry
// gives back a key that matches neither position, and reads as absent.

struct TTEntry {
    uint64_t key;   // Zobrist key XOR data
    uint64_t data;  // Packed fields
};

static_assert(sizeof(TTEntry) == 16, "TTEntry must stay 16 bytes");

// The number of entries in a bucket: four 16-byte entries fill one 64-byte
// cache line exactly.
constexpr int TT_BUCKET_ENTRIES = 4;

// A bucket: one cache line, aligned to it, so a probe reads all four
// entries with a single memory access.
struct alignas(64) TTBucket {
    TTEntry entry[TT_BUCKET_ENTRIES];
};

static_assert(sizeof(TTBucket) == 64, "a bucket must be one 64-byte cache line");

// Unsigned 128-bit integer for index(). A GCC/Clang extension (the only
// compilers Facon builds with); __extension__ keeps -Wpedantic quiet about
// it.
__extension__ typedef unsigned __int128 tt_uint128;

// =============================================================================
// TRANSPOSITION TABLE
// =============================================================================

class TranspositionTable {
public:
    // Create a TT with the given size in megabytes
    explicit TranspositionTable(int mb = HASH_DEFAULT_MB);

    // Resize the table (used by the UCI "setoption Hash" command) and mark
    // it to be cleared: the memory is allocated now and zeroed later, by
    // the clear the mark asks for (clear_pending(), below). The size is
    // clamped to [HASH_MIN_MB, HASH_MAX_MB] and allocated exactly, any
    // number of megabytes: whether the machine can hold it is for whoever
    // configures the engine to decide. If the system refuses the memory,
    // the engine says so and exits (see tt.cpp). When the size equals the
    // current one the table is only marked, with the same effect as a
    // fresh allocation once it is cleared.
    // Pass silent=true to suppress informational output (used during
    // construction, before the engine banner is printed, and by bench).
    void resize(int mb, bool silent = false);

    // The size of the table allocated now, in MB. bench saves it before
    // measuring with its own size, and gives it back afterwards.
    int size_mb() const { return mb_; }

    // Clear all entries now, on the calling thread, and the mark with them
    // ("bench" and "precision", between their searches, on their small
    // table). No search may be running.
    void clear();

    // The deferred clear. request_clear() marks the table to be cleared
    // ("ucinewgame"); resize() marks it as well. While the mark stands the
    // table holds nothing a search may read: every search clears a marked
    // table before it starts. clear_pending() tells whether it does.
    // Search::clear_tt_if_pending() (search.h) clears it with every search
    // thread: each calls clear_part() for its own part -- 'part' of
    // 'parts', parts of whole 2 MB blocks, the size of a huge page, so no
    // two threads write the same page first -- and clear_done() then
    // resets the generation and the mark. No search may be running.
    void request_clear() { clear_pending_ = true; }
    bool clear_pending() const { return clear_pending_; }
    void clear_part(int part, int parts);
    void clear_done();

    // Store a search result for the position with this key. The same
    // position's entry is overwritten unless it is from this search,
    // deeper by more than TT_SAME_POSITION_MARGIN and the new result is not
    // exact; otherwise the result takes an empty entry of the bucket, or
    // the one worth least (depth minus TT_AGE_WEIGHT per search of age).
    // If 'move' is MOVE_NONE and the same position is stored, its move is
    // kept. Returns what it did, for the search profile.
    TTStore store(uint64_t key, Move move, Score score, Score eval, int depth,
                  BoundType bound, int ply);

    // Probe the table. Returns true and fills 'out' if the bucket holds an
    // entry for this key; false otherwise. Side effect: an entry stored in
    // an earlier search is moved to the current generation, so that the
    // replacement policy treats it as in use.
    bool probe(uint64_t key, TTData& out);

    // Ask the CPU to bring the bucket of this key into the cache, without
    // waiting for it. The search calls it as soon as a child position's
    // key is known, so that the child's probe does not wait for memory.
    void prefetch(uint64_t key) const {
        __builtin_prefetch(&buckets_[index(key)]);
    }

    // Increment the generation counter. Called once at the start of each
    // search (SearchWorker::go()) so entries stored in previous searches age
    // naturally and become eligible for replacement when slots are contested.
    void new_search();

    // Estimate how full the table is (per-mille, 0..1000).
    // Counts only entries from the CURRENT generation, so the value reflects
    // how much of the TT contains data relevant to the search in progress.
    // Used for the UCI "info hashfull" output.
    int hashfull() const;

    // Print the current TT configuration to stderr.
    // Called from main() after the engine banner so output appears in order.
    void print_info() const;

private:
    // The allocation (nothrow), larger than the table by the alignment, so
    // that the table can start on an aligned address inside it.
    std::unique_ptr<unsigned char[]> memory_;
    TTBucket* buckets_      = nullptr;  // The table: aligned, inside memory_
    uint64_t  bucket_count_ = 0;        // Number of buckets (any count >= 1)
    int       mb_           = 0;        // Allocated size in MB (print_info(), size_mb())
    uint8_t   generation_   = 0;        // Current generation (6 bits, wraps at 64)
    bool      clear_pending_ = false;   // Marked to be cleared (request_clear())

    // Allocate a table of exactly this many megabytes, not yet zeroed: the
    // caller marks it to be cleared. Returns false when the memory is not
    // available (the previous table is already freed). See tt.cpp.
    bool allocate(uint64_t mb);

    // The bucket of a key: the high 64 bits of key * bucket_count_, which is
    // uniform over [0, bucket_count_) for any count. It reads the key's high
    // bits, and verification compares the whole key, so no bit is spent
    // twice.
    uint64_t index(uint64_t key) const {
        return uint64_t((tt_uint128(key) * bucket_count_) >> 64);
    }
};

// =============================================================================
// DECISIVE SCORE ADJUSTMENT
// =============================================================================
// Mate and tablebase scores encode a distance in plies from the root: to the
// mate, or to the position a tablebase decided (is_decisive_score(),
// types.h). When stored in the TT they must be adjusted relative to the
// current ply so that a hit from a different search depth still produces the
// correct distance at the root.

// Adjust score before storing: make it relative to the TT (add ply offset)
inline Score score_to_tt(Score s, int ply) {
    if (s >=  SCORE_TB_WIN_MIN) return s + ply;
    if (s <= -SCORE_TB_WIN_MIN) return s - ply;
    return s;
}

// Adjust score after retrieval: make it relative to the current search ply
inline Score score_from_tt(Score s, int ply) {
    if (s >=  SCORE_TB_WIN_MIN) return s - ply;
    if (s <= -SCORE_TB_WIN_MIN) return s + ply;
    return s;
}

// Global TT instance (used throughout the engine)
extern TranspositionTable TT;
