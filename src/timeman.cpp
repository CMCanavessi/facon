// =============================================================================
// Last modified: 2026-12-08 12:36
// timeman.cpp -- Time management implementation
//
// Facon 1.0 -- Oxido
//   - Initial implementation: start() computes one fixed time budget for the
//     move -- the remaining time over an assumed 30 moves to go, plus three
//     quarters of the increment, times a safety factor, and never more than
//     half the remaining time; a fixed movetime, an infinite search and a
//     search without a clock apart --, elapsed_ms(), should_stop() and
//     reset().
//
// Facon 1.1 -- Herrumbre
//   Replaced the single fixed time budget with a soft/hard limit model.
//
// Facon 1.2 -- Rojo Vivo
//   - Verbosity: start() reports base, soft, and hard limits computed for each
//     move. extend_time() reports trigger reason, old/new soft, and headroom.
//   - Time forfeit fix: OVERHEAD_MS, HARD_FACTOR 2.0, SAFETY_FACTOR 0.90,
//     hard_limit cap remaining/3, STOP_GRACE_MS 100ms.
//
// Facon 1.3 -- Yunque
//   - extend_time() guard: if factor <= 1.0, returns immediately. A factor
//     <= 1.0 would silently shrink the soft limit; use reduce_time() instead.
//   - accumulated_ext_ cap REMOVED: the cap (MAX_EXTENSION_FACTOR=2.0) was
//     causing legitimate deep-search extensions to be silently dropped because
//     near-zero quadratic factors at low depths consumed the budget. The soft
//     limit is now bounded only by the hard limit.
//   - reduce_time(): mirrors extend_time() for easy positions. Multiplies the
//     soft limit by a factor < 1.0, floored at MIN_TIME_MS. Emits an info
//     string with hard and headroom (consistent with extend_time output).
//   - cancel_easy_move(): reverses a prior easy-move reduction by multiplying
//     the soft limit by 1/reduce_factor. Does NOT touch accumulated_ext_.
//     Emits an info string with hard and headroom.
//   - extend_time() depth parameter + complex position path: when depth >=
//     EMERGENCY_DEPTH (25) and new_soft > hard, instead of capping soft at
//     hard we raise hard to match soft (cap: 50% of raw remaining clock).
//     Both limits then rise together on subsequent extensions. A distinct
//     "complex position" message is emitted showing both limit changes, the
//     absolute ceiling, and remaining headroom.
//
// Facon 1.4 -- Hoja
//   - movestogo support: start() uses TM.movestogo when > 0, otherwise falls
//     back to the MOVES_TO_GO constant (25). Parsed from "go ... movestogo N"
//     in uci.cpp. Cleared in reset().
//   - Depth-only search fix: "go depth N" with no clock previously activated
//     the TM fallback (600ms soft / 1000ms hard), causing time extensions and
//     premature stops. Now treated like infinite -- unlimited time, depth limit
//     controls when to stop.
//   - MOVES_TO_GO reduced from 30 to 25: more time per move, compensated by
//     the increment. Realistic for games averaging 35-45 moves at this level.
//   - Time cap relaxed from remaining/3 to remaining*2/5: slightly more
//     permissive, allows deeper searches in endgames where the tree narrows.
//
// Facon 1.8 -- Cabo
//   - start() no longer clears the stop flag. reset() already clears it on
//     the UCI thread before the search thread is launched; clearing it
//     again here, on the search thread, erased a "stop" that arrived right
//     after "go", and the search then ran to its hard limit (forever under
//     "go infinite", with the UCI thread blocked waiting for it).
//   - A clock exists when wtime or btime is non-zero. With a clock, a
//     remaining time at zero or below for the side to move now gets the
//     minimum allocation; before, it was taken as "no clock" and the
//     fallback spent up to a second exactly when no time was left.
//   - With no clock, a search limited by nodes has no time limit, as one
//     limited by depth already had.
//   - A fixed movetime is honored: extend_time() and cancel_easy_move() do
//     nothing in that mode, and reduce_time() applies only reductions
//     marked certain (a found mate). Easy-move reductions used to cut
//     movetime searches short, and the deep-instability path computed a
//     zero limit from the absent clock and stopped the search at once.
//   - All time arithmetic in 64 bits.
//   - Non-ASCII punctuation in comments replaced with ASCII equivalents,
//     following the convention for touched files.
//   - Comment of start(): it runs on the search's main thread, and the
//     search is handed to it (search.h) rather than launched on a thread of
//     its own.
//
// Facon 1.9 -- Vaina
//   - format_time() is no longer private to this file (timeman.h declares
//     it): the search formats the times of its info strings with it instead
//     of with copies of its body. Its output is the same.
//   - Header: the 1.0 section, which this file lacked, added.
//   - Comment correction: a single legal move does not reach reduce_time()
//     because its search ends at depth 1; the search no longer returns
//     before the iterative deepening loop for it.
//   - The move overhead is the "Move Overhead" option (move_overhead,
//     timeman.h), in place of the constant OVERHEAD_MS; its default is the
//     same 100 ms.
//   - A fixed movetime searches the requested time less the move overhead,
//     and at least half of it, with no grace before the limit. It searched
//     0.9 x M - 100 ms: 1 ms for 100 ms.
//   - movestogo, a repeating control: the soft limit is MTG_SOFT_FACTOR, 0.7,
//     of the remaining time over the moves to go, with three quarters of the
//     increment, the search's extensions acting on it; the hard limit keeps
//     the proportion to the soft one of sudden death, within SAFETY_FACTOR
//     of the remaining time, half an even share for each later move before
//     the control, and what those moves need on a clock nearly spent. The
//     2/5 cap left most of the clock unused at the control with a few moves
//     to go; the complex position path, whose half of the clock could take
//     most of the period, does not apply.
//   - should_stop(): the grace before the hard limit is at most half the
//     limit. With a limit of 100 ms or less the grace took all of it, and
//     the last 1.5 s of a game without increment went at 2 ms a move.
//   - extend_time(): the complex position path's ceiling is set by start()
//     (complex_limit_ms_); without a clock there is none, where it was 0.
//   - accumulated_ext_ removed: it was written and never read.
//   - Comments: STOP_GRACE_MS's, which named OVERHEAD_MS, the fixed
//     movetime's and the empty clock's.
//   - Pondering ("go ponder", timeman.h): start() computes the limits as
//     for any "go" with a clock, and its report says "pondering".
//     should_stop() stops nothing on time while pondering; at its first
//     check after "ponderhit" it stops a search past its hard limit, one
//     whose soft limit soft_stop() found reached while pondering, or one
//     with a single move to play, and says why. soft_stop() returns false
//     while pondering and keeps a soft limit reached for "ponderhit".
//     reset() clears the new fields.
//   - start(): without a clock, a mate search ("go mate", mate_limit) has
//     no time limit, as a search limited by depth or nodes; a "go mate"
//     alone fell into the 600/1000 ms fallback. reset() clears mate_limit.
// =============================================================================

#include "timeman.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>

// Global instance
TimeManager TM;

// =============================================================================
// CONSTANTS
// =============================================================================

// Assumed number of moves remaining in the game when no movestogo is provided.
constexpr int MOVES_TO_GO = 25;

// Fraction of the base time budget used as the soft limit.
// Below 1.0 to leave headroom for dynamic extensions.
constexpr double SOFT_FACTOR = 0.6;

// Multiplier from soft limit to hard limit.
// Lowered from 3.0 to 2.0: the old value allowed extensions to triple the
// budget, which combined with PV instability caused systematic time forfeits.
constexpr double HARD_FACTOR = 2.0;

// Safety margin applied to all computed limits.
// Lowered from 0.95 to 0.90: the old 5% buffer was insufficient for GUI
// latency + OS scheduling jitter, especially at low clock times.
constexpr double SAFETY_FACTOR = 0.90;

// With movestogo, the soft limit's share of the remaining time over the
// moves to go. A search goes past its soft limit by the iteration it is in
// when the limit arrives: at about 3 s a move, by half again on average.
// At 0.9 a period's first moves took that much more than an even share and
// its last ones paid for it -- at 40 moves in 2 minutes, a third of the
// period on its first 10 moves and the last 5 down to a few seconds. At
// 0.7 the period comes out about even there; at longer controls, where the
// search goes less past the limit, it leans toward the later moves, which
// is the safe side: a move left without time costs more than a little less
// on the early ones.
constexpr double MTG_SOFT_FACTOR = 0.7;

// The move overhead -- the time a move takes to reach the GUI -- is the
// "Move Overhead" option (move_overhead, timeman.h): deducted from the
// remaining clock before all calculations, so that every limit derived from
// it is safe.

// Grace in should_stop(): with a clock, the search stops STOP_GRACE_MS
// before the hard limit -- or at half the limit, when the limit is shorter
// than twice that --, so that it sends bestmove before the GUI clock
// expires even if the last node batch takes longer than expected.
constexpr int STOP_GRACE_MS = 100;

// Minimum time budget per move in milliseconds.
constexpr int MIN_TIME_MS = 10;

// =============================================================================
// HELPERS
// =============================================================================

// Format milliseconds as h:mm:ss,ms for readability at long time controls.
// Pure integer arithmetic -- no floating point, no allocations. Declared in
// timeman.h: the search formats the times of its own info strings with it.
void format_time(char* buf, size_t sz, int64_t ms) {
    int64_t s   = (ms / 1000) % 60;
    int64_t m   = (ms / 60000) % 60;
    int64_t h   =  ms / 3600000;
    int64_t ms3 =  ms % 1000;
    std::snprintf(buf, sz, "%lld:%02lld:%02lld,%03lld",
                  (long long)h, (long long)m, (long long)s, (long long)ms3);
}

// =============================================================================
// START
// =============================================================================

void TimeManager::start(Color side) {
    // The stop flag is deliberately not touched here: this runs on the
    // search's main thread, and a "stop" may already have arrived. reset(),
    // on the UCI thread, clears it before the search is handed over.
    start_time        = Clock::now();
    complex_limit_ms_ = 0;  // set below, with a clock

    // Infinite search: allocate an arbitrarily large time budget.
    // The search will only stop when an explicit "stop" command arrives.
    if (infinite) {
        soft_limit_ms = 1 << 28;  // ~74 hours -- effectively unlimited
        hard_limit_ms = 1 << 28;
        return;
    }

    // Fixed movetime: the requested duration less the move overhead -- the
    // time the move takes to reach the GUI --, and never less than half of
    // it, so that a short movetime still searches (with the default
    // overhead, 50 ms of 100). should_stop() gives this mode no grace: the
    // overhead already is the margin. Soft and hard limits are the same --
    // no extensions allowed (enforced in extend_time(), reduce_time() and
    // cancel_easy_move()).
    if (movetime > 0) {
        soft_limit_ms = std::max<int64_t>(movetime - move_overhead,
                                          movetime / 2);
        hard_limit_ms = soft_limit_ms;
        return;
    }

    // --- Normal clock management ---
    // All the arithmetic below is 64-bit: a clock can exceed 2^31 ms (about
    // 24.8 days), and remaining * 2 / 5 already overflowed a 32-bit int past
    // about 12.4 days (undefined behavior). std::max<int64_t> / std::min<
    // int64_t> name the type because the constants they compare against are
    // plain ints; the double() conversions make the scaling by the
    // floating-point factors explicit.
    int64_t raw_remaining = (side == WHITE) ? time_white : time_black;
    int64_t increment     = (side == WHITE) ? inc_white  : inc_black;

    // A clock exists when either side's time was given as non-zero (the
    // rule Stockfish uses; zeros are what GUIs send when there is no
    // clock). A given clock at zero or below for the side to move is not
    // "no clock": the move is due now. It goes through the same path as
    // any nearly empty clock -- with 0 ms (or 30 ms, or -50 ms) left and the
    // default move overhead:
    //   remaining = max(raw - move_overhead, MIN_TIME_MS) = 10 ms
    //   soft = hard = 10 ms (the floors below)
    //   should_stop(): elapsed >= hard - grace, the grace half the limit
    //   here: 5 ms, after which the search stops at its next time check
    //   (every 2048 nodes, about 1 ms) and answers with the deepest
    //   completed iteration.
    // The increment does not change this: it is credited after the move,
    // and with the clock at zero the move has to be made now. Before this
    // rule, a zero or negative own clock was read as "no clock" and got the
    // 600/1000 ms fallback below: the engine thought longest exactly when
    // it had no time at all.
    bool has_clock = (time_white != 0 || time_black != 0);

    if (!has_clock) {
        if (depth_limit > 0 || node_limit > 0 || mate_limit > 0) {
            // Depth-, node- or mate-limited search with no clock: behave
            // like infinite. Setting infinite=true suppresses all TM output
            // (extend_time, reduce_time, start allocation report) and makes
            // soft_stop() and should_stop() always return false. The
            // search's limit controls when to stop: its depth, its node
            // count, or a mate found ("go mate"). A mate search with no
            // other limit that finds none ends on "stop", or after the
            // deepest iteration.
            infinite      = true;
            soft_limit_ms = 1 << 28;
            hard_limit_ms = 1 << 28;
        } else {
            // No clock and no limit -- should not happen in normal UCI,
            // but provide a minimal safety fallback.
            soft_limit_ms = 600;
            hard_limit_ms = 1000;
        }
        return;
    }

    // Subtract the move overhead before any calculation: the time the move
    // takes to reach the GUI. All limits derived below are therefore safe
    // even under load.
    int64_t remaining = std::max<int64_t>(raw_remaining - move_overhead,
                                          MIN_TIME_MS);

    if (movestogo > 0) {
        // A repeating control (40 moves in 15 minutes, and the like): the
        // clock gets time again at the control, so the time left is for the
        // moves before it. The soft limit is a move's share of it,
        // MTG_SOFT_FACTOR of the remaining time over the moves to go, with
        // three quarters of the increment, and the search's extensions act
        // on it as on any soft limit; the share left unused comes back in
        // the next moves' shares, so the period's time is spent, not kept.
        int64_t moves_left = movestogo;
        int64_t base_time  = remaining / moves_left + increment * 3 / 4;
        soft_limit_ms = std::max<int64_t>(
            int64_t(double(base_time) * MTG_SOFT_FACTOR), MIN_TIME_MS);

        // The hard limit keeps the proportion to the soft one that sudden
        // death gives it (HARD_FACTOR / SOFT_FACTOR, 10/3), within three
        // caps: SAFETY_FACTOR of the remaining time, the last move before
        // the control included; what leaves each later move before the
        // control half of an even share -- (moves_left + 1) / (2 *
        // moves_left) of the remaining time, which binds with 2 to 4 moves
        // to go, where 10/3 of the soft limit would allow most of the
        // clock --; and what is left once each later move has its overhead
        // and MIN_TIME_MS, for a clock nearly spent. Neither the 2/5 cap of
        // sudden death, which left most of the clock unused at the control
        // with a few moves to go, nor the complex position path, whose half
        // of the clock could take most of the period (extend_time()).
        int64_t per_move  = move_overhead + MIN_TIME_MS;
        int64_t reserve   = (moves_left - 1 > remaining / per_move)
                          ? remaining : (moves_left - 1) * per_move;
        int64_t keep_half = int64_t(double(remaining)
                                    * double(moves_left + 1)
                                    / double(2 * moves_left));
        int64_t cap       = std::min<int64_t>(
            {int64_t(double(remaining) * SAFETY_FACTOR), keep_half,
             remaining - reserve});
        hard_limit_ms = int64_t(double(soft_limit_ms) * HARD_FACTOR
                                / SOFT_FACTOR);
        hard_limit_ms = std::min<int64_t>(hard_limit_ms, cap);
        hard_limit_ms = std::max<int64_t>(hard_limit_ms, MIN_TIME_MS);
        soft_limit_ms = std::min<int64_t>(soft_limit_ms, hard_limit_ms);
        complex_limit_ms_ = hard_limit_ms;
    } else {
        // Base formula: spread remaining time over the assumed moves left
        // (MOVES_TO_GO = 25), then add most of the increment (replenished
        // each move).
        int64_t base_time = remaining / MOVES_TO_GO + increment * 3 / 4;

        // Apply safety margin and floor.
        base_time = int64_t(double(base_time) * SAFETY_FACTOR);
        base_time = std::max<int64_t>(base_time, MIN_TIME_MS);

        // Hard cap: never plan more than 2/5 of remaining time on a single
        // move. Slightly more permissive than the old /3 cap -- allows
        // deeper searches in endgames where the tree is narrow and depth
        // rises fast.
        base_time = std::min<int64_t>(base_time, remaining * 2 / 5);

        // Soft limit: normal target, below base to leave room for
        // extensions.
        soft_limit_ms = int64_t(double(base_time) * SOFT_FACTOR);
        soft_limit_ms = std::max<int64_t>(soft_limit_ms, MIN_TIME_MS);

        // Hard limit: absolute ceiling including extensions.
        // Capped at 2/5 of remaining (matching base_time cap).
        // Hard >= soft always.
        hard_limit_ms = int64_t(double(base_time) * HARD_FACTOR);
        hard_limit_ms = std::min<int64_t>(hard_limit_ms, remaining * 2 / 5);
        hard_limit_ms = std::max<int64_t>(hard_limit_ms, soft_limit_ms);

        // The complex position path may go up to half the raw clock.
        complex_limit_ms_ = raw_remaining / 2;
    }

    char t_soft[32], t_hard[32];
    format_time(t_soft, sizeof(t_soft), soft_limit_ms);
    format_time(t_hard, sizeof(t_hard), hard_limit_ms);

    std::cout << "info string TM: allocated "
              << t_soft << " soft / "
              << t_hard << " hard"
              << " (clock " << raw_remaining << "ms"
              << ", effective " << remaining << "ms"
              << ", inc " << increment << "ms";
    if (movestogo > 0)
        std::cout << ", movestogo " << movestogo;
    // The limits of a search on the opponent's time, which nothing stops
    // on time until "ponderhit" (timeman.h).
    if (ponder)
        std::cout << ", pondering";
    std::cout << ")\n" << std::flush;
}

// =============================================================================
// ELAPSED TIME
// =============================================================================

// 64-bit: a 32-bit count of milliseconds would overflow after about 24.8
// days of search, the same limit the clock values used to have.
int64_t TimeManager::elapsed_ms() const {
    return int64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - start_time).count());
}

// =============================================================================
// SHOULD STOP (hard limit)
// =============================================================================
// Called every 2048 nodes inside the search, on its main thread.
// Returns true if the search must stop immediately.

bool TimeManager::should_stop() {
    if (stop)      return true;   // External abort from UCI "stop" command
    if (infinite)  return false;  // Never stop on time during infinite search
    // Pondering: nothing stops the search on time until "ponderhit" -- the
    // opponent's clock runs, not ours (timeman.h).
    if (pondering) return false;
    // A grace before the hard limit, so that bestmove is sent before the GUI
    // clock expires even if the last 2048-node batch is slow: STOP_GRACE_MS,
    // or half the limit when the limit is shorter than twice that. A grace
    // of the whole limit stopped the search at its first check: with 1.4 s
    // left and no increment, it lasted 2 ms. A fixed movetime gets none: its
    // limit already leaves out the move overhead.
    int64_t grace = (movetime > 0)
                  ? 0 : std::min<int64_t>(STOP_GRACE_MS, hard_limit_ms / 2);
    const int64_t elapsed   = elapsed_ms();
    const bool    past_hard = elapsed >= hard_limit_ms - grace;

    // After "ponderhit", the limits count from "go ponder". A search the
    // time manager would already have ended -- past its hard limit, or past
    // its soft limit at the end of an iteration while it pondered
    // (stop_on_ponderhit, soft_stop()) -- stops at once, and so does one
    // with a single move to play (single_move); the first check after
    // "ponderhit" says why. Any other goes on, under the same limits.
    if (ponder && !ponderhit_seen_) {
        ponderhit_seen_ = true;
        char t_now[32];
        format_time(t_now, sizeof(t_now), elapsed);
        if (single_move) {
            std::cout << "info string TM: ponderhit -- a single move,"
                         " playing at once [" << t_now << "]\n"
                      << std::flush;
        } else if (stop_on_ponderhit || past_hard) {
            char t_soft[32], t_hard[32];
            format_time(t_soft, sizeof(t_soft), soft_limit_ms);
            format_time(t_hard, sizeof(t_hard), hard_limit_ms);
            std::cout << "info string TM: ponderhit -- time up while"
                         " pondering (soft " << t_soft << " / hard "
                      << t_hard << "), playing at once [" << t_now << "]\n"
                      << std::flush;
        }
    }
    return single_move || stop_on_ponderhit || past_hard;
}

// =============================================================================
// SOFT STOP
// =============================================================================
// Called in the iterative deepening loop after each completed iteration.
// Returns true if we have used enough time and should not start a new iteration.
// Unlike should_stop(), this does not abort mid-iteration.

bool TimeManager::soft_stop() {
    if (stop)     return true;
    if (infinite) return false;
    const bool time_up = elapsed_ms() >= soft_limit_ms;
    // Pondering: the search goes on, deeper, until "ponderhit" or "stop".
    // A soft limit reached here is kept: the time manager would have ended
    // the search at this point, and should_stop() ends it at once when
    // "ponderhit" arrives.
    if (pondering) {
        if (time_up)
            stop_on_ponderhit = true;
        return false;
    }
    return time_up;
}

// =============================================================================
// EXTEND TIME
// =============================================================================
// Stretches the soft limit by the given factor when the search detects
// instability (PV change or score drop).
//
// Normal path (depth < EMERGENCY_DEPTH or new_soft <= hard):
//   soft = min(soft * factor, hard). The hard limit stays fixed.
//   Message: "TM: extend xF (reason) -- soft OLD -> NEW (hard H, headroom R) [T]"
//
// Complex position path (depth >= EMERGENCY_DEPTH and new_soft > hard, with
// a ceiling above the hard limit):
//   The position is genuinely deep AND unstable. Instead of capping soft at
//   hard, we raise hard to match soft, up to complex_limit_ms_: half the raw
//   remaining clock, set by start(). Both limits rise together on
//   subsequent extensions. This is triggered by real instability -- stable
//   positions at depth 25+ would have fired the easy-move reduction before
//   reaching here. With movestogo the ceiling is the hard limit itself, and
//   without a clock it is 0: neither takes this path.
//   Message: "TM: extend xF (reason, complex position) -- soft OLD -> NEW /
//             hard OLDH -> NEWH (absolute limit L, headroom R) [T]"

// Depth at which the complex position path is activated. This is intentionally
// a TM constant rather than a search constant -- it governs TM behavior directly.
// At depth < EMERGENCY_DEPTH, extend_time() always caps soft at hard (normal).
static constexpr int EMERGENCY_DEPTH = 25;

void TimeManager::extend_time(double factor, const char* reason, int depth) {
    if (infinite)      return;
    // Fixed movetime: the requested time is a contract, not a budget. Soft
    // and hard are already equal; the complex position path below would
    // also compute its ceiling from a clock that does not exist (zero).
    if (movetime > 0)  return;
    if (factor <= 1.0) return;  // Use reduce_time() to shrink

    int64_t new_soft = int64_t(double(soft_limit_ms) * factor);

    if (depth >= EMERGENCY_DEPTH && new_soft > hard_limit_ms
        && complex_limit_ms_ > hard_limit_ms) {
        // Complex position path: soft would exceed hard, so raise hard to match.
        // Both are capped at complex_limit_ms_, half the raw remaining clock --
        // the absolute ceiling for any single move regardless of instability.
        int64_t absolute_limit = complex_limit_ms_;
        new_soft               = std::min(new_soft, absolute_limit);
        int64_t old_soft       = soft_limit_ms;
        int64_t old_hard       = hard_limit_ms;
        soft_limit_ms          = new_soft;
        hard_limit_ms          = new_soft;  // hard matches soft exactly
        int64_t headroom       = absolute_limit - soft_limit_ms;

        char t_now[32], t_soft_old[32], t_soft_new[32],
             t_hard_old[32], t_hard_new[32], t_abs[32], t_head[32];
        format_time(t_now,      sizeof(t_now),      elapsed_ms());
        format_time(t_soft_old, sizeof(t_soft_old), old_soft);
        format_time(t_soft_new, sizeof(t_soft_new), soft_limit_ms);
        format_time(t_hard_old, sizeof(t_hard_old), old_hard);
        format_time(t_hard_new, sizeof(t_hard_new), hard_limit_ms);
        format_time(t_abs,      sizeof(t_abs),      absolute_limit);
        format_time(t_head,     sizeof(t_head),     headroom);

        std::cout << "info string TM: extend x" << factor;
        if (reason && reason[0]) std::cout << " (" << reason << ", complex position)";
        std::cout << " -- soft " << t_soft_old << " -> " << t_soft_new
                  << " / hard " << t_hard_old << " -> " << t_hard_new
                  << " (absolute limit " << t_abs << ", headroom " << t_head << ")"
                  << " [" << t_now << "]\n"
                  << std::flush;
    } else {
        // Normal path: soft is capped at hard as usual.
        int64_t old_soft = soft_limit_ms;
        soft_limit_ms    = std::min(new_soft, hard_limit_ms);
        int64_t headroom = hard_limit_ms - soft_limit_ms;

        char t_now[32], t_old[32], t_new[32], t_hard[32], t_head[32];
        format_time(t_now,  sizeof(t_now),  elapsed_ms());
        format_time(t_old,  sizeof(t_old),  old_soft);
        format_time(t_new,  sizeof(t_new),  soft_limit_ms);
        format_time(t_hard, sizeof(t_hard), hard_limit_ms);
        format_time(t_head, sizeof(t_head), headroom);

        std::cout << "info string TM: extend x" << factor;
        if (reason && reason[0]) std::cout << " (" << reason << ")";
        std::cout << " -- soft " << t_old << " -> " << t_new
                  << " (hard " << t_hard << ", headroom " << t_head << ")"
                  << " [" << t_now << "]\n"
                  << std::flush;
    }
}

// =============================================================================
// REDUCE TIME
// =============================================================================
// Shrinks the soft limit for easy positions -- the engine already knows what
// to play. Floored at MIN_TIME_MS to always spend a minimal amount of time.
//
// Callers (search.cpp go(), at depth >= 10):
//   - Winning mate found at root, once:   reduce_time(0.05, "mate found", true)
//   - PV and score stable for 5+ iterations, once per further stable
//     iteration (progressive):            reduce_time(EASY_REDUCE_FACTOR, "easy move")
// A single legal move never gets here: its search ends at depth 1, and a
// single move the tablebases keep is played before the iterative deepening
// loop (search.cpp go()).
//
// 'certain' marks a reduction that reflects a certain answer. With a fixed
// movetime only those apply: a found mate may end the search early, a
// heuristic "easy move" may not shorten the time the GUI asked for.

void TimeManager::reduce_time(double factor, const char* reason, bool certain) {
    if (infinite) return;
    // Fixed movetime: only a certain answer may shorten the requested time
    // (see above); a heuristic "easy move" may not.
    if (movetime > 0 && !certain) return;

    int64_t old_soft = soft_limit_ms;
    soft_limit_ms    = std::max<int64_t>(int64_t(double(soft_limit_ms) * factor), MIN_TIME_MS);
    int64_t headroom = hard_limit_ms - soft_limit_ms;

    char t_now[32], t_old[32], t_new[32], t_hard[32], t_head[32];
    format_time(t_now,  sizeof(t_now),  elapsed_ms());
    format_time(t_old,  sizeof(t_old),  old_soft);
    format_time(t_new,  sizeof(t_new),  soft_limit_ms);
    format_time(t_hard, sizeof(t_hard), hard_limit_ms);
    format_time(t_head, sizeof(t_head), headroom);

    std::cout << "info string TM: reduce x" << factor;
    if (reason && reason[0]) std::cout << " (" << reason << ")";
    std::cout << " -- soft " << t_old << " -> " << t_new
              << " (hard " << t_hard << ", headroom " << t_head << ")"
              << " [" << t_now << "]\n"
              << std::flush;
}

// =============================================================================
// CANCEL EASY MOVE
// =============================================================================
// Reverses a previous easy-move reduction before applying a time extension.
// Multiplies soft_limit by 1/reduce_factor (the reciprocal of whatever factor
// was used in the easy-move reduce_time call). Capped at hard_limit.
//
// A restoration is not a real extension -- it simply undoes the easy-move
// discount.
//
// With a fixed movetime no easy-move reduction was applied (reduce_time()
// skips it), so there is nothing to cancel.

void TimeManager::cancel_easy_move(double reduce_factor) {
    if (infinite)     return;
    // Fixed movetime: reduce_time() skipped every easy-move reduction, so
    // there is nothing to undo, and the soft limit must not grow either.
    if (movetime > 0) return;

    int64_t old_soft = soft_limit_ms;
    soft_limit_ms    = std::min<int64_t>(int64_t(double(soft_limit_ms) / reduce_factor), hard_limit_ms);
    int64_t headroom = hard_limit_ms - soft_limit_ms;

    char t_now[32], t_old[32], t_new[32], t_hard[32], t_head[32];
    format_time(t_now,  sizeof(t_now),  elapsed_ms());
    format_time(t_old,  sizeof(t_old),  old_soft);
    format_time(t_new,  sizeof(t_new),  soft_limit_ms);
    format_time(t_hard, sizeof(t_hard), hard_limit_ms);
    format_time(t_head, sizeof(t_head), headroom);

    std::cout << "info string TM: cancel easy"
              << " -- soft " << t_old << " -> " << t_new
              << " (hard " << t_hard << ", headroom " << t_head << ")"
              << " [" << t_now << "]\n" << std::flush;
}

// =============================================================================
// RESET
// =============================================================================

// Runs on the UCI thread with no search active (cmd_go() stops and joins a
// running search first), so clearing the stop flag here cannot race with a
// "stop" meant for a search that has not been launched yet.

void TimeManager::reset() {
    time_white        = 0;
    time_black        = 0;
    inc_white         = 0;
    inc_black         = 0;
    movetime          = 0;
    depth_limit       = 0;
    node_limit        = 0;        // no "go nodes" limit
    mate_limit        = 0;        // no "go mate" limit
    infinite          = false;
    wait_for_stop     = false;    // only "go infinite" sets it
    ponder            = false;    // only "go ponder" sets these two
    pondering         = false;
    stop_on_ponderhit = false;
    single_move       = false;
    ponderhit_seen_   = false;
    movestogo         = 0;
    move_overhead     = MOVE_OVERHEAD_DEFAULT;  // cmd_go() then sets the option
    soft_limit_ms     = 0;
    hard_limit_ms     = 0;
    complex_limit_ms_ = 0;
    stop              = false;
}
