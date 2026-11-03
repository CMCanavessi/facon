// =============================================================================
// Last modified: 2026-10-23 08:48
// timeman.h -- Time management
//
// Decides how much time to spend on the current move based on the remaining
// clock time, increment, and search feedback.
//
// The search calls should_stop() periodically and stops when time is up.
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
// =============================================================================

#pragma once

#include "types.h"
#include <chrono>
#include <atomic>

// Convenient aliases for our clock type
using Clock     = std::chrono::steady_clock;
using TimePoint = std::chrono::time_point<Clock>;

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

    // No time limit: the search stops only on "stop", or on its depth or
    // node limit. Set by "go infinite", and by start() itself for a search
    // limited only by depth or nodes when no clock was given.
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

    // Moves remaining until the next time control (0 = not specified).
    // When > 0, used instead of the default MOVES_TO_GO constant for
    // time allocation. Set by the "go ... movestogo N" UCI parameter.
    int64_t movestogo  = 0;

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

    // Accumulated extension factor since start(). Tracks the product of all
    // factors applied via extend_time(). No longer used as a hard cap --
    // the cap was removed because near-zero factors at low depths consumed
    // the budget before real extensions at depth 14+ could fire. Kept for
    // diagnostic output only. Reset to 1.0 in start() and reset().
    double accumulated_ext_ = 1.0;

    // Raw remaining clock time stored at start(), used by extend_time() to
    // compute the 50%-of-remaining ceiling for the complex position path.
    int64_t raw_remaining_ms_ = 0;

    // -------------------------------------------------------------------------
    // INTERFACE
    // -------------------------------------------------------------------------

    // Call at the start of each search to record the start time and compute
    // the soft/hard time limits for this move. 'side' is the color to move.
    // Runs on the search's main thread, so it never touches the stop flag.
    // Modes, in priority order:
    //   - infinite: no time limit.
    //   - movetime: soft = hard = 90% of the requested time.
    //   - no clock (wtime and btime both 0): no time limit if a depth or
    //     node limit was given (the search stops on it); otherwise a
    //     600/1000 ms fallback.
    //   - clock: allocation from the side's remaining time, increment and
    //     movestogo. A remaining time at or below zero gets the minimum,
    //     which in practice means answering at the first time check.
    void start(Color side);

    // Returns the number of milliseconds elapsed since start() was called.
    int64_t elapsed_ms() const;

    // Returns true if the search must stop immediately (hard limit or stop flag).
    // Called every 2048 nodes inside the search to minimize overhead.
    bool should_stop() const;

    // Returns true if the search should stop after completing the current
    // iteration (soft limit check). Called in the iterative deepening loop.
    bool soft_stop() const;

    // Extend the soft limit by a given factor (e.g. 1.5 = 50% more time).
    // Called when the search detects PV instability or a score drop.
    //
    // Normal path (depth < EMERGENCY_DEPTH or new_soft <= hard):
    //   soft = min(soft * factor, hard). Message: "TM: extend ... (hard ..., headroom ...)"
    //
    // Complex position path (depth >= EMERGENCY_DEPTH and new_soft > hard):
    //   hard is raised to match new_soft, capped at 50% of raw remaining clock.
    //   Both soft and hard rise together on subsequent extensions.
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
    // factor was passed to reduce_time for the easy move). Does NOT touch
    // accumulated_ext_. Capped at hard_limit. Emits an info string.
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
