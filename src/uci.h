// =============================================================================
// Last modified: 2026-12-08 12:36
// uci.h -- Universal Chess Interface protocol handler
//
// Reads commands from stdin line by line and dispatches them to the engine.
// Sends responses to stdout. All I/O is text-based as per the UCI spec.
//
// Reference: https://www.shredderchess.com/chess-features/uci-universal-chess-interface.html
//
// Facon 1.0 -- Oxido
//   - Initial implementation: full UCI command loop supporting uci, isready,
//     ucinewgame, position (startpos and fen), go, stop, setoption (Hash),
//     quit, and debug command d (display board).
//
// Facon 1.2 -- Rojo Vivo
//   - UCI threading: cmd_go() launches the search in a dedicated std::thread
//     (search_thread_) and returns immediately. The UCI loop can now read
//     stdin while the engine is searching, making "stop" functional.
//   - isatty()-gated prompt: the interactive "> " prompt is printed to stderr
//     only when stdin is a terminal.
//
// Facon 1.3 -- Yunque
//   - perft command: "perft N" counts leaf nodes to depth N from the current
//     position. "perft divide N" breaks the count down by first legal move.
//     Used to verify move generator correctness before any movegen changes.
//   - id name now uses FACON_VERSION from version.h (CMake-generated) instead
//     of a hardcoded string.
//
// Facon 1.4 -- Hoja
//   - bench command: "bench" or "bench depth N" searches a fixed set of 10
//     positions at a given depth (default 15) and reports total nodes, time,
//     and NPS. Used to measure the impact of optimization changes (LMR table,
//     move scores, make/unmake) by comparing NPS before and after.
//   - move_to_uci() deduplication: moved from static functions in search.cpp
//     and uci.cpp to a shared inline function in types.h.
//
// Facon 1.5 -- Espiga
//   - run_bench(): public entry point that wraps the private cmd_bench()
//     handler. Used by main.cpp to support invoking the benchmark from the
//     command line (./facon-1.5 bench). Accepts the same argument string as
//     the UCI "bench" command ("verbose", "depth N", or both).
//
// Facon 1.6 -- Temple
//   - "trace" command added: dumps the per-position coefficient vector
//     produced by trace_evaluate() (see eval.h). Includes a built-in
//     fidelity check comparing evaluate() against the score reconstructed
//     from the trace (strict equality; in 1.6 the two could legitimately
//     differ by up to 3 cp of blend rounding, so the check misfired on
//     many middlegame positions). Intended for inspection by humans and as
//     a ground truth for external tooling that consumes coefficient
//     vectors. Not part of the UCI spec.
//   - Comment audit pass: non-ASCII punctuation in comments replaced with
//     ASCII equivalents for portability. No functional changes.
//
// Facon 1.7 -- Filo
//   - Comment corrections only in this header: the 1.6 note above now
//     states the fidelity check's actual 1.6 behavior. With the
//     single-blend evaluation (see eval.cpp), strict equality is the
//     correct contract and the check is exact.
//
// Facon 1.8 -- Cabo
//   - "position" is atomic: the FEN and every move are checked on a scratch
//     board, and the current position changes only if all of them are
//     valid; otherwise an info string says what was rejected. The move
//     parser became a file-local helper of uci.cpp that takes the board.
//   - "go" accepts "nodes N", parses every value as a 64-bit integer, and
//     reports invalid or out-of-range values instead of silently dropping
//     the rest of the command. A search started with "go infinite" now
//     waits for "stop" or "quit" before sending bestmove, as UCI requires.
//   - The command loop ignores lines without tokens and, on end of input,
//     stops and joins a running search before returning.
//   - "eval" is rebuilt from the evaluation's per-group, per-side breakdown
//     and checks its total against evaluate(); "trace" also prints the
//     endgame scale and labels its coefficients by group. Both evaluate
//     with the UCI thread's own evaluation context, so they no longer share
//     the pawn cache with a running search.
//   - "bench" resets the per-game search tables before its first position,
//     so its node count no longer depends on the searches run before it in
//     the same session. In FACON_DEBUG builds it also prints the search
//     profile of the run, and the "profile" command prints the profile
//     accumulated since the last reset.
//   - "precision" (FACON_DEBUG builds only): searches again the nodes in
//     the pruning log's sample (PruneLog, search.h) and reports how often
//     each node pruning was wrong. "bench" starts a new log.
//   - "precision" also reports on the reduction decisions of late move
//     reductions, which the log now samples too.
//   - "precision" also reports on the moves that late move pruning and
//     futility pruning skip, which the log now samples too.
//   - Lazy SMP: the searches run on the search's pool of threads (Search,
//     search.h); search_thread_ is gone, and with it <thread>. New option
//     "Threads". "isready" clears the transposition table when a clear is
//     pending, with every search thread. "bench threads N" measures how the
//     search scales; "bench" alone keeps one thread.
//   - "bench" searches to depth 25 by default, no longer 18, and takes the
//     threads as a second plain number too ("bench 25 4").
//
// Facon 1.9 -- Vaina
//   - run_bench() and cmd_bench() return whether the bench ran -- false when
//     an option was refused --, so that the command-line bench can end with
//     an exit code that says so (main.cpp).
//   - Comments brought up to date with the commands: "setoption" names all
//     five options and says that their names are matched without regard to
//     case; "go" says that a depth, a movetime or a node count of 0 is
//     reported and ignored; "perft" gives the range of its depth.
//   - Comments of eval_ctx_ and "trace": evaluate() reads two caches of the
//     evaluation context now, of pawn structures and of the kings' pawn
//     terms (eval.h).
//   - Comments of "eval" and "trace": the first prints each king's danger
//     sums too, the second each king's counts of the king danger (eval.h).
//   - Comments of "eval" and "trace": the first prints the complexity too,
//     the second the position's counts of the complexity and the material
//     its transform reads (eval.h).
//   - Comment of "eval": it prints the verdict of the king and pawn against
//     king bitbase too (kpk.h).
//   - "spsa" (tune builds only, tune.h): prints the search's parameters as
//     the list an SPSA tuner starts from.
//   - The "Move Overhead" option: move_overhead_ holds it, and the comment
//     of "setoption" names it.
//   - The "UCI_Chess960" option: chess960_ holds it.
//   - The "MultiPV" option: multipv_ holds it; search.h, now included,
//     declares its default and its largest value.
//   - Pondering: the "Ponder" option, which ponder_ holds, "go ponder" and
//     the "ponderhit" command (cmd_ponderhit()). The comment of
//     "setoption" names every option again: "MultiPV" and "UCI_Chess960"
//     were missing from it.
//   - Comment of "go": "mate" and "searchmoves".
// =============================================================================

#pragma once

#include "board.h"
#include "eval.h"   // EvalContext, held by value in eval_ctx_
#include "timeman.h" // MOVE_OVERHEAD_DEFAULT, for move_overhead_
#include "search.h"  // MULTIPV_DEFAULT, for multipv_
#include <cstdint>
#include <sstream>
#include <string>

// =============================================================================
// UCI HANDLER
// =============================================================================

class UCI {
public:
    // Enter the main UCI loop. Reads from stdin until "quit" is received or
    // the input ends; in both cases a running search is stopped and waited
    // for before returning.
    void loop();

    // Run the benchmark once (with optional "verbose", the depth and the
    // threads, as the UCI "bench" command takes them) and return. Provided
    // as a public entry point so the binary can be invoked as
    // `./facon-X.Y bench [args]` without entering the UCI loop. Internally
    // constructs an istringstream and dispatches to cmd_bench(). Returns
    // whether the bench ran: false when an option was refused (cmd_bench()
    // has reported it and searched nothing).
    bool run_bench(const std::string& args);

private:
    // The current board position -- updated by "position" commands
    Board board_;

    // The "Move Overhead" option's value, in milliseconds (timeman.h).
    // cmd_go() copies it into the time manager before each search, on this
    // thread, so a search never reads it while "setoption" changes it.
    int64_t move_overhead_ = MOVE_OVERHEAD_DEFAULT;

    // The "UCI_Chess960" option: whether the GUI plays Chess960. A
    // "position" command reads its position under the rules it says
    // (Board::set_fen(), Board::set_startpos()), and the position keeps
    // them, along with the way castling is written (Board::move_to_uci());
    // a change applies from the next "position".
    bool chess960_ = false;

    // The "MultiPV" option: how many lines a search reports, the best first
    // (1 to MULTIPV_MAX, MULTIPV_DEFAULT by default, search.h). cmd_go()
    // hands it to the search (Search::start()); a change applies from the
    // next "go".
    int multipv_ = MULTIPV_DEFAULT;

    // The "Ponder" option: whether the GUI may ask the engine to ponder.
    // Nothing in the search changes with it, the time manager included;
    // with it on, bestmove names the move the engine would ponder on
    // ("bestmove X ponder Y"), which the GUI needs to send "go ponder".
    // cmd_go() hands it to the search (Search::start()); a change applies
    // from the next "go".
    bool ponder_ = false;

    // The search runs on the search's own threads (Searcher, search.h):
    // cmd_go() hands it over and returns, so the UCI loop keeps reading
    // stdin (specifically "stop" and "ponderhit") while the engine is
    // searching, and every command that must halt the search first stops
    // it and waits for it (Searcher.stop_and_wait()).

    // Evaluation context of the UCI thread (see EvalContext in eval.h), used
    // by the debug commands "eval" and "trace" when they call evaluate() for
    // their fidelity checks. The search has a context of its own, so these
    // commands can run while a search is in progress without touching its
    // caches.
    EvalContext eval_ctx_;

    // -------------------------------------------------------------------------
    // COMMAND HANDLERS
    // -------------------------------------------------------------------------

    // "uci" -- print engine identity and supported options, then "uciok"
    void cmd_uci();

    // "isready" -- respond with "readyok" once all initialization is
    // complete: the transposition table's pending clear, if any, is done
    // first, by every search thread
    void cmd_isready();

    // "ucinewgame" -- clear state from the previous game
    void cmd_ucinewgame();

    // "position startpos [moves ...]"
    // "position fen <fen> [moves ...]"
    // Atomic: the position is built on a scratch board and replaces the
    // current one only if the FEN and every move are valid. Otherwise the
    // current position is kept and an info string names the problem.
    void cmd_position(std::istringstream& ss);

    // "go [wtime X] [btime X] [winc X] [binc X] [movetime X] [depth X]
    //     [nodes X] [mate X] [movestogo X] [infinite] [ponder]
    //     [searchmoves M1 M2 ...]"
    // A search still running from a previous "go" is stopped and waited for
    // first. Values are 64-bit; an invalid value is reported and ignored
    // without affecting the rest of the command, and so is a depth, a
    // movetime, a node count or a mate of 0, which would limit nothing.
    // "ponder" searches on the opponent's time, until "ponderhit" or
    // "stop". "mate" looks for a mate in X moves; "searchmoves" restricts
    // the root to the legal moves after it, up to the next keyword.
    void cmd_go(std::istringstream& ss);

    // "stop" -- abort the current search immediately
    void cmd_stop();

    // "ponderhit" -- the opponent played the move the search ponders on:
    // the search goes on as a normal one (Searcher.ponderhit())
    void cmd_ponderhit();

    // "setoption name <name> value <value>" -- apply a configuration change:
    // "Hash" (the transposition table's size), "Threads" (the number of
    // search threads), "MultiPV" (the number of lines a search reports),
    // "Ponder" (whether bestmove names a move to ponder on),
    // "Move Overhead" (the time kept back on every move for it to reach
    // the GUI), one of the Syzygy tablebases' three options: "SyzygyPath"
    // (their folders), "SyzygyProbeDepth" and "SyzygyProbeLimit" (when the
    // search probes them), or "UCI_Chess960" (whether the GUI plays
    // Chess960). The name is matched without regard to case.
    void cmd_setoption(std::istringstream& ss);

    // "d" -- display the current board (debug command, not part of UCI spec)
    void cmd_display();

    // "eval" -- print the static evaluation of the current position broken
    // down by weight group and side (debug command, not part of UCI spec):
    // one row per group of eval_weights[], then the blend, material, mopup,
    // the verdict of the king and pawn against king bitbase, endgame scale
    // and the totals, each king's danger sums, the complexity of the
    // position, and a check of that total against evaluate(), so the user
    // can diagnose evaluation changes.
    void cmd_eval();

    // "trace" -- print the coefficient vector that trace_evaluate() produces
    // for the current position (debug command, not part of UCI spec), with
    // each non-zero coefficient labelled by its weight group, each king's
    // counts of the king danger, the one group kept per king, and the
    // position's counts of the complexity, with the material. Used to
    // inspect and validate the per-feature coefficient extraction that
    // external evaluation tooling consumes. The command also runs the
    // built-in fidelity check (evaluate() == score_from_trace()) and
    // reports the result; a mismatch means a bug in the trace, in the
    // reconstruction, or in the caches evaluate() reads.
    void cmd_trace();

    // "perft N" / "perft divide N" -- count leaf nodes to depth N (1 to
    // MAX_PLY - 1).
    // Not part of the UCI spec. Used to verify move generator correctness.
    // "perft N" prints total nodes and elapsed time.
    // "perft divide N" also prints the node count per first legal move.
    void cmd_perft(std::istringstream& ss);

    // "bench" / "bench N" / "bench depth N" -- search a fixed set of 10
    // positions at depth N (default 25) and report total nodes, time, and
    // NPS. Not part of the UCI spec. Used to measure optimization impact.
    // Deterministic: same depth always produces the same node count, also
    // after other searches in the session (it starts from a new game's
    // search tables), with one search thread whatever "Threads" says.
    // "bench N T" or "bench threads T" searches with T threads, to measure
    // scaling: its node count is not deterministic. In a FACON_DEBUG build it then
    // prints the search profile of the run, and leaves the run's pruning
    // log for "precision". Returns whether the bench ran: false when an
    // option was refused, which is reported and nothing searched.
    bool cmd_bench(std::istringstream& ss);

#ifdef FACON_DEBUG
    // "profile" -- print the search profile accumulated since the last reset
    // (by "go" and "bench" alike) and reset it. FACON_DEBUG builds only; not
    // part of the UCI spec. A running search is stopped and waited for
    // first.
    void cmd_profile();

    // "precision" -- search again, normally and to its depth, every position
    // in the pruning log's sample (by "go" and "bench" alike since the last
    // reset), print, for each node pruning, each move pruning and each kind
    // of reduction decision, how many of the sampled decisions that search
    // contradicts, and reset the log. FACON_DEBUG builds only; not part of
    // the UCI spec. A running search is stopped and waited for first; the
    // new searches use one thread.
    void cmd_precision();
#endif

#ifdef FACON_TUNE
    // "spsa" -- print the search's parameters as the list an SPSA tuner
    // starts from: name, type, value, range, step and learning rate, one
    // line each, in OpenBench's format (uci.cpp). Tune builds only (tune.h);
    // not part of the UCI spec.
    void cmd_spsa();
#endif
};

// Global UCI instance
extern UCI Uci;
