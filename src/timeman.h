// =============================================================================
// Last modified: 2026-12-08 12:36
// timeman.h -- Time management
//
// Decides how much time to spend on the current move based on the remaining
// clock time, increment, and search feedback.
//
// The search calls should_stop() periodically and stops when time is up.
//
// Facon 1.0 -- Oxido
//   - Initial implementation: TimeManager -- the parameters of a "go"
//     command (each side's clock and increment, a fixed movetime, a depth
//     limit, infinite), one time budget for the move (allocated_ms), the
//     atomic stop flag, and start(), elapsed_ms(), should_stop() and
//     reset().
//
// Facon 1.1 -- Herrumbre
//   - Soft/hard limit model replaces the single fixed time budget.
//   - Dynamic extension (extend_time): soft limit stretched on PV instability
//     or score drop.
//
// Facon 1.2 -- Rojo Vivo
//   - extend_time() reason parameter; start() allocation report.
//   - Time forfeit fix: OVERHEAD_MS, HARD_FACTOR 2.0, SAFETY_FACTOR 0.90,
//     hard_limit cap remaining/3, STOP_GRACE_MS 100ms.
//
// Facon 1.3 -- Yunque
//   - reduce_time(): mirrors extend_time() for easy positions. Multiplies
//     the soft limit by a factor < 1.0, floored at MIN_TIME_MS. Triggers:
//     mate found (x0.05), forced move (x0.1), PV stable 7+ iters (x0.4).
//   - accumulated_ext_ cap REMOVED: near-zero quadratic factors at low depths
//     consumed the 2.0x budget, leaving no headroom for real extensions at
//     depth 14+. The soft limit is now bounded only by the hard limit.
//   - extend_time() guard: if factor <= 1.0, returns immediately without
//     effect. Use reduce_time() to shrink the soft limit.
//   - cancel_easy_move(): reverses a prior easy-move reduction before
//     applying a time extension. Multiplies soft limit by 1/factor.
//     Does NOT touch accumulated_ext_. Capped at hard_limit.
//   - extend_time() depth parameter: when depth >= EMERGENCY_DEPTH (25) and
//     the computed new soft would exceed the hard limit, instead of capping
//     soft at hard we raise hard to match soft (capped at 50% of the raw
//     remaining clock). This allows genuinely deep, unstable positions to use
//     more time without triggering the mechanism on stable easy positions.
//     Both soft and hard then rise together on subsequent extensions.
//     A distinct "complex position" message is emitted in this case.
//     raw_remaining_ms_ is stored at start() to make this computation
//     available throughout the search.
//
// Facon 1.4 -- Hoja
//   - movestogo support: when the GUI sends "go ... movestogo N", the engine
//     uses N instead of the default MOVES_TO_GO (25) for time allocation.
//     Improves time management in tournaments with move-count time controls
//     (e.g. 40 moves in 2 hours).
//   - MOVES_TO_GO reduced from 30 to 25, time cap from remaining/3 to
//     remaining*2/5 -- more time per move, especially in endgames.
//
// Facon 1.8 -- Cabo
//   - Times, limits and elapsed time are 64-bit: clocks beyond 2^31 ms
//     (about 24.8 days) parse correctly, and the allocation arithmetic no
//     longer overflows past about 12.4 days (undefined behavior before).
//   - node_limit: the "go nodes N" limit, enforced by the search at every
//     node.
//   - wait_for_stop: set by "go infinite"; the UCI layer holds bestmove
//     until "stop" or "quit". Kept apart from 'infinite', which also marks
//     searches limited only by depth or nodes.
//   - reduce_time() gained a 'certain' flag: with a fixed movetime only a
//     reduction that reflects a certain answer (a found mate) applies.
//   - Non-ASCII punctuation in comments replaced with ASCII equivalents,
//     following the convention for touched files.
//   - With several search threads (Lazy SMP, search.h) the time manager is
//     the main search thread's: the helpers never read it, since the main
//     thread writes it during the search. The comments of 'stop' and
//     'wait_for_stop' name who writes and who reads them now: the UCI
//     thread through Searcher.stop(), and the search's main thread.
//
// Facon 1.9 -- Vaina
//   - format_time() declared here: the function that writes a time as
//     h:mm:ss,ms, until now private to timeman.cpp, also formats the times
//     of the search's info strings, which had copied it by hand.
//   - Header: the 1.0 section, which this file lacked, added.
//   - The move overhead is an option: MOVE_OVERHEAD_DEFAULT and
//     MOVE_OVERHEAD_MAX, and move_overhead, which the UCI layer sets before
//     each search ("Move Overhead"); it was a fixed 100 ms in timeman.cpp.
//   - complex_limit_ms_ replaces raw_remaining_ms_: start() sets the ceiling
//     of the complex position path itself, which has none with movestogo.
//   - accumulated_ext_ removed: it was written and never read.
//   - Comments of start(), should_stop(), extend_time() and
//     cancel_easy_move() follow timeman.cpp: a fixed movetime, movestogo,
//     the grace of the hard limit, the complex position path's ceiling.
//   - Pondering ("go ponder"): 'ponder' and 'pondering', which "ponderhit"
//     clears; the limits are those of any "go" with a clock, counted from
//     "go ponder". should_stop() and soft_stop() stop nothing on time
//     while pondering. soft_stop() keeps a soft limit reached then
//     (stop_on_ponderhit), and the search a root with a single move
//     (single_move): after "ponderhit", should_stop() ends such a search
//     at once, and says why the first time (ponderhit_seen_). Neither is
//     const any more.
//   - mate_limit: the "go mate N" limit, enforced by the search. Without a
//     clock it leaves the search without a time limit, as a depth or a
//     node limit does (start()).
// =============================================================================

#pragma once

#include "types.h"
#include <chrono>
#include <atomic>
#include <cstddef>   // size_t -- format_time()

// Convenient aliases for our clock type
using Clock     = std::chrono::steady_clock;
using TimePoint = std::chrono::time_point<Clock>;

// =============================================================================
// TIME FORMATTING
// =============================================================================

// Writes 'ms' milliseconds into buf, of sz bytes, as h:mm:ss,ms -- the hours
// unpadded, two digits of minutes and of seconds, three of milliseconds:
// 83,456 ms is "0:01:23,456". Every time the engine prints in an info string
// has this form: the time manager's own lines and the search's (a new best
// move, the aspiration window, a mate in 1, an aborted search). Pure integer
// arithmetic, no allocation. A buffer of 32 bytes holds any 64-bit value:
// the longest text of a time, the largest one's, has 23 characters, and
// that of a negative value, which no caller passes, 27 with its signs.
void format_time(char* buf, size_t sz, int64_t ms);

// =============================================================================
// MOVE OVERHEAD
// =============================================================================

// The "Move Overhead" option (uci.cpp), in milliseconds: the time kept back
// on every move for the move to reach the GUI and the GUI to stop the clock
// -- the pipe, the GUI's own work, the system's scheduling. Every limit
// start() computes leaves it out. The default is the margin the engine
// always kept; a GUI on the same machine may need less, one across a
// network more. From 0 to MOVE_OVERHEAD_MAX.
constexpr int64_t MOVE_OVERHEAD_DEFAULT = 100;
constexpr int64_t MOVE_OVERHEAD_MAX     = 5000;

// =============================================================================
// TIME MANAGER
// =============================================================================

struct TimeManager {

    // -------------------------------------------------------------------------
    // CONFIGURATION -- set by UCI before each search
    // -------------------------------------------------------------------------
    // All time values are 64-bit milliseconds. 0 means "not given" for every
    // field below; the clock values may also be negative, because some GUIs
    // let a clock run past zero before reporting it.

    // Remaining time on the clock for each side (milliseconds)
    int64_t time_white = 0;
    int64_t time_black = 0;

    // Increment per move for each side (milliseconds, Fischer clock)
    int64_t inc_white  = 0;
    int64_t inc_black  = 0;

    // Fixed time per move -- overrides clock management when set.
    // Used for the "go movetime X" UCI command.
    int64_t movetime   = 0;

    // Maximum search depth (0 = no limit, stop by time instead).
    // Used for the "go depth X" UCI command.
    int depth_limit = 0;

    // Maximum number of nodes (0 = no limit). Used for the "go nodes X" UCI
    // command; the search checks it at every node (main search and
    // quiescence), so a node-limited search is exactly reproducible.
    uint64_t node_limit = 0;

    // A mate search (0 = none). Used for the "go mate X" UCI command: the
    // search stops after an iteration whose score is a mate in X moves or
    // fewer, for either side (go(), search.cpp). From 1 to MAX_PLY / 2,
    // which cmd_go() clamps it to.
    int mate_limit = 0;

    // No time limit: the search stops only on "stop", or on its depth, node
    // or mate limit. Set by "go infinite", and by start() itself for a
    // search limited only by depth, nodes or a mate when no clock was given.
    bool infinite  = false;

    // Set only by "go infinite". UCI forbids sending bestmove in that mode
    // until "stop" (or "quit") arrives, even if the search ends on its own
    // (depth cap, a mate in 1, no legal moves): the search's main thread
    // waits for "stop", idle, before printing bestmove (Search, search.h).
    // The search reads it too: it
    // skips the single-legal-move shortcut, so the analysis shows the real
    // score of the forced line, and words its mate-in-1 message for a
    // search that stops without playing.
    bool wait_for_stop = false;

    // Pondering ("go ponder"): the search runs on the opponent's time, in
    // the position after the move the GUI expects the opponent to play.
    // 'ponder' says that the search began so, and stays set to its end;
    // 'pondering' says that it still is: "ponderhit" -- the opponent
    // played that move -- clears it (Searcher.ponderhit(), search.h). Both
    // are set by cmd_go() on the UCI thread before the search starts;
    // 'pondering' is atomic because the UCI thread clears it while the
    // search's main thread reads it.
    //
    // The limits are computed as for any "go" with a clock (start()), and
    // the time counts from "go ponder": the opponent's time on its move
    // stands in for ours. While pondering, nothing stops the search on
    // time (should_stop(), soft_stop()), and bestmove waits for
    // "ponderhit" or "stop" even when the search ends on its own, as under
    // "go infinite". After "ponderhit" the usual limits apply, counted
    // from "go ponder": a search that ended an iteration past its soft
    // limit while pondering, or is past its hard limit, stops at once, as
    // does one with a single move to play; any other goes on, as a search
    // begun at "go ponder" would. A search still pondering when "stop"
    // arrives -- the opponent played another move -- stops as any search
    // does, and its bestmove is not played.
    bool              ponder    = false;
    std::atomic<bool> pondering { false };

    // Moves remaining until the next time control (0 = not specified).
    // When > 0, the allocation is that of a repeating control (start()).
    // Set by the "go ... movestogo N" UCI parameter.
    int64_t movestogo  = 0;

    // The move overhead, in milliseconds: the "Move Overhead" option's
    // value, which the UCI layer copies here before each search (cmd_go(),
    // on the UCI thread, so a search never reads it while it changes).
    // reset() puts the default back.
    int64_t move_overhead = MOVE_OVERHEAD_DEFAULT;

    // -------------------------------------------------------------------------
    // INTERNAL STATE
    // -------------------------------------------------------------------------

    // Timestamp when the current search started
    TimePoint start_time;

    // Soft limit: target time budget for this move (milliseconds).
    // The search checks this after each completed iteration. If elapsed time
    // exceeds the soft limit, the search stops -- unless a dynamic extension
    // has been applied (see extend_time()).
    int64_t soft_limit_ms = 0;

    // Hard limit: absolute maximum time for this move (milliseconds).
    // The search stops immediately when this is exceeded, regardless of
    // whether the current iteration is complete.
    int64_t hard_limit_ms = 0;

    // Set to true by the UCI thread to abort the search immediately, through
    // Searcher.stop() (search.h), which writes it under the search pool's
    // stop mutex and wakes the main thread if, under "go infinite", it
    // waits for "stop". Must be atomic because it is written from one
    // thread and read from another: the search's main thread reads it
    // (should_stop(), soft_stop()); the helpers stop on the main thread's
    // own signal. Cleared only by reset(), on the UCI thread, before a
    // search starts -- never by a search thread, or a "stop" sent right
    // after "go" could be erased before the search sees it.
    std::atomic<bool> stop { false };

    // The highest the complex position path of extend_time() may raise the
    // hard limit to, set by start(): half the raw remaining clock, with a
    // clock and no movestogo. With movestogo it is the hard limit itself,
    // and the path does not apply: half the clock could be most of what is
    // left for the moves before the control. 0 without a clock.
    int64_t complex_limit_ms_ = 0;

    // Pondering ('ponder', above): what ends the search at once when
    // "ponderhit" arrives (should_stop()). stop_on_ponderhit: set by
    // soft_stop() when an iteration ends past the soft limit while the
    // search is still pondering -- the time manager would have ended the
    // search there. single_move: set by the search when it begins
    // pondering with a single move at the root -- a single legal move, or
    // the only one the tablebases keep --, which needs no time of ours
    // (go(), search.cpp); never for "searchmoves" or "go mate", which
    // search to their limits. ponderhit_seen_: whether should_stop() has
    // seen "ponderhit" yet, so that it says why it ends the search once, at
    // its first check after it. All three are read and written by the
    // search's main thread alone; reset() clears them before the search
    // starts.
    bool stop_on_ponderhit = false;
    bool single_move       = false;
    bool ponderhit_seen_   = false;

    // -------------------------------------------------------------------------
    // INTERFACE
    // -------------------------------------------------------------------------

    // Call at the start of each search to record the start time and compute
    // the soft/hard time limits for this move. 'side' is the color to move.
    // Runs on the search's main thread, so it never touches the stop flag.
    // Modes, in priority order:
    //   - infinite: no time limit.
    //   - movetime: soft = hard = the requested time less the move
    //     overhead, and never less than half the requested time.
    //   - no clock (wtime and btime both 0): no time limit if a depth, a
    //     node or a mate limit was given (the search stops on it);
    //     otherwise a 600/1000 ms fallback.
    //   - clock: allocation from the side's remaining time less the move
    //     overhead, and its increment -- with movestogo, as a repeating
    //     control: the time left over the moves to the control, its
    //     moves after this one keeping time of their own. A remaining time
    //     at or below zero gets the minimum.
    void start(Color side);

    // Returns the number of milliseconds elapsed since start() was called.
    int64_t elapsed_ms() const;

    // Returns true if the search must stop immediately (hard limit or stop flag).
    // Called every 2048 nodes inside the search to minimize overhead. With a
    // clock it stops a grace before the hard limit, for the last batch of
    // nodes and the answer: STOP_GRACE_MS, or half the limit when that is
    // shorter. A fixed movetime has no grace: its limit already leaves out
    // the move overhead. Never on time while pondering; at its first check
    // after "ponderhit", a search the time manager would already have
    // ended, or one with a single move to play, stops, and an info string
    // says why (ponderhit_seen_).
    bool should_stop();

    // Returns true if the search should stop after completing the current
    // iteration (soft limit check). Called in the iterative deepening loop.
    // While pondering it returns false, and a soft limit reached is kept
    // for "ponderhit" (stop_on_ponderhit).
    bool soft_stop();

    // Extend the soft limit by a given factor (e.g. 1.5 = 50% more time).
    // Called when the search detects PV instability or a score drop.
    //
    // Normal path (depth < EMERGENCY_DEPTH or new_soft <= hard):
    //   soft = min(soft * factor, hard). Message: "TM: extend ... (hard ..., headroom ...)"
    //
    // Complex position path (depth >= EMERGENCY_DEPTH and new_soft > hard,
    // without movestogo):
    //   hard is raised to match new_soft, capped at complex_limit_ms_, half
    //   the raw remaining clock. Both soft and hard rise together on
    //   subsequent extensions.
    //   Message: "TM: extend ... (PV change, complex position) ... / hard ... -> ... (absolute limit ..., headroom ...)"
    //
    // 'reason' is a short human-readable label emitted in the info string.
    // 'depth' is the current iterative deepening depth (default 0 = normal path).
    // Does nothing with a fixed movetime: the requested time is a contract.
    void extend_time(double factor, const char* reason = "", int depth = 0);

    // Shrink the soft limit by a given factor (e.g. 0.4 = 60% reduction).
    // Called when the position is clearly resolved -- a mate was found, or
    // the PV and score have been stable for several consecutive iterations.
    // The reduced limit is floored at MIN_TIME_MS.
    // 'reason' is a short human-readable label emitted in the info string.
    // 'certain' marks a reduction that reflects a certain answer (a found
    // mate) rather than a heuristic one: with a fixed movetime only certain
    // reductions apply, because the requested time is a contract.
    void reduce_time(double factor, const char* reason = "", bool certain = false);

    // Cancel a previous easy-move reduction before applying a time extension.
    // Multiplies the soft limit by 1/reduce_factor (the reciprocal of whatever
    // factor was passed to reduce_time for the easy move). Capped at
    // hard_limit. Emits an info string.
    // Does nothing with a fixed movetime (no easy-move reduction applies
    // there, so there is nothing to cancel).
    void cancel_easy_move(double reduce_factor);

    // Reset all configuration fields to their defaults, including the stop
    // flag. Call on the UCI thread, with no search running, before
    // populating the fields with a new "go" command's parameters.
    void reset();
};

// Global time manager instance
extern TimeManager TM;
