// =============================================================================
// Last modified: 2026-12-08 12:36
// syzygy.h -- Syzygy endgame tablebases
//
// The engine's side of the Syzygy tablebases: loading the tables from the
// folders the SyzygyPath option names, asking them how a position ends with
// best play -- won, drawn or lost for the side to move --, and ranking the
// root's moves by what each keeps. The tables are read by Pyrrhic
// (src/pyrrhic/), a library by another author, kept apart from Facon's own
// code, under its own license (MIT: src/pyrrhic/LICENSE); this module is
// the only part of the engine that calls it.
//
// A table answers for a position with at most as many pieces as it holds,
// kings included -- 3 to 7, a "man" each in the tables' own terms -- and no
// castling rights. Its WDL answer (win, draw, loss) is exact when the
// half-move clock is 0, as after a capture or a pawn move: the tables count
// the 50-move rule from there. The search probes only such positions in its
// tree (search.cpp); at the root, whatever its clock, the DTZ tables -- the
// distance to the next capture or pawn move -- tell which moves win in time.
//
// Facon 1.8 -- Cabo
//   - Initial implementation: load() and release(), largest(), probe_wdl(),
//     and the SyzygyProbeDepth and SyzygyProbeLimit settings the search
//     reads.
//   - rank_root() and RootRanking: the root's moves ranked by the tables,
//     DTZ or WDL, for the search to keep to the best.
//
// Facon 1.9 -- Vaina
//   - Header: Pyrrhic is described by how it is kept -- apart from Facon's
//     own code, under its own license -- with its LICENSE file as the
//     reference.
//   - Comment of load(): separators at the end of the path name no folder
//     and are dropped (syzygy.cpp).
//   - rank_root() takes the moves the search may play ("go searchmoves"),
//     and ranks only those against each other.
// =============================================================================

#pragma once

#include "board.h"
#include <string>

namespace Syzygy {

// The SyzygyProbeDepth option (uci.cpp): the least depth left at which the
// search probes a position with as many pieces as the largest tables it
// probes. A position with fewer is probed at any depth: those tables are
// smaller, and read faster.
constexpr int PROBE_DEPTH_DEFAULT = 1;
constexpr int PROBE_DEPTH_MIN     = 1;
constexpr int PROBE_DEPTH_MAX     = 100;

// The SyzygyProbeLimit option (uci.cpp): the most pieces of a position the
// search probes, kings included; never more than the largest table loaded.
// 0 turns the probes off with the tables still loaded.
constexpr int PROBE_LIMIT_DEFAULT = 7;
constexpr int PROBE_LIMIT_MIN     = 0;
constexpr int PROBE_LIMIT_MAX     = 7;

// The two options' values, set by "setoption" and read by the search when
// it starts (Search::start()): both on the UCI thread.
extern int probe_depth;
extern int probe_limit;

// Loads the tables of the folders in 'path' -- several separated by ':' on
// Linux, ';' on Windows --, first releasing those loaded before; "" or
// "<empty>" only releases them. Separators at the end of 'path' name no
// folder and are dropped, so a value made of separators alone loads nothing
// ("no tables found"). Says what it found in one line:
//   info string Syzygy: <n> WDL and <m> DTZ tables, up to <k> men
//   info string Syzygy: no tables found
//   info string Syzygy: off                    ("" or "<empty>")
// Pyrrhic adds a line of its own for a file of the wrong size, which it
// leaves out ("info string Incomplete tablebase file <name>"). Only with no
// search running: the search probes the tables without a lock.
void load(const std::string& path);

// Releases every table: main() calls it before the program ends.
void release();

// The pieces of the largest tables loaded, kings included; 0 with none.
int largest();

// A table's answer for the side to move. BLESSED_LOSS and CURSED_WIN are a
// loss and a win the 50-move rule turns into a draw; FAILED, no answer --
// no table loaded for this material, or a damaged one.
enum class Wdl { LOSS, BLESSED_LOSS, DRAW, CURSED_WIN, WIN, FAILED };

// The position's result with best play, for the side to move. The position
// must have no castling rights; it may have more pieces than any table
// (FAILED). Exact when the half-move clock is 0. Safe from several threads
// at once.
//
// Out of line ([[gnu::noinline]]): the search calls it from negamax(),
// and link-time optimization inlined it there with the part of Pyrrhic it
// calls -- its move generation, its buffers --, which grew negamax()'s
// code by half and its stack frame by 240 bytes: every ply of every line
// paid for that, with tables or without. A call costs nothing next to a
// probe.
[[gnu::noinline]] Wdl probe_wdl(const Board& board);

// The root's moves as the tables rank them: the moves of the best rank
// among those the search may play, the ones it keeps to, and what they are
// worth.
struct RootRanking {
    bool ranked = false;        // the tables ranked the root
    bool by_dtz = false;        // ranked with the DTZ tables (else the WDL)
    Wdl  result = Wdl::FAILED;  // the best rank's result, for the side to move
    int  legal  = 0;            // the root's legal moves, every one probed
    int  count  = 0;            // the moves of the best rank (moves[])
    Move moves[MAX_MOVES];      // those moves, in Facon's encoding
};

// Ranks the root's moves for the search (search.cpp): with the DTZ tables
// (Pyrrhic's tb_probe_root_dtz()), or with the WDL tables when a DTZ table
// is missing (tb_probe_root_wdl()), and keeps the moves of the best rank.
// Every win the 50-move rule leaves safe ranks the same, as do the draws
// and the losses with no 50-move draw in sight. Only when a win must hurry
// -- a repetition already happened (Board::has_repeated()), or its next
// capture or pawn move comes late for the half-move clock -- or a loss can
// reach a 50-move draw, does the distance to that move rank them, the
// nearest best for a win and the farthest for a loss. The root must have
// no castling rights. Returns false, ranking nothing, when a table the
// moves need is missing or the root has no legal move.
//
// The moves the search may play are the first allowed_count of 'allowed'
// -- legal moves of the root, in Facon's encoding: those of "go
// searchmoves" --, or every legal move when allowed_count is 0. Only they
// are ranked against each other: the best rank is the best of theirs, and
// the moves kept are theirs. The tables probe every legal move all the
// same.
bool rank_root(const Board& board, const Move* allowed, int allowed_count,
               RootRanking& ranking);

} // namespace Syzygy
