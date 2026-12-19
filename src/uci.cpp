// =============================================================================
// Last modified: 2026-12-08 12:36
// uci.cpp -- UCI protocol implementation
//
// Facon 1.0 -- Oxido
//   - Initial implementation: command dispatch loop, position parsing,
//     go command, setoption Hash, parse_move() via move generation.
//
// Facon 1.2 -- Rojo Vivo
//   - UCI threading: cmd_go() now launches the search in a dedicated
//     std::thread (search_thread_) and returns immediately.
//   - isatty()-gated prompt: the interactive "> " prompt is emitted to stderr
//     only when stdin is a terminal.
//
// Facon 1.3 -- Yunque
//   - perft command: static helper perft() recursively counts leaf nodes.
//     cmd_perft() handles "perft N" (total count + time) and
//     "perft divide N" (per-move breakdown + total). Operates on a copy
//     of board_ so the current position is not modified.
//   - id name now uses FACON_VERSION from version.h instead of a hardcoded
//     string. To change the version, edit CMakeLists.txt and rerun cmake.
//   - Race condition fix in cmd_ucinewgame(): if the search thread is still
//     active when "ucinewgame" arrives, it is joined before TT.clear() and
//     board_.set_startpos() execute. Previously TT.clear() (std::memset)
//     could race with TT.probe()/TT.store() in the search thread, causing
//     undefined behavior.
//
// Facon 1.4 -- Hoja
//   - bench command: "bench" or "bench depth N" searches a fixed set of 10
//     positions at a given depth (default 15) and reports per-position node
//     counts and a total NPS figure. Positions are hardcoded and chosen to
//     stress different engine features: LMR, NMP, quiescence, king safety,
//     pawn structure, mopup, aspiration windows, and NMP zugzwang guards.
//     Deterministic: same depth = same nodes. Used to measure speedup from
//     optimization changes by comparing NPS before and after.
//   - move_to_uci() deduplication: the static helper was identical in
//     search.cpp and uci.cpp. Moved to types.h as an inline function.
//     Both files now use the shared version.
//   - movestogo UCI parameter: "go ... movestogo N" is now parsed and passed
//     to TM.movestogo. Previously ignored with a hardcoded assumption of 30.
//
// Facon 1.5 -- Espiga
//   - cmd_setoption() Hash parse safety: replaced std::stoi() with the
//     same manual digit-parse pattern used by cmd_perft(). Release builds
//     are compiled with -fno-exceptions, so std::stoi on a non-numeric value
//     would call std::terminate() and crash the engine. Defensive against
//     malformed setoption commands (e.g. "setoption name Hash value abc").
//   - bench rebalancing: replaced 6 of 10 positions (1, 3, 7, 8, 9, 10) and
//     kept the other 4 (2, 4, 5, 6). Default depth raised from 15 to 18
//     for more meaningful measurements (1.4 set was 0.01% to 38.85% per
//     position at depth 18; new set is 2.7% to 16.7% -- much better
//     balanced). New BenchPosition struct couples each FEN with a label
//     describing the primary feature exercised. Verbose output now prints
//     position number, label, FEN, and the nodes/ms summary.
//   - cmd_eval(): new debug command "eval" that prints a per-component
//     breakdown of the static evaluation of the current position. Calls
//     evaluate_verbose() in eval.cpp. Used to diagnose evaluation changes
//     by comparing output before and after a code change. Not part of the
//     UCI spec; not in the search hot path.
//   - run_bench(): public wrapper around cmd_bench() so main.cpp can
//     dispatch the benchmark from the command line (./facon-1.5 bench
//     [verbose] [depth N]) without entering the UCI loop. Pure wrapper:
//     constructs an istringstream from the argument string and calls
//     cmd_bench() directly. No change to bench behaviour or output.
//
// Facon 1.6 -- Temple
//   - cmd_trace(): new debug command "trace" that calls trace_evaluate()
//     on the current position and prints the resulting coefficient vector
//     plus the additional_score scalar. Includes a built-in fidelity check
//     comparing evaluate() to the score reconstructed from the trace; any
//     mismatch is flagged in the output. Intended for inspection of the
//     coefficient layout that external evaluation tooling consumes. Not
//     part of the UCI spec; not in the search hot path.
//   - Comment audit pass: non-ASCII punctuation in comments replaced with
//     ASCII equivalents for portability. No functional changes.
//
// Facon 1.7 -- Filo
//   - cmd_setoption() Hash: the declared option range is now actually
//     enforced. The value is accumulated with saturating arithmetic
//     (immune to integer overflow regardless of digit count -- previously
//     a large enough value overflowed a plain int into undefined behavior
//     before any check could see it), then clamped to
//     [HASH_MIN_MB, HASH_MAX_MB] with an explanatory info string. Before
//     resizing, the search thread is brought to a clean stop (same
//     signal-then-join pattern as ucinewgame/stop), closing a race between
//     resize() and TT probes from a live search. All Hash diagnostics are
//     UCI-valid "info string" lines on stdout.
//   - cmd_uci(): the Hash option line is built from HASH_DEFAULT_MB /
//     HASH_MIN_MB / HASH_MAX_MB (tt.h) instead of hardcoded numbers, so
//     the advertised range and the enforced range cannot diverge.
//   - cmd_trace(): the additional_score label now reads "material + mopup"
//     -- king safety stopped living in additional_score when it became a
//     tunable group in 1.6, but the label was never updated. The strict
//     equality fidelity check is unchanged: with the single-blend
//     evaluation (see eval.cpp) it is now the correct contract.
//   - cmd_go(): "go depth" is clamped to MAX_PLY - 1 with an explanatory
//     info string -- the same declare-and-enforce principle as the Hash
//     option. Unclamped requests previously reached LMR_table[depth] out
//     of bounds inside the search.
//   - cmd_ucinewgame(): also resets the per-game search tables
//     (Searcher.new_game() -- continuation history).
//
// Facon 1.8 -- Cabo
//   - cmd_position() is atomic. The FEN (validated by Board::set_fen()) and
//     every move are applied to a scratch board, and board_ is replaced
//     only if all of them are valid. Otherwise an info string names the
//     problem and the previous position stays: "FEN invalid (<reason>)",
//     "move <m> illegal" or "position command invalid", each followed by
//     "position unchanged". Previously an illegal move was skipped and the
//     moves after it were applied with the wrong side to move, silently.
//   - parse_move() is a file-local helper that takes the board and tests
//     legality only for the move whose text matches: one board copy per
//     move instead of one per pseudo-legal move, same result.
//   - cmd_go(): a search still running from a previous "go" is stopped and
//     joined before the time manager is reset (it used to be reset under
//     the live search, then joined without a stop). Every value is parsed
//     as a 64-bit integer with saturation; a missing or invalid value is
//     reported ("<name> value invalid, ignored") and no longer drops the
//     rest of the command, and an out-of-range one is clamped with a
//     message. New "nodes N" limit. "go infinite" now holds bestmove until
//     "stop" or "quit" even when the search ends on its own (a single legal
//     move or a mate in 1 used to answer at once).
//   - loop(): the token is fresh for every line and lines without tokens
//     are skipped -- a blank line with a Windows "\r" used to repeat the
//     previous command (a second bestmove for one "go"). On "quit" and on
//     end of input alike, a running search is stopped and joined; end of
//     input during a search used to abort the process.
//   - cmd_bench(): asserts that its constant FENs are accepted, now that
//     set_fen() validates and reports.
//   - cmd_eval() prints the breakdown itself, from breakdown_evaluate() (the
//     walk evaluate() runs, recorded per weight group and per side): one row
//     per group with White, Black and White-minus-Black columns and the raw
//     poles, then the single blend, material, mopup with its reason, the
//     endgame scale with its signature, the totals, and a check against
//     evaluate(). The old breakdown, printed by eval.cpp, left the threat
//     term out of its total and never showed the endgame scale.
//   - cmd_trace() prints the endgame scale factor too (it takes part in the
//     reconstruction) and labels each non-zero coefficient pair with its
//     group and its square or offset.
//   - Both commands evaluate with the UCI thread's own context, eval_ctx_
//     (uci.h); before, they shared the pawn cache with a running search.
//   - Comments of cmd_eval() and cmd_trace() updated: evaluate() now takes
//     material and the piece-square terms from the board's running sums,
//     while the breakdown and the trace count them from scratch, so both
//     checks against evaluate() cover those sums too.
//   - cmd_bench() starts from the per-game state of a new game
//     (Searcher.new_game()). It used to inherit the continuation history
//     of the searches run before it in the same session, so its node count
//     depended on them; run first in a process, it reports what it always
//     did.
//   - The search profile (FACON_DEBUG builds only; SearchProfile in
//     search.h): cmd_bench() resets it before its first position and
//     prints it after the results, and the new "profile" command
//     (cmd_profile()) prints what has accumulated since the last reset and
//     resets it.
//   - cmd_bench() measures with a table of BENCH_HASH_MB (16 MB) whatever
//     Hash the session has, and gives the session its size back afterwards;
//     its header line names the size. It used to search with the table it
//     found, so a "setoption Hash" earlier in the session changed its node
//     count.
//   - The "precision" command (FACON_DEBUG builds only; cmd_precision())
//     searches again, at its depth, every node in the pruning log's sample
//     (PruneLog, search.h) and reports, for each node pruning, how many of
//     its decisions that search contradicts. cmd_bench() resets the log
//     before its first position, so after a bench the sample is the
//     bench's.
//   - "precision" also judges the reduction decisions the log now keeps:
//     a reduced move whose reduced search failed low is wrong when the
//     position after it, searched at the move's full depth, scores better
//     than alpha for the side that played it.
//   - "precision" also judges the moves that late move pruning and
//     futility pruning skip, now in the log, as it judges a reduced move. A
//     move skipped at depth 1, whose full depth is 0, is searched with a
//     quiescence search (Searcher.quiescence_value()), as the search would
//     have searched it: go() reads a depth limit of 0 as no limit.
//   - Comment correction: the per-game search tables that cmd_ucinewgame()
//     and cmd_bench() reset through Searcher.new_game() are now the
//     continuation history and the correction history (search.h).
//   - Comment correction: the butterfly history joins them; each search
//     halves it rather than clearing it (search.h), so the bench carries it
//     from one position to the next as well.
//   - Lazy SMP: the searches run on the search's pool of threads (Search,
//     search.h), and the UCI thread hands them over and waits. cmd_go()
//     starts the search with Searcher.start(), which returns at once; the
//     pool's main thread prints bestmove, after the "go infinite" wait,
//     which no longer polls the stop flag every 20 ms (STOP_POLL_INTERVAL is
//     gone) but sleeps until Searcher.stop() wakes it. search_thread_ is
//     gone: every command that used to signal and join it calls
//     Searcher.stop_and_wait(). New "Threads" option, 1 to THREADS_MAX
//     (search.h), parsed and reported as "Hash" is -- both through
//     parse_option_count() --; changing it stops a running search first.
//     The transposition table is cleared at "isready" (and before a search
//     that no "isready" preceded) by every thread, after a "Hash" change or
//     a "ucinewgame" (TT.request_clear()): no longer on the spot, on the
//     UCI thread alone. "bench threads N" searches with N threads, to
//     measure scaling; without it the bench uses one thread, whatever
//     "Threads" says, and its output and node count are as before. With
//     more than one, it says that the node count is not a signature.
//     "precision" searches with one thread.
//   - The bench's default depth is 25, no longer 18: at 18 some of its
//     positions took 200 to 300 ms, too short for the node rate to be
//     measured well. A second plain number gives the threads, as "threads
//     N" does ("bench 25 4"); both counts are read as the options' values
//     are (parse_option_count()), so no number overflows, and a depth
//     outside 1 to MAX_PLY - 1 is refused like a thread count outside 1 to
//     THREADS_MAX.
//   - Syzygy tablebases (syzygy.h): three new options. "SyzygyPath", a
//     string, default <empty>, names the tables' folders; its value is the
//     rest of the setoption line as it came, but for the blanks around it,
//     so a folder's name keeps its spaces. Changing it stops a running
//     search first and loads the tables (Syzygy::load()), which says what
//     it found. "SyzygyProbeDepth" (default 1, 1 to 100) and
//     "SyzygyProbeLimit" (default 7, 0 to 7) are counts, parsed and
//     reported as "Hash" and "Threads" are; a search reads them as it
//     starts.
//
// Facon 1.9 -- Vaina
//   - cmd_setoption(): an option's name is matched without regard to case
//     (same_option_name()), as the UCI specification asks: "setoption name
//     hash value 64" sets Hash. A name in another case used to be ignored in
//     silence. The messages of the two Syzygy counts print the name as the
//     engine declares it.
//   - cmd_go(): "depth 0", "movetime 0" and "nodes 0" are reported
//     ("<name> value invalid, ignored"), like any other value that cannot be
//     used. A 0 reads as "not given", so they were dropped in silence and
//     the search ran without the limit the command seemed to set.
//   - perft() tests legality as the search does -- make the move, see
//     whether the mover's king is attacked, unmake -- instead of calling
//     Board::is_legal(), which copies the whole board for every move it
//     tests: the same counts, about thirty times faster. Its comment said
//     the moves at depth 1 were counted without being made.
//   - cmd_perft(): the depth is read as the options' counts are
//     (parse_option_count()), from 1 to MAX_PLY - 1, and any other text gets
//     one message, "perft: invalid depth (1 to 255)". The hand-written
//     parser overflowed an int on any number above 2,147,483,647.
//     "perft divide" prints its moves with move_to_uci() and tests legality
//     as perft() does.
//   - cmd_eval() and cmd_trace() build their text in a string stream and
//     write it in one piece, as "precision" does: their column manipulators
//     no longer act on std::cout, which the search threads print to.
//   - cmd_bench() and run_bench() return whether the bench ran -- false when
//     an option was refused --, for the command line's exit code (main.cpp).
//   - Comment correction: the bench's default depth is 25.
//   - cmd_precision(): a record whose position has a single legal move is
//     skipped by counting its moves. The search used to answer such a
//     position without searching, and the command skipped the records
//     whose search returned depth 0; the search now plays the move after
//     an iteration at depth 1 (search.cpp go()), not at the record's
//     depth, so the count decides instead.
//   - Comments of "eval" and "trace": their checks against evaluate() also
//     compare eval_weights[] with the packed copy of the weights that the
//     evaluation adds (eval.cpp).
//   - cmd_trace(): the dump's columns are wider, for the mobility tables
//     (eval.h): four digits for a slot index (NUM_WEIGHTS passed 1000) and
//     sixteen characters for a group name ("MOBILITY_KNIGHT" has fifteen).
//     Its comment says how to read an offset in a mobility table.
//   - Comments of "eval" and "trace": evaluate() also takes each king's
//     shelter and storm from a cache of the evaluation context (eval.h),
//     which their checks exercise too.
//   - cmd_eval() prints each king's danger sums before the transform, under
//     the totals: the KING_DANGER row holds the penalties the transform made
//     of them (eval.h). cmd_trace() dumps each king's counts of the
//     KING_DANGER pairs after the coefficients, among which that group's
//     slots are always 0.
//   - cmd_eval() prints the complexity of the position under the danger
//     sums: the endgame value its transform read, the sum of its terms and
//     the adjustment, which the COMPLEXITY row holds (eval.h). cmd_trace()
//     prints the material within additional_score, which the transform
//     reads, and dumps the position's counts of the COMPLEXITY pairs after
//     the danger counts; that group's slots are always 0 among the
//     coefficients too.
//   - cmd_eval() prints the verdict of the king and pawn against king
//     bitbase (kpk.h) after the mopup, with the bonus a won position gets,
//     and names the endgame scale of a drawn one; cmd_trace()'s
//     additional_score counts that bonus too, and its label says so.
//   - The tune build (tune.h): "uci" lists the search's parameters as spin
//     options, "setoption" sets them -- in their ranges, as it does the
//     counts --, and the new "spsa" command prints them as the list an
//     SPSA tuner starts from. A normal build has none of the three.
//   - The "Move Overhead" option (timeman.h): milliseconds, 0 to
//     MOVE_OVERHEAD_MAX, default 100, the margin the time manager always
//     kept. "setoption" checks it as it does the other counts and keeps it
//     in move_overhead_; cmd_go() hands it to the time manager.
//   - Chess960: the "UCI_Chess960" option, a check, off by default. On, a
//     "position" command reads its position under the rules of Chess960 --
//     the castling field in standard FEN, X-FEN or Shredder-FEN, the king
//     and the rooks on any squares those rules allow --, and castling is
//     written as UCI's Chess960 writes it, the king taking its own rook:
//     in "bestmove", "info ... pv", "currmove", the moves of "position"
//     and perft's divide, all through Board::move_to_uci(). Off, nothing
//     changes. "precision" reads its records under the rules of Chess960,
//     which take any position either game leaves.
//   - MultiPV: the "MultiPV" option, a count from 1 to MULTIPV_MAX (search.h),
//     1 by default: how many lines a search reports, the best first.
//     "setoption" checks it as it does the other counts and keeps it in
//     multipv_; cmd_go() hands it to the search. The bench and "precision"
//     report one line, whatever the option says.
//   - Pondering: the "Ponder" option, a check, off by default, which
//     ponder_ holds; with it on, bestmove names the move to ponder on.
//     "go ponder" searches on the opponent's time (TM.ponder, timeman.h)
//     whatever the option says, and the new "ponderhit" command turns it
//     into a normal search (cmd_ponderhit()).
//   - cmd_go(): "searchmoves" restricts the root to the legal moves after
//     it, up to the next keyword (is_go_keyword()); a token that is no
//     legal move is reported and skipped, and with none left the search
//     searches every move and says so. The moves go to the search
//     (Searcher.start()).
//   - cmd_go(): "mate N" looks for a mate in N moves (TM.mate_limit), read
//     as a depth is -- 0 refused, more than MAX_PLY / 2 clamped -- where
//     the keyword used to be ignored.
// =============================================================================

#include "version.h"
#include "uci.h"
#include "search.h"
#include "syzygy.h"
#include "tt.h"
#include "timeman.h"
#include "movegen.h"
#include "eval.h"
#include <iostream>
#include <sstream>
#include <string>
#include <chrono>
#include <iomanip>  // std::setw, std::setprecision -- the columns of "eval",
                    // "trace" and "precision"
#include <vector>   // std::vector -- the token list of a "go" command
#include <algorithm> // std::find() -- the moves of "searchmoves" (cmd_go())
#ifdef _WIN32
#  include <io.h>
#  define IS_INTERACTIVE() (_isatty(_fileno(stdin)))
#else
#  include <unistd.h>
#  define IS_INTERACTIVE() (isatty(fileno(stdin)))
#endif

// Global instance
UCI Uci;

// =============================================================================
// MOVE PARSING
// =============================================================================
// Parse a UCI move string (e.g. "e2e4", "e7e8q") into a Move, in the given
// position. We generate all pseudo-legal moves, find the one whose UCI
// string matches, and accept it only if it is legal; MOVE_NONE otherwise.
// The strings are the ones the engine prints (Board::move_to_uci()), so
// castling is read as it is written in the position: the king taking its
// own rook under the rules of Chess960 ("e1h1"), the king's move to its
// castling square in standard chess ("e1g1"), and in Chess960 the latter
// is not castling at all.
// The text comparison comes first because is_legal() copies the board:
// testing legality only for the matching move costs one copy per parsed
// move instead of one per pseudo-legal move tried, which kept a long
// "position ... moves" list measurably slow. UCI strings are unique among
// pseudo-legal moves, in either notation (see Board::move_to_uci()), so
// the order of the two tests cannot change the result.

static Move parse_move(const Board& board, const std::string& str) {
    MoveList moves;
    generate_all_moves(board, moves);  // pseudo-legal: may leave the king in check

    for (int i = 0; i < moves.count; i++) {
        Move m = moves.moves[i];
        // Cheap text test first: a string compare, no board copy.
        if (board.move_to_uci(m) != str) continue;
        // The only candidate with this text. If it is not legal (it would
        // leave our king in check), no other move can match, so the token
        // is rejected right away.
        return board.is_legal(m) ? m : MOVE_NONE;
    }
    return MOVE_NONE;  // no pseudo-legal move has this text
}

// Returns a token from the input made safe to echo in an info string.
// stdout must stay ASCII, so any byte outside printable ASCII becomes '?',
// and a token longer than any real move is cut short with "...".
static std::string printable_token(const std::string& token) {
    // The longest real UCI move is 5 characters ("e7e8q"). 16 leaves room
    // for anything recognizable while keeping a pasted wall of text from
    // flooding the GUI log.
    constexpr size_t MAX_ECHO = 16;
    std::string out;
    for (size_t i = 0; i < token.size() && i < MAX_ECHO; i++) {
        // Printable ASCII is the range 0x21 ('!') to 0x7E ('~'); spaces
        // cannot occur inside a token. unsigned char so that bytes above
        // 0x7F (UTF-8) compare as large values, not negative ones.
        unsigned char c = static_cast<unsigned char>(token[i]);
        out += (c > ' ' && c <= '~') ? char(c) : '?';
    }
    if (token.size() > MAX_ECHO) out += "...";
    return out;
}

// =============================================================================
// COMMAND: uci
// =============================================================================

void UCI::cmd_uci() {
    std::cout << "id name Facon " << FACON_VERSION << "\n";
    std::cout << "id author Carlos M. Canavessi\n";
    std::cout << "\n";
    std::cout << "option name Hash type spin default " << HASH_DEFAULT_MB
              << " min " << HASH_MIN_MB
              << " max " << HASH_MAX_MB << "\n";
    std::cout << "option name Threads type spin default " << THREADS_DEFAULT
              << " min 1"
              << " max " << THREADS_MAX << "\n";
    std::cout << "option name MultiPV type spin default " << MULTIPV_DEFAULT
              << " min 1"
              << " max " << MULTIPV_MAX << "\n";
    std::cout << "option name Ponder type check default false\n";
    std::cout << "option name Move Overhead type spin default "
              << MOVE_OVERHEAD_DEFAULT
              << " min 0"
              << " max " << MOVE_OVERHEAD_MAX << "\n";
    std::cout << "option name SyzygyPath type string default <empty>\n";
    std::cout << "option name SyzygyProbeDepth type spin default "
              << Syzygy::PROBE_DEPTH_DEFAULT
              << " min " << Syzygy::PROBE_DEPTH_MIN
              << " max " << Syzygy::PROBE_DEPTH_MAX << "\n";
    std::cout << "option name SyzygyProbeLimit type spin default "
              << Syzygy::PROBE_LIMIT_DEFAULT
              << " min " << Syzygy::PROBE_LIMIT_MIN
              << " max " << Syzygy::PROBE_LIMIT_MAX << "\n";
    std::cout << "option name UCI_Chess960 type check default false\n";
#ifdef FACON_TUNE
    // The tune build's parameters (tune.h), a spin option each.
    int count = 0;
    const TuneParam* params = SearchWorker::tune_params(count);
    for (int i = 0; i < count; i++)
        std::cout << "option name " << params[i].name
                  << " type spin default " << params[i].def
                  << " min " << params[i].min
                  << " max " << params[i].max << "\n";
#endif
    std::cout << "uciok\n" << std::flush;
}

// =============================================================================
// COMMAND: isready
// =============================================================================

void UCI::cmd_isready() {
    // Initialization happens at startup, except the transposition table's
    // clear after a "Hash" change or a "ucinewgame": it waits for this
    // command, which UCI sends when the engine may take its time, and is
    // done by every search thread (it does nothing while a search runs).
    Searcher.clear_tt_if_pending();
    std::cout << "readyok\n" << std::flush;
}

// =============================================================================
// COMMAND: ucinewgame
// =============================================================================

void UCI::cmd_ucinewgame() {
    // Stop and wait for the search before touching shared state. If
    // "ucinewgame" arrives while the engine is still searching (e.g. after
    // an abrupt "stop" + "ucinewgame" sequence), clearing the tables would
    // race with the search threads, causing undefined behavior. Waiting
    // first guarantees they are idle.
    Searcher.stop_and_wait();
    // The TT is to be cleared: entries from a previous game can mislead the
    // search. The clear itself waits for "isready" or the next search (see
    // cmd_isready()), where every search thread does a part of it.
    TT.request_clear();
    // Per-game search tables (the butterfly, continuation and correction
    // histories) of every search thread, each cleared by its own thread.
    Searcher.new_game();
    board_.set_startpos();
}

// =============================================================================
// COMMAND: position
// =============================================================================
// Syntax: position startpos [moves e2e4 e7e5 ...]
//         position fen <fen_string> [moves ...]
//
// With "UCI_Chess960" on, the position is read under the rules of Chess960:
// the FEN's castling field may name rooks anywhere on the back rank (X-FEN
// or Shredder-FEN), and castling in the moves is the king taking its own
// rook ("e1h1"), as the engine writes it too. Off, the standard rules, and
// castling is "e1g1".
//
// Atomic: the position is built on a scratch board, and board_ is replaced
// only once the FEN and every move have been accepted. On the first
// problem an info string says what was rejected and the previous position
// stays -- a GUI log then shows exactly where engine and GUI diverged,
// instead of the engine silently playing on from a different position.
//   info string FEN invalid (<reason>), position unchanged
//   info string move <move> illegal, position unchanged
//   info string position command invalid, position unchanged

void UCI::cmd_position(std::istringstream& ss) {
    // Scratch board: board_ is not touched until the very end, so every
    // early return below leaves the current position exactly as it was.
    Board pos;
    std::string token;
    ss >> token;

    // Both read the position under the rules "UCI_Chess960" says, and the
    // position keeps them: they decide which castling rights a FEN keeps,
    // and how castling is written and read (Board::move_to_uci()), here
    // for the moves below and in the search's output.
    if (token == "startpos") {
        pos.set_startpos(chess960_);
        // Only "moves" (or nothing) may follow.
        if (ss >> token && token != "moves") {
            std::cout << "info string position command invalid, position unchanged\n"
                      << std::flush;
            return;
        }
    }
    else if (token == "fen") {
        // The FEN is every token up to "moves" or the end of the line;
        // set_fen() checks the field count along with everything else.
        std::string fen;
        while (ss >> token && token != "moves") {
            if (!fen.empty()) fen += ' ';
            fen += token;
        }
        std::string error;
        if (!pos.set_fen(fen, &error, chess960_)) {
            std::cout << "info string FEN invalid (" << error
                      << "), position unchanged\n" << std::flush;
            return;
        }
        // After the loop, 'token' is either "moves" or the last FEN field
    }
    else {
        std::cout << "info string position command invalid, position unchanged\n"
                  << std::flush;
        return;
    }

    // Apply the move list if present. Each move must be legal in the
    // position reached so far; one that is not rejects the whole command.
    if (token == "moves") {
        while (ss >> token) {
            Move m = parse_move(pos, token);
            if (m == MOVE_NONE) {
                std::cout << "info string move " << printable_token(token)
                          << " illegal, position unchanged\n" << std::flush;
                return;
            }
            pos.make_move(m);
        }
    }

    // Everything accepted: the new position replaces the old one in a
    // single assignment.
    board_ = pos;
}

// =============================================================================
// COMMAND: go
// =============================================================================
// Syntax: go [wtime X] [btime X] [winc X] [binc X] [movestogo X]
//            [movetime X] [depth X] [nodes X] [mate X] [infinite] [ponder]
//            [searchmoves M1 M2 ...]
//
// "ponder" searches on the opponent's time, in the position after the move
// the GUI expects the opponent to play (the last of "position"): nothing
// stops it on time until "ponderhit" (cmd_ponderhit()), and bestmove waits
// for "ponderhit" or "stop". Its limits are those of the clock it comes
// with, counted from this command (TM.ponder, timeman.h). It is accepted
// whatever the "Ponder" option says.
//
// "mate X" searches for a mate in X moves (TM.mate_limit, timeman.h): the
// search stops once it finds one, for either side, as the info line counts
// it (MATE SEARCH, go(), search.cpp). The other limits given still apply;
// with none, and no clock, only the mate, "stop" or the deepest iteration
// ends it. X is read as a depth is, and clamped to MAX_PLY / 2: a mate in
// X moves is 2X - 1 plies away, and the deepest iteration searches
// MAX_PLY - 1.
//   info string mate value too large, clamped to <MAX_PLY / 2>
//
// "searchmoves" restricts the root to the moves after it, up to the next
// keyword or the end of the line: UCI does not say that it comes last, and
// no move is written like a keyword. A token that is not a legal move of
// the position is reported and skipped, and a move named twice counts
// once. When none is left, the search searches every move, and says so.
//   info string searchmoves move <token> illegal, ignored
//   info string searchmoves no legal move given, searching all moves
//
// Values are parsed as 64-bit integers with saturation, never with
// operator>> into an int: a value past the int range used to leave the
// stream in a failed state and silently drop every parameter after it. A
// missing or non-numeric value is reported and the token is left in place,
// so it is read again as the next keyword ("go wtime btime 1000" still
// sets btime). Unknown keywords are ignored, as the UCI specification asks.
//   info string <name> value invalid, ignored
//   info string <name> value too large, clamped to <max>
//   info string <name> value too small, clamped to <min>
//   info string depth value too large, clamped to <MAX_PLY - 1>
// The four clock values (wtime, btime, winc, binc) may be negative: some
// GUIs let a clock run past zero before reporting it. All other values
// must be non-negative. 0 means "not given" for every limit, so a depth, a
// movetime, a node count or a mate of 0 would limit nothing: those four
// are reported as invalid and ignored, like a value that is not a number.

// Bound for every 64-bit "go" value except depth and mate, which have bounds
// of their own (cmd_go()). 10^15 ms is about 31,700 years and 10^15 nodes
// is beyond any search; the bound keeps the time manager's products and 2/5
// caps far from int64 overflow.
static constexpr int64_t GO_VALUE_MAX = 1000000000000000LL;

// Parses a decimal integer token for a "go" parameter. Returns false if the
// token is not a number; a leading '-' is accepted only when allow_negative.
// The magnitude saturates at GO_VALUE_MAX ('clamped' reports it), so no
// number of digits can overflow the accumulator.
static bool parse_go_value(const std::string& token, bool allow_negative,
                           int64_t& value, bool& clamped) {
    size_t i        = 0;
    bool   negative = false;
    // An optional leading '-', only where negatives make sense (clocks).
    // A '+' sign is not accepted anywhere; no GUI sends one.
    if (allow_negative && !token.empty() && token[0] == '-') {
        negative = true;
        i = 1;
    }
    // An empty token, or a bare "-", has no digits: not a number.
    if (i >= token.size()) return false;

    int64_t v = 0;
    clamped = false;
    for (; i < token.size(); i++) {
        char c = token[i];
        // Any non-digit makes the whole token invalid -- including after
        // saturation, so "99999999999999999999x" is rejected, not clamped.
        if (c < '0' || c > '9') return false;
        if (!clamped) {
            // v <= GO_VALUE_MAX (10^15) before this step, so v * 10 + 9 is
            // at most about 10^16: far from the int64 limit (9.2 * 10^18).
            v = v * 10 + (c - '0');
            if (v > GO_VALUE_MAX) {
                // Saturate and stop accumulating; the remaining characters
                // are still checked to be digits.
                v = GO_VALUE_MAX;
                clamped = true;
            }
        }
    }
    value = negative ? -v : v;
    return true;
}

// Whether a token is one of the keywords of "go": the moves of
// "searchmoves" end at the first one that is (cmd_go()). No move is
// written like any of them.
static bool is_go_keyword(const std::string& token) {
    return token == "wtime"     || token == "btime"
        || token == "winc"      || token == "binc"
        || token == "movestogo" || token == "movetime"
        || token == "depth"     || token == "nodes"
        || token == "mate"      || token == "infinite"
        || token == "ponder"    || token == "searchmoves";
}

void UCI::cmd_go(std::istringstream& ss) {
    // A search still running from a previous "go" (a GUI that did not send
    // "stop" first) is stopped and waited for before anything is reset: it
    // reads the same time manager, and under "go infinite" it would never
    // end on its own. It prints its own bestmove on the way out, as with
    // every command that halts a search (signal-then-join).
    Searcher.stop_and_wait();

    // Clears every limit and the stop flag, on this thread, before the new
    // search thread exists, and gives the time manager the "Move Overhead"
    // option's value (timeman.h), which reset() set back to its default.
    TM.reset();
    TM.move_overhead = move_overhead_;

    // The parameters are split into tokens first, instead of being read
    // straight from the stream with operator>>, so the parser can look at
    // the token after a keyword and, when it is not a valid value, leave it
    // unconsumed: "go wtime btime 1000" still sets btime.
    std::vector<std::string> tokens;
    for (std::string t; ss >> t; )
        tokens.push_back(t);

    // The root moves of "searchmoves", legal moves of the position, each
    // once; none for every move. searchmoves_given: the keyword came, with
    // a legal move or not.
    MoveList search_moves;
    bool     searchmoves_given = false;

    for (size_t i = 0; i < tokens.size(); i++) {
        const std::string& key = tokens[i];

        if (key == "searchmoves") {
            // Its moves run to the next keyword or the end of the line. A
            // token that is no legal move of the position is reported and
            // skipped, and a move named twice is kept once -- which also
            // keeps the list within the position's legal moves, so it never
            // outgrows MoveList.
            searchmoves_given = true;
            while (i + 1 < tokens.size() && !is_go_keyword(tokens[i + 1])) {
                const std::string& token = tokens[++i];
                const Move m = parse_move(board_, token);
                if (m == MOVE_NONE) {
                    std::cout << "info string searchmoves move "
                              << printable_token(token) << " illegal, ignored\n"
                              << std::flush;
                    continue;
                }
                if (std::find(search_moves.moves,
                              search_moves.moves + search_moves.count, m)
                    == search_moves.moves + search_moves.count)
                    search_moves.add(m);
            }
            continue;
        }
        if (key == "infinite") {
            TM.infinite      = true;   // no time limit
            TM.wait_for_stop = true;   // bestmove only after "stop" / "quit"
            continue;
        }
        if (key == "ponder") {
            TM.ponder    = true;   // on the opponent's time, from now
            TM.pondering = true;   // until "ponderhit" clears it
            continue;
        }

        // Every other known keyword takes one numeric value.
        bool is_clock = (key == "wtime" || key == "btime"
                      || key == "winc"  || key == "binc");
        bool known    = is_clock || key == "movetime" || key == "movestogo"
                     || key == "depth" || key == "nodes" || key == "mate";
        if (!known) continue;  // unknown keyword: ignored, as UCI requires

        // The value is the next token. If there is none (end of line) or it
        // is not a valid number for this parameter, the keyword is reported
        // and ignored; the clock values accept a sign, the others do not.
        int64_t value   = 0;
        bool    clamped = false;
        if (i + 1 >= tokens.size()
            || !parse_go_value(tokens[i + 1], is_clock, value, clamped)) {
            std::cout << "info string " << key << " value invalid, ignored\n"
                      << std::flush;
            continue;  // the offending token, if any, is read as a keyword
        }
        i++;  // the value is consumed

        // A depth, a movetime, a node count or a mate of 0 is no limit at
        // all: the time manager and the search read 0 as "not given", so
        // the search would run exactly as if the keyword were absent, while
        // the command looked as if it had set a limit. Reported like any
        // other value that cannot be used; the token is a number, so it
        // stays consumed. (The clocks, the increments and movestogo keep
        // their 0: for them it is a real value, or the plain absence the
        // GUI meant.)
        if (value == 0
            && (key == "depth" || key == "movetime" || key == "nodes"
                || key == "mate")) {
            std::cout << "info string " << key << " value invalid, ignored\n"
                      << std::flush;
            continue;
        }

        if (key == "depth") {
            // Declare-and-enforce, same principle as the Hash option: the
            // search indexes depth-sized tables (LMR_table) and caps lines
            // at MAX_PLY - 1, so a larger request is clamped and reported.
            if (value > MAX_PLY - 1) {
                value = MAX_PLY - 1;
                std::cout << "info string depth value too large, clamped to "
                          << (MAX_PLY - 1) << "\n" << std::flush;
            }
            TM.depth_limit = int(value);
            continue;
        }

        if (key == "mate") {
            // The same principle: a mate in N moves is 2N - 1 plies away,
            // and the deepest iteration searches MAX_PLY - 1, so a mate in
            // more than MAX_PLY / 2 moves is beyond any of them. Clamped
            // and reported.
            if (value > MAX_PLY / 2) {
                value = MAX_PLY / 2;
                std::cout << "info string mate value too large, clamped to "
                          << (MAX_PLY / 2) << "\n" << std::flush;
            }
            TM.mate_limit = int(value);
            continue;
        }

        // The value saturated at +/-GO_VALUE_MAX: report it, then use the
        // clamped value. A negative clamp can only come from a clock value.
        if (clamped) {
            std::cout << "info string " << key << " value too "
                      << (value < 0 ? "small" : "large") << ", clamped to "
                      << value << "\n" << std::flush;
        }

        // Store the value. 0 keeps meaning "not given" for the clocks, the
        // increments and movestogo; a movetime or a node count of 0 was
        // refused above. "nodes" was parsed without a sign (allow_negative
        // is only true for the clocks), so its value is >= 0 and the
        // conversion to the unsigned node count is exact.
        if      (key == "wtime")     TM.time_white = value;
        else if (key == "btime")     TM.time_black = value;
        else if (key == "winc")      TM.inc_white  = value;
        else if (key == "binc")      TM.inc_black  = value;
        else if (key == "movetime")  TM.movetime   = value;
        else if (key == "movestogo") TM.movestogo  = value;
        else if (key == "nodes")     TM.node_limit = uint64_t(value);
    }

    // Hand the search to the search's pool (Search, search.h), which
    // returns at once, so the UCI loop can keep reading stdin. Its main
    // thread prints "bestmove" when the search finishes -- under "go
    // infinite", only once "stop" or "quit" has arrived, even when the
    // search ends on its own (depth cap, a mate in 1, a position with no
    // legal moves), as UCI requires. The pool copies board_: the search
    // works on a stable copy, and the UCI loop may change board_ while it
    // runs. GUIs are expected to send "stop" before changing position, but
    // this is convention rather than a strict UCI spec requirement. The
    // number of lines to report is the "MultiPV" option's; whether
    // bestmove names a move to ponder on, the "Ponder" option's. While the
    // search ponders, bestmove waits for "ponderhit" or "stop". The moves
    // of "searchmoves" go with it; when the keyword left none, the search
    // searches every move, as UCI expects of a "go" without it.
    if (searchmoves_given && search_moves.count == 0)
        std::cout << "info string searchmoves no legal move given, "
                     "searching all moves\n" << std::flush;
    Searcher.start(board_, multipv_, ponder_, search_moves);
}

// =============================================================================
// COMMAND: stop
// =============================================================================

void UCI::cmd_stop() {
    // Signal the search to abort and wait for it. The main thread checks
    // TM.should_stop() every 2048 nodes and sets its abort flag, which
    // unwinds the recursion cleanly; it then stops the helpers. The same
    // signal releases a "go infinite" or a pondering search that already
    // finished and is waiting to print bestmove. Returning only once
    // "bestmove" is printed ensures the GUI always gets a response to its
    // "stop".
    Searcher.stop_and_wait();
}

// =============================================================================
// COMMAND: ponderhit
// =============================================================================

void UCI::cmd_ponderhit() {
    // The opponent played the move the search ponders on: from now on it
    // is a normal search, under the limits of its "go ponder", counted from
    // that command (timeman.h) -- it stops at once if the time manager
    // would already have ended it. A search that ended while pondering
    // prints its bestmove now. Without a pondering search, nothing happens.
    Searcher.ponderhit();
}

// =============================================================================
// COMMAND: setoption
// =============================================================================
// Syntax: setoption name <name> value <value>
//
// Nine options. Six are counts: "Hash" (megabytes, HASH_MIN_MB to
// HASH_MAX_MB, tt.h), "Threads" (search threads, 1 to THREADS_MAX,
// search.h), "MultiPV" (lines, 1 to MULTIPV_MAX, search.h),
// "Move Overhead" (milliseconds, 0 to MOVE_OVERHEAD_MAX, timeman.h),
// "SyzygyProbeDepth" and "SyzygyProbeLimit" (syzygy.h, which gives their
// ranges). A value that is not a number is reported and ignored; one
// outside the range the option declares is clamped to it and reported:
//   info string <name> value invalid, ignored
//   info string <name> value too large, clamped to <max>
//   info string <name> value too small, set to <min>
// The seventh, "SyzygyPath", names the tablebases' folders: its value is the
// rest of the line as it came, but for the blanks around it, so that a
// folder's name keeps its spaces, and Syzygy::load() reports what it found
// there. A change of "Hash", "Threads" or "SyzygyPath" stops a running
// search first; "MultiPV", "Move Overhead" and the two Syzygy counts apply
// from the next search.
//
// The last two, "UCI_Chess960" and "Ponder", are checks: "true" or
// "false", in any case; any other value is reported and ignored, as an
// invalid count is. "UCI_Chess960" applies from the next "position"
// command, which reads its position under the rules it says
// (cmd_position()); a running search is not stopped, and its position
// keeps the rules it was read under. "Ponder" applies from the next "go":
// with it on, bestmove names the move to ponder on.
//
// The tune build has an option for each of the search's parameters too
// (tune.h): a count in the range its option declares, reported, clamped
// and ignored as the six above are. A change stops a running search
// first and applies from the next one.
//
// An option's name is matched without regard to case (same_option_name()
// below), as the UCI specification asks: "setoption name hash value 64"
// sets Hash. A name that matches no option is ignored.

// Parses an option's value as a count: decimal digits only -- no sign, no
// spaces inside. Returns false if the value is not such a number. Parsed by
// hand: exceptions are disabled in release builds (-fno-exceptions), so
// std::stoi on a malformed value would call std::terminate() and crash the
// engine. The accumulation saturates: the moment the running value exceeds
// 'max' it sticks just above it, so no input -- however many digits -- can
// overflow the accumulator, and the caller sees a value above 'max' to
// clamp and report. (An earlier "Hash" parser accumulated into a plain int
// with no range check: a large enough value overflowed into undefined
// behavior before resize() ever saw it.)
static bool parse_option_count(const std::string& value, uint64_t max,
                               uint64_t& count) {
    if (value.empty())
        return false;
    count = 0;
    for (char c : value) {
        if (c < '0' || c > '9')
            return false;
        count = count * 10 + uint64_t(c - '0');
        if (count > max)
            count = max + 1;
    }
    return true;
}

// True if 'given', an option name as it came in a "setoption" command, is
// the option the engine declares as 'declared', compared without regard to
// case. The UCI specification says an option's name should not be case
// sensitive; GUIs send the name as the engine declared it, but a person
// typing "setoption name hash value 64" expects it to work too. Only the
// ASCII letters are folded -- the declared names have no other kind -- and
// by hand rather than with std::tolower(), whose answer depends on the C
// locale and which is undefined for a negative char (a byte above 0x7F).
static bool same_option_name(const std::string& given,
                             const std::string& declared) {
    if (given.size() != declared.size())
        return false;
    // An upper-case ASCII letter as its lower-case one ('A'..'Z' and
    // 'a'..'z' are contiguous in ASCII, the same distance apart); any other
    // character as it is.
    auto lower = [](char c) {
        return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    };
    for (size_t i = 0; i < given.size(); i++)
        if (lower(given[i]) != lower(declared[i]))
            return false;
    return true;
}

void UCI::cmd_setoption(std::istringstream& ss) {
    std::string token, name, value;

    ss >> token;
    if (token != "name") return;

    while (ss >> token && token != "value")
        name += (name.empty() ? "" : " ") + token;

    // The rest of the line, as it came (SyzygyPath's value), and its words
    // joined by single spaces (every other option's).
    std::string rest;
    std::getline(ss, rest);
    std::istringstream words(rest);
    while (words >> token)
        value += (value.empty() ? "" : " ") + token;

    if (same_option_name(name, "Hash")) {
        // Defensive against malformed setoption commands (e.g. "setoption
        // name Hash value abc").
        uint64_t mb = 0;
        if (!parse_option_count(value, uint64_t(HASH_MAX_MB), mb)) {
            std::cout << "info string Hash value invalid, ignored\n"
                      << std::flush;
            return;
        }

        // Enforce the range the option declares. It was advertised as
        // "min 1 max N" before but never enforced -- out-of-range values
        // went straight to resize().
        if (mb > uint64_t(HASH_MAX_MB)) {
            mb = uint64_t(HASH_MAX_MB);
            std::cout << "info string Hash value too large, clamped to "
                      << HASH_MAX_MB << " MB\n" << std::flush;
        } else if (mb < uint64_t(HASH_MIN_MB)) {
            mb = uint64_t(HASH_MIN_MB);
            std::cout << "info string Hash value too small, set to "
                      << HASH_MIN_MB << " MB\n" << std::flush;
        }

        // Resizing while a search runs would race with TT.probe() and
        // TT.store(). Bring the search to a clean stop first -- same
        // signal-then-join pattern as cmd_ucinewgame(): the search prints
        // its "bestmove" on the way out, so a GUI that sends setoption
        // mid-search still sees a well-formed protocol exchange. The new
        // table is cleared at "isready" or before the next search, by every
        // search thread (cmd_isready()).
        Searcher.stop_and_wait();

        TT.resize(int(mb));
    }
    else if (same_option_name(name, "Threads")) {
        uint64_t count = 0;
        if (!parse_option_count(value, uint64_t(THREADS_MAX), count)) {
            std::cout << "info string Threads value invalid, ignored\n"
                      << std::flush;
            return;
        }

        if (count > uint64_t(THREADS_MAX)) {
            count = uint64_t(THREADS_MAX);
            std::cout << "info string Threads value too large, clamped to "
                      << THREADS_MAX << "\n" << std::flush;
        } else if (count < 1) {
            count = 1;
            std::cout << "info string Threads value too small, set to 1\n"
                      << std::flush;
        }

        // The pool changes only with every thread idle, as "Hash" changes
        // the table: a running search is stopped first, and prints its
        // bestmove. The report goes to stderr, as the table's does.
        Searcher.stop_and_wait();

        Searcher.set_threads(int(count));
        Searcher.print_info();
    }
    else if (same_option_name(name, "MultiPV")) {
        uint64_t count = 0;
        if (!parse_option_count(value, uint64_t(MULTIPV_MAX), count)) {
            std::cout << "info string MultiPV value invalid, ignored\n"
                      << std::flush;
            return;
        }

        if (count > uint64_t(MULTIPV_MAX)) {
            count = uint64_t(MULTIPV_MAX);
            std::cout << "info string MultiPV value too large, clamped to "
                      << MULTIPV_MAX << "\n" << std::flush;
        } else if (count < 1) {
            count = 1;
            std::cout << "info string MultiPV value too small, set to 1\n"
                      << std::flush;
        }

        // Read by "go" (cmd_go()), on this thread: a running search keeps
        // the number of lines it started with.
        multipv_ = int(count);
    }
    else if (same_option_name(name, "Move Overhead")) {
        // Its range starts at 0, which a count cannot go below: only a
        // value too large is clamped.
        uint64_t ms = 0;
        if (!parse_option_count(value, uint64_t(MOVE_OVERHEAD_MAX), ms)) {
            std::cout << "info string Move Overhead value invalid, ignored\n"
                      << std::flush;
            return;
        }
        if (ms > uint64_t(MOVE_OVERHEAD_MAX)) {
            ms = uint64_t(MOVE_OVERHEAD_MAX);
            std::cout << "info string Move Overhead value too large, clamped"
                         " to " << MOVE_OVERHEAD_MAX << "\n" << std::flush;
        }

        // Read when a search starts (cmd_go() copies it into the time
        // manager), on this thread: a running search keeps the value it
        // started with.
        move_overhead_ = int64_t(ms);
    }
    else if (same_option_name(name, "SyzygyPath")) {
        // Without the blanks around it, a Windows line's "\r" among them.
        const size_t first = rest.find_first_not_of(" \t\r");
        const size_t last  = rest.find_last_not_of(" \t\r");
        const std::string path = (first == std::string::npos)
                               ? std::string()
                               : rest.substr(first, last - first + 1);

        // The search probes the tables without a lock: they change only
        // with every thread idle, as the TT does for "Hash".
        Searcher.stop_and_wait();

        Syzygy::load(path);
    }
    else if (same_option_name(name, "SyzygyProbeDepth")
          || same_option_name(name, "SyzygyProbeLimit")) {
        const bool depth = same_option_name(name, "SyzygyProbeDepth");
        const int  low   = depth ? Syzygy::PROBE_DEPTH_MIN : Syzygy::PROBE_LIMIT_MIN;
        const int  high  = depth ? Syzygy::PROBE_DEPTH_MAX : Syzygy::PROBE_LIMIT_MAX;
        // The name the messages print: the option's as the engine declares
        // it, whatever case the command used.
        const char* option = depth ? "SyzygyProbeDepth" : "SyzygyProbeLimit";

        uint64_t count = 0;
        if (!parse_option_count(value, uint64_t(high), count)) {
            std::cout << "info string " << option << " value invalid, ignored\n"
                      << std::flush;
            return;
        }

        if (count > uint64_t(high)) {
            count = uint64_t(high);
            std::cout << "info string " << option << " value too large, clamped to "
                      << high << "\n" << std::flush;
        } else if (count < uint64_t(low)) {
            count = uint64_t(low);
            std::cout << "info string " << option << " value too small, set to "
                      << low << "\n" << std::flush;
        }

        // Read when a search starts (Search::start()), on this thread: a
        // running search keeps the values it started with.
        (depth ? Syzygy::probe_depth : Syzygy::probe_limit) = int(count);
    }
    else if (same_option_name(name, "UCI_Chess960")) {
        // "true" and "false" are compared without regard to case, as the
        // names are, and by the same function.
        if (same_option_name(value, "true"))
            chess960_ = true;
        else if (same_option_name(value, "false"))
            chess960_ = false;
        else
            std::cout << "info string UCI_Chess960 value invalid, ignored\n"
                      << std::flush;
        // Read by "position" (cmd_position()), on this thread.
    }
    else if (same_option_name(name, "Ponder")) {
        // As "UCI_Chess960" above.
        if (same_option_name(value, "true"))
            ponder_ = true;
        else if (same_option_name(value, "false"))
            ponder_ = false;
        else
            std::cout << "info string Ponder value invalid, ignored\n"
                      << std::flush;
        // Read by "go" (cmd_go()), on this thread: a running search keeps
        // the value it started with.
    }
#ifdef FACON_TUNE
    else {
        // The tune build's parameters (tune.h).
        int count = 0;
        TuneParam* params = SearchWorker::tune_params(count);
        for (int i = 0; i < count; i++) {
            TuneParam& param = params[i];
            if (!same_option_name(name, param.name))
                continue;

            uint64_t number = 0;
            if (!parse_option_count(value, uint64_t(param.max), number)) {
                std::cout << "info string " << param.name
                          << " value invalid, ignored\n" << std::flush;
                return;
            }
            if (number > uint64_t(param.max)) {
                number = uint64_t(param.max);
                std::cout << "info string " << param.name
                          << " value too large, clamped to " << param.max
                          << "\n" << std::flush;
            } else if (number < uint64_t(param.min)) {
                number = uint64_t(param.min);
                std::cout << "info string " << param.name
                          << " value too small, set to " << param.min
                          << "\n" << std::flush;
            }

            // The search threads read the parameters: they change only
            // with every thread idle, as the TT does for "Hash".
            Searcher.stop_and_wait();

            param.value = int(number);
            SearchWorker::tune_apply();
            return;
        }
    }
#endif
}

#ifdef FACON_TUNE
// =============================================================================
// COMMAND: spsa (tune build only, not part of the UCI spec)
// =============================================================================
// Prints the tune build's parameters (tune.h) as the list an SPSA tuner
// starts from, one line each:
//   <name>, int, <value>, <min>, <max>, <step>, <rate>
// value is the option's value now -- the default, unless a "setoption"
// changed it --, min and max its range, step the perturbation of the value
// at the end of a tune, and rate the learning rate at the end, the same
// for all. The format is OpenBench's.

// The learning rate at the end of a tune: 0.002, the value Stockfish's
// tuning method used.
constexpr double SPSA_RATE_END = 0.002;

void UCI::cmd_spsa() {
    int count = 0;
    const TuneParam* params = SearchWorker::tune_params(count);
    // A stream of its own, in the default format: 0.5, 8, 0.002.
    std::ostringstream list;
    for (int i = 0; i < count; i++)
        list << params[i].name << ", int, " << params[i].value
             << ", " << params[i].min << ", " << params[i].max
             << ", " << params[i].step << ", " << SPSA_RATE_END << "\n";
    std::cout << list.str() << std::flush;
}
#endif

// =============================================================================
// COMMAND: d (display -- not part of UCI spec, used for debugging)
// =============================================================================

void UCI::cmd_display() {
    board_.print();
}

// =============================================================================
// COMMAND: eval (not part of UCI spec, used for evaluation debugging)
// =============================================================================
// Prints the static evaluation of the current position, one row per weight
// group of eval_weights[] (the WEIGHT_GROUPS table in eval.h), and how the
// rows become the total. Useful for diagnosing evaluation changes -- run
// "eval" before and after a code change to see exactly which groups moved.
//
// The numbers come from breakdown_evaluate(): the same walk evaluate() runs,
// recorded per group and per side. Columns of a group row:
//   White, Black   each side's own contribution, blended at the position's
//                  phase (positive = good for that side);
//   W-B            White's contribution minus Black's, blended;
//   W-B mg, W-B eg the raw middlegame and endgame poles of that difference.
// The KING_DANGER row, the group of the SAFETY method (eval.h), holds each
// side's penalty, negated: what its king's danger sums came to through the
// transform. The COMPLEXITY row, the group of the COMPLEXITY method, holds
// the complexity's adjustment of the endgame pole, with the side it helps:
// White's column when it is positive, Black's, negated, when it is
// negative. Each blended column rounds on its own, so those columns need
// not add up to the total. The raw poles do, exactly: the footer sums them
// and blends the sums once, as the engine does. Then come material
// (PIECE_VALUE only -- the fitted material deltas live in the PST rows),
// mopup with the reason it did or did not apply, the verdict of the king and
// pawn against king bitbase with its bonus, the endgame scale with the
// signature that set it, and the total from both points of view; then each
// king's danger sums, before the transform, or why the king has none; then
// the complexity: the endgame value its transform read, the sum of its
// terms, and the adjustment.
//
// The last line checks that total against evaluate() on the same position.
// The two are computed independently -- the breakdown adds up its recorded
// rows, counting every piece and pawn from scratch with the weights of
// eval_weights[]; evaluate() runs the walk again, adding the packed copy of
// the weights (eval.cpp), taking the pawn structure and each king's shelter
// and storm from the caches of the UCI thread's own context, and material
// and the piece-square terms from the board's running sums (Board::psq) --
// so a mismatch means a bug in one of the paths.

// Why the mopup term did or did not apply, as printed by "eval".
static std::string mopup_note(MopupStatus status) {
    switch (status) {
        case MopupStatus::APPLIED:
            return "applied: pawnless, decisive, mating material";
        case MopupStatus::PAWNS_ON_BOARD:
            return "not applied: pawns on the board";
        case MopupStatus::BELOW_THRESHOLD:
            return "not applied: |score| below " + std::to_string(MOPUP_THRESHOLD) + " cp";
        case MopupStatus::CANNOT_FORCE_MATE:
            return "not applied: the stronger side cannot force mate";
    }
    return "";
}

// What the king and pawn against king bitbase (kpk.h) made of the
// position, as printed by "eval"; `bonus` is the bonus of a won one, from
// White's view.
static std::string kpk_note(KpkStatus status, Score bonus) {
    switch (status) {
        case KpkStatus::NOT_KPK:
            return "not applied: not king and pawn against king";
        case KpkStatus::WIN:
            return std::string(bonus > 0 ? "White" : "Black")
                 + " wins (KPK bitbase)";
        case KpkStatus::DRAW:
            return "drawn (KPK bitbase): the endgame scale below";
    }
    return "";
}

// The material signature behind an endgame scale factor, as printed by
// "eval". A switch on the factor's value: if two SCALE_* constants were ever
// equal, the duplicate case labels would stop the build, so the mapping
// cannot become ambiguous unnoticed.
static const char* scale_note(int factor) {
    switch (factor) {
        case SCALE_NORMAL:  return "none";
        case SCALE_DRAWN:   return "the stronger side cannot force mate";
        case SCALE_KPK_DRAWN:
            return "king and pawn against king, drawn (KPK bitbase)";
        case SCALE_DRAWISH: return "rook against a single minor, no pawns";
        case SCALE_OCB:     return "opposite-coloured bishops, pawns within one";
        default:            return "";
    }
}

void UCI::cmd_eval() {
    EvalBreakdown b;
    breakdown_evaluate(board_, b);
    const Score engine_score = evaluate(board_, eval_ctx_);
    const Score total_stm    = score_from_breakdown(b, board_.side_to_move);
    const Score total_white  = (board_.side_to_move == WHITE) ? total_stm : -total_stm;
    const int   phase        = b.phase_mg;

    // Raw (MG, EG) poles to centipawns at this position's phase: the
    // engine's blend expression, used for the display columns. The phase is
    // on the engine's 0..256 scale (256 = middlegame pole only), and the
    // integer division truncates toward zero exactly as the engine's does.
    auto blend = [phase](int mg, int eg) {
        return (mg * phase + eg * (256 - phase)) / 256;
    };

    // The report is built in a string stream and written in one piece, as
    // "precision" builds its own. The column manipulators (std::left,
    // std::setw) then act on this stream alone: set on std::cout they would
    // stay there for whatever is printed next, and std::cout is shared with
    // the search threads -- the command may run during a search.
    std::ostringstream out;

    // Layout: a label column, then five number columns. The label column
    // fits the longest label ("total, side to move (Black)", 27 characters)
    // with room to spare; a number column of 9 holds any value the
    // evaluation produces with spaces to spare (the largest, material, stays
    // below 100,000 even with every pawn promoted to a queen).
    constexpr int LABEL_W = 30;
    constexpr int NUM_W   = 9;
    auto label = [&out](const std::string& text) {
        out << std::left << std::setw(LABEL_W) << text << std::right;
    };
    auto skip = [&out](int columns) {
        out << std::string(size_t(columns * NUM_W), ' ');
    };

    out << "Static evaluation (centipawns; White's view unless noted)\n";
    out << "phase " << phase
              << " (0 = bare kings, 256 = full non-pawn material)\n\n";

    label("group");
    out << std::setw(NUM_W) << "White" << std::setw(NUM_W) << "Black"
              << std::setw(NUM_W) << "W-B"   << std::setw(NUM_W) << "W-B mg"
              << std::setw(NUM_W) << "W-B eg" << "\n";

    int mg_sum = 0;
    int eg_sum = 0;
    for (int g = 0; g < NUM_WEIGHT_GROUPS; g++) {
        const int mg = b.mg[g][WHITE] - b.mg[g][BLACK];
        const int eg = b.eg[g][WHITE] - b.eg[g][BLACK];
        mg_sum += mg;
        eg_sum += eg;
        label(WEIGHT_GROUPS[g].name);
        out << std::setw(NUM_W) << blend(b.mg[g][WHITE], b.eg[g][WHITE])
                  << std::setw(NUM_W) << blend(b.mg[g][BLACK], b.eg[g][BLACK])
                  << std::setw(NUM_W) << blend(mg, eg)
                  << std::setw(NUM_W) << mg
                  << std::setw(NUM_W) << eg << "\n";
    }
    out << std::string(size_t(LABEL_W + 5 * NUM_W), '-') << "\n";

    // The exact sums of the poles, then their single blend: the tuned part
    // of the score.
    label("tuned groups, summed poles");
    skip(3);
    out << std::setw(NUM_W) << mg_sum << std::setw(NUM_W) << eg_sum << "\n";
    label("one blend at phase " + std::to_string(phase));
    skip(2);
    out << std::setw(NUM_W) << blend(mg_sum, eg_sum) << "\n";

    label("material");
    out << std::setw(NUM_W) << b.material[WHITE]
              << std::setw(NUM_W) << b.material[BLACK]
              << std::setw(NUM_W) << (b.material[WHITE] - b.material[BLACK]) << "\n";

    label("mopup");
    skip(2);
    out << std::setw(NUM_W) << b.mopup << "  " << mopup_note(b.mopup_status) << "\n";

    label("KPK bitbase");
    skip(2);
    out << std::setw(NUM_W) << b.kpk << "  "
        << kpk_note(b.kpk_status, b.kpk) << "\n";

    label("endgame scale");
    skip(2);
    out << std::setw(NUM_W)
              << (std::to_string(b.endgame_scale) + "/" + std::to_string(SCALE_NORMAL))
              << "  " << scale_note(b.endgame_scale) << "\n";

    label("total, White's view");
    skip(2);
    out << std::setw(NUM_W) << total_white << "\n";
    label(std::string("total, side to move (")
          + (board_.side_to_move == WHITE ? "White" : "Black") + ")");
    skip(2);
    out << std::setw(NUM_W) << total_stm << "\n\n";

    // Each king's danger sums before the transform; the KING_DANGER row
    // above holds the penalties (negated) the transform made of them.
    const int danger_row = weight_group_of(KING_DANGER_START);
    out << "king danger, sums before the transform (the KING_DANGER row holds"
           " the penalties):\n";
    for (Color c : { WHITE, BLACK }) {
        out << "  " << (c == WHITE ? "White" : "Black") << " king: ";
        if (b.danger_gated[c])
            out << "mg " << b.danger_mg[c] << ", eg " << b.danger_eg[c]
                << " -> penalty mg " << -b.mg[danger_row][c]
                << ", eg " << -b.eg[danger_row][c] << "\n";
        else
            out << "none: fewer than two enemy pieces reach its zone,"
                   " an enemy queen counting as one\n";
    }
    out << "\n";

    // The complexity: the endgame value its transform read, the sum of its
    // terms and the adjustment, which the COMPLEXITY row above holds.
    out << "complexity, on the endgame value (the COMPLEXITY row holds the"
           " adjustment):\n";
    out << "  endgame value " << b.complexity_value
        << " (endgame pole + material), sum " << b.complexity_sum
        << " -> adjustment " << b.complexity_adjust << "\n\n";

    out << "check: evaluate() = " << engine_score
              << ", breakdown = " << total_stm;
    if (engine_score == total_stm)
        out << " -- match\n";
    else
        out << " -- *** MISMATCH *** delta = " << (engine_score - total_stm)
                  << " cp\n";
    std::cout << out.str() << std::flush;
}

// =============================================================================
// COMMAND: trace (not part of UCI spec, used for tuning-vector inspection)
// =============================================================================
// Syntax: trace
//
// Dumps the coefficient vector that trace_evaluate() produces for the
// current position, each king's counts of the KING_DANGER pairs, the
// position's counts of the COMPLEXITY pairs, the additional-score scalar and
// the material within it, the phase weight and the endgame scale factor --
// every input score_from_trace() uses.
//
// Before the dump, a fidelity check compares the engine's evaluate() value
// with the score reconstructed from the trace under the live eval_weights[].
// The trace comes from the same walk as evaluate(), so the check exercises
// what still differs between the two: evaluate() reads the caches of the
// pawn structures and of the kings' pawn terms (here the UCI thread's own
// context) and the board's material and piece-square sums (Board::psq), the
// trace computes every term from scratch, and the reconstruction is
// score_from_trace()'s own formula, over eval_weights[] where evaluate()
// adds the weights' packed copy (eval.cpp). Any divergence is flagged at the
// top of the output and must be fixed before the trace can be trusted by
// external tooling.
//
// The dump lists the non-zero coefficients, one line per (MG, EG) pair: the
// index of the MG slot, the group it belongs to (WEIGHT_GROUPS in eval.h), and
// where in the group -- the table square for a piece-square group, the
// offset within the group otherwise (in a mobility table, twice the number
// of squares reached) -- followed by the count. Every term counts the same
// on its MG and its EG slot, so one count is printed; should the two ever
// differ, both are shown. Counts are White minus Black, and a Black piece
// counts on the square of the table it reads, i.e. mirrored (a black knight
// on c6 counts on c3).
//
// The KING_DANGER group, the SAFETY method (eval.h), comes next: its slots
// are always 0 among the coefficients, and each king's counts are listed
// instead, one line per pair that either king counts, with the offset in
// the group -- the counts of a king that the gate kept out are all 0. The
// COMPLEXITY group, the COMPLEXITY method, comes last: its slots are always
// 0 among the coefficients too, and the position's counts are listed, one
// line per pair it counts (its constant always), with the offset in the
// group.

void UCI::cmd_trace() {
    EvalTrace trace;
    trace_evaluate(board_, trace);

    Score engine_score = evaluate(board_, eval_ctx_);
    Score trace_score  = score_from_trace(trace, eval_weights, board_.side_to_move);

    // Built in a string stream and written in one piece, as "eval" is: the
    // column manipulators stay off std::cout, which the search threads share.
    std::ostringstream out;

    out << "=== trace ===\n";
    out << "phase_mg         : " << trace.phase_mg << " /256\n";
    out << "additional_score : " << trace.additional_score
              << " cp  (material + mopup + KPK bonus, from White's POV)\n";
    out << "material         : " << trace.material
        << " cp  (within additional_score, from White's POV)\n";
    out << "endgame_scale    : " << trace.endgame_scale
              << " /" << SCALE_NORMAL << "\n";
    out << "engine evaluate(): " << engine_score
              << " cp  (from side-to-move's POV)\n";
    out << "trace recons.    : " << trace_score
              << " cp  (from side-to-move's POV)\n";
    if (engine_score == trace_score) {
        out << "fidelity         : OK (engine == trace)\n";
    } else {
        out << "fidelity         : *** MISMATCH ***  delta = "
                  << (engine_score - trace_score)
                  << " cp -- the trace or the pawn cache has a bug\n";
    }
    out << "\n";

    out << "non-zero coefficients, one line per (MG, EG) pair:\n"
              << "[MG slot] group, table square or offset in the group: count\n";

    // Column widths of the dump: 4 digits hold every slot index (NUM_WEIGHTS
    // is below 10000); 16 characters the longest group name
    // ("MOBILITY_KNIGHT" and "MOBILITY_BISHOP" have 15) plus a space; 4 a
    // square name ("e4") or the widest offset outside the piece-square
    // tables ("+54", in the queen's mobility table).
    constexpr int INDEX_W = 4;
    constexpr int GROUP_W = 16;
    constexpr int WHERE_W = 4;
    static_assert(NUM_WEIGHTS <= 10000, "slot indices must fit INDEX_W digits");

    int nonzero_pairs = 0;
    for (int i = 0; i < NUM_WEIGHTS; i += 2) {
        const int mg = trace.coefficients[i];
        const int eg = trace.coefficients[i + 1];
        if (mg == 0 && eg == 0) continue;

        const WeightGroup& group  = WEIGHT_GROUPS[weight_group_of(i)];
        const int          offset = i - group.start;
        out << "  [" << std::setw(INDEX_W) << i << "] "
                  << std::left << std::setw(GROUP_W) << group.name << std::right << " ";
        // A piece-square group holds two slots per square, so the square of
        // an MG slot is its offset / 2.
        if (group.pst_piece != NO_PIECE_TYPE)
            out << std::left << std::setw(WHERE_W) << square_to_string(Square(offset / 2));
        else
            out << std::left << std::setw(WHERE_W) << ("+" + std::to_string(offset));
        out << std::right << ": ";
        if (mg == eg)
            out << mg << "\n";
        else
            out << "mg " << mg << ", eg " << eg << "\n";
        nonzero_pairs++;
    }
    out << "(" << nonzero_pairs << " non-zero pairs out of "
              << NUM_WEIGHTS / 2 << ")\n";

    // Each king's counts of the KING_DANGER pairs, White's and Black's on
    // one line: they enter the score through the transform, king by king.
    out << "\nking danger counts, per king (KING_DANGER, through the transform):\n";
    int danger_pairs = 0;
    for (int p = 0; p < KING_DANGER_SLOTS / 2; p++) {
        const int white = trace.king_danger[WHITE][p];
        const int black = trace.king_danger[BLACK][p];
        if (white == 0 && black == 0) continue;
        const int slot = KING_DANGER_START + 2 * p;
        out << "  [" << std::setw(INDEX_W) << slot << "] "
                  << std::left << std::setw(GROUP_W) << "KING_DANGER" << std::right << " "
                  << std::left << std::setw(WHERE_W) << ("+" + std::to_string(2 * p))
                  << std::right << ": White " << white << ", Black " << black << "\n";
        danger_pairs++;
    }
    if (danger_pairs == 0)
        out << "  (neither king: fewer than two enemy pieces reach either zone,"
               " an enemy queen counting as one)\n";

    // The position's counts of the COMPLEXITY pairs: they enter the score
    // through the transform, on the endgame pole. Its constant counts 1 in
    // every position, so the list is never empty.
    out << "\ncomplexity counts, for the position (COMPLEXITY, through the"
           " transform):\n";
    for (int p = 0; p < COMPLEXITY_SLOTS / 2; p++) {
        const int count = trace.complexity[p];
        if (count == 0) continue;
        const int slot = COMPLEXITY_START + 2 * p;
        out << "  [" << std::setw(INDEX_W) << slot << "] "
            << std::left << std::setw(GROUP_W) << "COMPLEXITY" << std::right
            << " " << std::left << std::setw(WHERE_W)
            << ("+" + std::to_string(2 * p)) << std::right << ": " << count
            << "\n";
    }
    std::cout << out.str() << std::flush;
}

// =============================================================================
// COMMAND: perft (not part of UCI spec, used for movegen validation)
// =============================================================================
// Syntax: perft <depth>
//         perft divide <depth>
//
// Recursively counts leaf nodes to exactly the given depth without evaluating.
// A single wrong node count at any depth indicates a movegen or make/unmake bug.
//
// Legality is tested the way the search tests it (movegen.h): the move is
// made, the mover's king must not be attacked, and the move is unmade.
// Board::is_legal() gives the same answer on a copy of the whole board --
// 33 KB for every move tested --, which made the count many times slower.
// At depth 1 every legal move is a leaf: it is counted as soon as it is
// known to be legal, with no further call.
//
// Known correct values from the starting position:
//   depth 1:         20       depth 4:    197,281
//   depth 2:        400       depth 5:  4,865,609
//   depth 3:      8,902       depth 6: 119,060,324

// The deepest perft the command accepts: MAX_PLY - 1, the bound of
// "go depth" and of the bench's depth. perft() recurses once per ply with a
// move list of about 1 KB in each frame, and unmakes its moves through the
// board's history window, which keeps a line of that length whole (board.h).
// No perft that deep can finish; the bound is what lets the depth be read
// as a count.
static constexpr int PERFT_MAX_DEPTH = MAX_PLY - 1;

// True if the move just made on 'board' was legal: the side that made it
// did not leave its own king attacked. make_move() has already flipped the
// side to move, so the mover's king is the king of ~side_to_move, and the
// side to move is the one that would capture it.
static bool mover_king_safe(const Board& board) {
    return !board.is_attacked(board.king_square(~board.side_to_move),
                              board.side_to_move);
}

static uint64_t perft(Board& board, int depth) {
    // Pseudo-legal moves: some may leave the mover's king in check.
    MoveList moves;
    generate_all_moves(board, moves);

    uint64_t nodes = 0;
    for (int i = 0; i < moves.count; i++) {
        const Move m = moves.moves[i];
        board.make_move(m);
        // A legal move is one leaf at depth 1, and the root of a subtree of
        // depth - 1 otherwise; an illegal one counts nothing.
        if (mover_king_safe(board))
            nodes += (depth == 1) ? 1 : perft(board, depth - 1);
        board.unmake_move(m);
    }
    return nodes;
}

void UCI::cmd_perft(std::istringstream& ss) {
    std::string token;
    ss >> token;

    // "divide" and then the depth, or the depth alone.
    const bool divide = (token == "divide");
    if (divide) {
        // Cleared first: operator>> leaves its target untouched when the
        // line has no more words, and "divide" must not be read as a depth.
        token.clear();
        ss >> token;
    }

    // The depth is read as the options' counts are (parse_option_count()):
    // digits only, and saturating, so no number of digits overflows. Every
    // text that is not a depth from 1 to PERFT_MAX_DEPTH -- none at all, a
    // word, a sign, 0, a number too large -- gets the same message.
    uint64_t count = 0;
    if (!parse_option_count(token, uint64_t(PERFT_MAX_DEPTH), count)
        || count < 1 || count > uint64_t(PERFT_MAX_DEPTH)) {
        std::cout << "perft: invalid depth (1 to " << PERFT_MAX_DEPTH << ")\n"
                  << std::flush;
        return;
    }
    const int depth = int(count);

    // Operate on a copy -- the current position is not affected
    Board board = board_;

    auto t0 = std::chrono::steady_clock::now();
    uint64_t total = 0;

    if (divide) {
        // One line per legal move of the position, in the order the
        // generator produces them: the move and the leaves below it.
        MoveList moves;
        generate_all_moves(board, moves);
        for (int i = 0; i < moves.count; i++) {
            const Move m = moves.moves[i];
            board.make_move(m);
            const bool legal = mover_king_safe(board);
            // As in perft(): one leaf at depth 1, the subtree's otherwise.
            const uint64_t below = !legal     ? 0
                                 : depth == 1 ? 1
                                 :              perft(board, depth - 1);
            board.unmake_move(m);
            if (!legal) continue;
            total += below;

            std::cout << board.move_to_uci(m) << ": " << below << "\n";
        }
    } else {
        total = perft(board, depth);
    }

    auto t1 = std::chrono::steady_clock::now();
    int  ms  = int(std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());

    std::cout << "\nNodes: " << total << "\n";
    std::cout << "Time:  " << ms << " ms";
    if (ms > 0) std::cout << " (" << (total / ms) << "K nps)";
    std::cout << "\n" << std::flush;
}

// =============================================================================
// COMMAND: bench (not part of UCI spec, used for performance measurement)
// =============================================================================
// Syntax: bench
//         bench depth <N>
//         bench <N>
//         bench verbose
//         bench threads <N>
//
// Searches a fixed set of 10 positions at the given depth (default 25) and
// reports per-position node counts and a total NPS figure. Each position is
// chosen to stress one specific engine feature (see labels below).
//
// Deterministic: same depth always produces the same total node count,
// regardless of the machine. Only the elapsed time (and thus NPS) varies.
// Run 3-5 times and average the NPS to account for OS scheduling jitter.
//
// The TT is cleared before each position so results are independent of
// search order. board_ is not modified (operates on a local copy). The
// per-game search tables are reset once, before the first position, as for
// a new game: the node count does not depend on earlier searches in the
// session. The TT always has BENCH_HASH_MB during the bench, whatever Hash
// the session has; the session's size is given back at the end, the table
// to be cleared -- the bench never left anything in it worth keeping.
//
// One search thread, whatever "Threads" says: the node count is the
// engine's signature, and with more threads it depends on their timing and
// on what each finds in the shared table, so it changes from run to run.
// "threads N" (1 to THREADS_MAX) searches with N threads instead, to
// measure how the search scales -- total NPS, and the time each position
// takes to its depth -- and then the output says that its node count is
// not a signature. The pool grows to N threads for the bench if it has
// fewer, and gives the extra ones back at the end; with N = 1 the output is
// the one-thread bench's, line for line.
//
// In a FACON_DEBUG build the bench also prints the search profile of the
// run (SearchProfile in search.h) after the results, and starts a new
// pruning log (PruneLog), which "precision" then verifies.

struct BenchPosition {
    const char* label;
    const char* fen;
};

// Bench positions: 10 hand-crafted positions covering all game phases and
// engine features. Each label describes the phase and the primary feature
// being exercised. 100% original -- not copied from any other engine.
static const BenchPosition BENCH_POSITIONS[] = {
    { "Opening, Italian Game with c3 -- baseline NPS, TT cold-cache",
      "r1bqkb1r/pppp1ppp/2n2n2/4p3/2B1P3/2P2N2/PP1P1PPP/RNBQK2R b KQkq - 0 4" },

    { "Middlegame, ~35 legal moves -- move ordering, LMR, history heuristic",
      "r2q1rk1/1bp1bppp/p1np1n2/1p2p3/4P3/1BP2N1P/PP1P1PP1/RNBQR1K1 w - - 0 12" },

    { "Middlegame with hanging exchanges -- quiescence search, SEE x-ray detection",
      "r2qr1k1/pp1n1ppp/2pb1n2/3p4/3P4/1QPB1N2/PP3PPP/R1B1R1K1 w - - 0 13" },

    { "Middlegame with material advantage -- null-move pruning effectiveness",
      "r1b2rk1/pp2qppp/2n5/3p4/3Pn3/2PB1N2/PP1Q1PPP/R1B1R1K1 w - - 0 15" },

    { "Middlegame closed structure -- NMP zugzwang guards, futility margins",
      "r1b2rk1/pp1nqppp/2n1p3/2ppP3/3P4/2PB1N2/PP1NQPPP/R1B2RK1 w - - 0 12" },

    { "Middlegame king attack -- king safety zone evaluation",
      "r1bq1r2/ppp2kpp/2n1pn2/2b1p1B1/2B1P3/3P1N2/PPP2PPP/RN1Q1RK1 w - - 0 8" },

    { "Middlegame with pawn structure tension -- isolated/doubled/connected eval",
      "r2q1rk1/pp1bbppp/2n1pn2/3p4/3P4/2NBPN2/PP3PPP/R1BQ1RK1 w - - 0 10" },

    { "Middlegame with checking sequences -- check extensions, deep tactics",
      "r3r1k1/pp1q1ppp/2n2n2/2bp4/3P1B2/2N2N2/PPQ1RPPP/3R2K1 w - - 0 14" },

    { "Endgame R+2P vs R -- deep search, passed pawn dynamics",
      "5k2/8/8/4PP2/8/8/r7/4K2R w K - 0 1" },

    { "Endgame KBN vs K -- mopup corner-distance evaluation",
      "8/8/8/4k3/8/3K4/8/4BN2 w - - 0 1" },
};
static constexpr int BENCH_POSITION_COUNT = 10;

// The default depth, 25: deep enough that every position searches for
// seconds -- the node rate is measured over the whole search, not its first
// iterations -- and that the signature covers the depths games reach.
// About four minutes on the developer's machine.
static constexpr int BENCH_DEFAULT_DEPTH  = 25;

// The table size of every bench: 16 MB, the size the bench signature is
// measured with. The node count depends on the table's size, so the bench
// sets its own instead of using the session's, which is the default Hash
// (HASH_DEFAULT_MB, tt.h, also 16 MB) unless something set another.
static constexpr int BENCH_HASH_MB = 16;

// Null stream buffer: discards all output. Used by bench in quiet mode to
// suppress UCI info lines from Searcher.search() without modifying search
// code.
class NullBuffer : public std::streambuf {
protected:
    int overflow(int c) override { return c; }
};

bool UCI::cmd_bench(std::istringstream& ss) {
    // Options in any order: "verbose", the depth and the threads. The depth
    // and the threads go by keyword ("depth N", "threads N") or as plain
    // numbers: a plain number is the depth if no depth was given yet, else
    // the threads if they were not given yet.
    // Examples: bench, bench 20, bench 25 4, bench verbose 20,
    //           bench depth 20, bench threads 4, bench depth 20 threads 8
    //
    // Returns whether the bench ran: an option that is refused is reported,
    // nothing is searched, and the answer is false -- which the command-line
    // bench turns into its exit code (main.cpp).
    int  depth         = BENCH_DEFAULT_DEPTH;
    int  threads       = 1;
    bool depth_given   = false;
    bool threads_given = false;
    bool verbose       = false;

    // A count from 1 to 'max', read as the options' values are; false if
    // the text is not one.
    auto read_count = [](const std::string& text, int max, int& value) {
        uint64_t count = 0;
        if (!parse_option_count(text, uint64_t(max), count)
            || count < 1 || count > uint64_t(max))
            return false;
        value = int(count);
        return true;
    };

    std::string token;
    while (ss >> token) {
        if (token == "verbose") {
            verbose = true;
            continue;
        }

        // What the token gives -- the depth or the threads -- and the text
        // of the count: a keyword's value, or the plain number itself.
        bool        is_depth = false;
        std::string value;
        if (token == "depth" || token == "threads") {
            is_depth = (token == "depth");
            ss >> value;  // empty at the end of the line: refused below
        } else {
            bool number = true;
            for (char c : token)
                if (c < '0' || c > '9')
                    number = false;
            if (!number) {
                std::cout << "bench: unknown option '" << token << "'\n" << std::flush;
                return false;
            }
            if (depth_given && threads_given) {
                std::cout << "bench: too many numbers (the depth, then the threads)\n"
                          << std::flush;
                return false;
            }
            is_depth = !depth_given;
            value    = token;
        }

        if (is_depth) {
            if (!read_count(value, MAX_PLY - 1, depth)) {
                std::cout << "bench: invalid depth (1 to " << MAX_PLY - 1 << ")\n"
                          << std::flush;
                return false;
            }
            depth_given = true;
        } else {
            if (!read_count(value, THREADS_MAX, threads)) {
                std::cout << "bench: invalid threads (1 to " << THREADS_MAX
                          << ")\n" << std::flush;
                return false;
            }
            threads_given = true;
        }
    }

    // Stop any running search before we touch TM and Searcher
    Searcher.stop_and_wait();

    // The bench's own table size (BENCH_HASH_MB); the session's is saved,
    // to be given back at the end. Silent: neither change is one the user
    // asked for, so print_info() stays quiet.
    const int session_hash_mb = TT.size_mb();
    TT.resize(BENCH_HASH_MB, /*silent=*/true);

    // The threads the bench searches with: the pool grows to them if it has
    // fewer, and gives the extra ones back at the end (silently too). With
    // fewer than the pool has, the others stay idle: a search uses the
    // pool's first threads, the main thread first (Searcher.search()).
    const int session_threads = Searcher.threads();
    if (threads > session_threads)
        Searcher.set_threads(threads);

    // The per-game tables (the butterfly, continuation and correction
    // histories) start empty, as in a fresh process: without this, a bench
    // run after other searches in the same session inherits what they
    // learned and reports different node counts. Only here, not between
    // positions -- the fingerprint carries the tables from one position to
    // the next, as it always carried the continuation history; the
    // butterfly goes on halved, as each search halves it.
    Searcher.new_game();

#ifdef FACON_DEBUG
    // The profile printed at the end covers exactly this run, and so does
    // the pruning log that "precision" verifies after it.
    Searcher.reset_profile();
    Searcher.reset_prune_log();
#endif

    std::cout << "\nBenchmarking: " << BENCH_POSITION_COUNT
              << " positions, depth " << depth
              << ", Hash " << BENCH_HASH_MB << " MB";
    if (threads > 1)
        std::cout << ", " << threads << " threads";
    std::cout << (verbose ? ", verbose" : "") << "\n\n" << std::flush;

    // In quiet mode, redirect cout to a null buffer during the search so
    // UCI info lines, currmove, new-best and heartbeat lines are all
    // suppressed. Only our position summaries and final result are printed
    // (we restore cout before each print).
    NullBuffer         null_buf;
    std::streambuf*    orig_buf = std::cout.rdbuf();

    uint64_t total_nodes = 0;
    auto bench_start = std::chrono::steady_clock::now();

    for (int i = 0; i < BENCH_POSITION_COUNT; i++) {
        // Clear TT between positions so results are independent of order
        TT.clear();

        // The bench FENs are constants and valid: set_fen() cannot reject
        // them. The assert documents that (and catches a broken edit of
        // the table in Debug builds).
        Board bench_board;
        bool fen_ok = bench_board.set_fen(BENCH_POSITIONS[i].fen);
        assert(fen_ok);
        (void)fen_ok;

        // Configure TM for a depth-limited search (no clock, no TM interference).
        // infinite=true makes soft_stop() and should_stop() always return false,
        // suppresses all TM extension/reduction messages, and prevents start()
        // from computing time limits. The depth_limit controls when to stop.
        TM.reset();
        TM.depth_limit = depth;
        TM.infinite    = true;

        // Suppress search output in quiet mode
        if (!verbose) std::cout.rdbuf(&null_buf);

        auto pos_start = std::chrono::steady_clock::now();
        Searcher.search(bench_board, threads);
        auto pos_end = std::chrono::steady_clock::now();

        // Restore output for position summary
        if (!verbose) std::cout.rdbuf(orig_buf);

        uint64_t nodes = Searcher.total_nodes();
        total_nodes += nodes;

        int pos_ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(
            pos_end - pos_start).count());

        // Verbose-style summary: label, FEN, then nodes/ms.
        // Two-digit position number (" 1/10" .. "10/10") for vertical alignment.
        std::cout << "Position " << (i + 1 < 10 ? " " : "")
                  << (i + 1) << "/" << BENCH_POSITION_COUNT
                  << " -- " << BENCH_POSITIONS[i].label << "\n"
                  << "  fen: " << BENCH_POSITIONS[i].fen << "\n"
                  << "  " << nodes << " nodes, " << pos_ms << " ms\n\n"
                  << std::flush;
    }

    auto bench_end = std::chrono::steady_clock::now();
    int total_ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(
        bench_end - bench_start).count());
    // 64 bits: with hundreds of threads the total can pass 2^31 nodes per
    // second, beyond an int.
    uint64_t nps = (total_ms > 0) ? total_nodes * 1000 / uint64_t(total_ms) : 0;

    std::cout << "\nBench results: " << total_nodes << " nodes, "
              << total_ms << " ms, " << nps << " nps\n" << std::flush;
    if (threads > 1)
        std::cout << "(" << threads << " threads: the node count changes from"
                     " run to run; it is not a signature)\n" << std::flush;

#ifdef FACON_DEBUG
    // The search profile of the run: reset above, so its node total is the
    // one just printed.
    std::cout << "\n";
    Searcher.profile().print(std::cout);
    std::cout << std::flush;
#endif

    // The session's thread count and table size back, after everything is
    // printed. The table is to be cleared, as resize() leaves it: at the
    // next "isready" or search, by every thread.
    if (threads > session_threads)
        Searcher.set_threads(session_threads);
    TT.resize(session_hash_mb, /*silent=*/true);
    return true;
}

#ifdef FACON_DEBUG
// =============================================================================
// COMMAND: profile (FACON_DEBUG builds only; not part of UCI spec)
// =============================================================================
// Syntax: profile
//
// Prints the search profile (SearchProfile in search.h) accumulated since
// the last reset -- by every search since then, "go" and "bench" alike --
// and resets it, so the next "profile" covers only what comes after. Used
// to profile a batch of positions: search each one, then ask once.
//
// A search still running is stopped and waited for first, as "bench" does
// (signal-then-join; it prints its bestmove): the search threads write the
// profile, and reading it while they run would be a data race.

void UCI::cmd_profile() {
    Searcher.stop_and_wait();
    Searcher.profile().print(std::cout);
    std::cout << std::flush;
    Searcher.reset_profile();
}

// =============================================================================
// COMMAND: precision (FACON_DEBUG builds only; not part of UCI spec)
// =============================================================================
// Syntax: precision
//
// Measures how often the node prunings, the move prunings and the late move
// reductions are wrong. The pruning log (PruneLog in search.h) holds a
// sample of the nodes that reverse futility, razoring, the null move and
// ProbCut ended, of the moves that late move pruning and futility pruning
// skipped, and of the reduced moves whose reduced search failed low, since
// its last reset -- in every search since then, "go" and "bench" alike.
// Each recorded position is searched again, normally, to its recorded depth
// (the depth the node had left, or the full depth of the move), the way
// "bench" searches: silently, limited by depth only, in a cleared table of
// BENCH_HASH_MB, with a new game's search tables. A move skipped at depth
// 1 has a full depth of 0: it gets the quiescence search the search would
// have given it (Searcher.quiescence_value()), since go() reads a depth
// limit of 0 as no limit. A decision is wrong when that search contradicts
// it: a score below beta for a node ended as failing high (reverse
// futility, the null move, ProbCut), above alpha for one ended as failing
// low (razoring), and, for a skipped or reduced move, a score of the
// position after it that is better than alpha from the node's side (the
// negated score above alpha). The new search counts a mate from the
// position, the window from the root of the search the record came from,
// ply plies up; the score is moved to the window's count before the
// comparison.
//
// One line per kind: the decisions verified, out of all those it took;
// how many were wrong; and the mean depth of the verified ones. A record
// whose position has a single legal move is skipped and counted apart: the
// search plays such a move after an iteration at depth 1, for its score,
// not at the record's depth (search.cpp go()), and a single move the
// tablebases keep without any search. The record keeps no game history, so
// the new search cannot see a repetition the original one saw.
//
// The log is reset afterwards: the new searches have filled it with
// decisions of their own. They also count in the search profile, like any
// other search, so a profile of the same run is printed ("profile") before.
// Every search is a one-thread search, whatever "Threads" says, as the
// bench's: a decision is judged by the search it would have had. A search
// still running is stopped and waited for first, as "bench" does; the
// session's table size is given back at the end, the table to be cleared.

void UCI::cmd_precision() {
    Searcher.stop_and_wait();

    // The sample to verify, copied: the searches below add to the log.
    const PruneLog log = Searcher.prune_log();

    const int session_hash_mb = TT.size_mb();
    TT.resize(BENCH_HASH_MB, /*silent=*/true);

    NullBuffer      null_buf;
    std::streambuf* orig_buf = std::cout.rdbuf();

    // Built in a string stream and written in one piece, as the profile
    // report is (SearchProfile::print(), search.cpp), with the same label
    // column, and with two decimals: the rates sit near or below 1%.
    constexpr int LABEL_W  = 26;
    constexpr int DECIMALS = 2;
    std::ostringstream report;
    report << "Pruning and reduction precision (the logged decisions,"
              " searched again at their depth)\n";
    for (int kind = 0; kind < PruneLog::KINDS; kind++) {
        uint64_t verified  = 0;
        uint64_t wrong     = 0;
        uint64_t skipped   = 0;
        uint64_t depth_sum = 0;
        for (const PruneLog::Record& record : log.records[kind]) {
            // The FEN comes from get_fen(), so set_fen() accepts it; a
            // record it rejected would be skipped like the others. It is
            // read under the rules of Chess960, which take the castling of
            // any game's position: a standard game's comes out the same.
            Board board;
            if (!board.set_fen(record.fen, nullptr, true)) {
                skipped++;
                continue;
            }
            TT.clear();
            Searcher.new_game();
            TM.reset();
            TM.depth_limit = record.depth;
            TM.infinite    = true;

            Score score;
            if (record.depth > 0) {
                // A single legal move: searched to depth 1 only (the comment
                // above), so skipped. The moves are counted with the board's
                // own legality test, Board::is_legal(), which copies the
                // board: a cold path, once per record.
                MoveList moves;
                generate_all_moves(board, moves);
                int legal = 0;
                for (int i = 0; i < moves.count; i++)
                    if (board.is_legal(moves.moves[i])) legal++;
                if (legal == 1) {
                    skipped++;
                    continue;
                }

                std::cout.rdbuf(&null_buf);
                const SearchResult result = Searcher.search(board, 1);
                std::cout.rdbuf(orig_buf);

                // Depth 0: a single move the tablebases keep, played without
                // a search.
                if (result.depth == 0) {
                    skipped++;
                    continue;
                }
                score = result.score;
            } else {
                // A move skipped at depth 1: a quiescence search, which
                // prints nothing.
                score = Searcher.quiescence_value(board);
            }
            // A mate in the window's count: ply plies further from the root.
            if (score >= SCORE_MATE_MIN)
                score -= record.ply;
            else if (score <= -SCORE_MATE_MIN)
                score += record.ply;

            // A move record holds the position after the move: its score,
            // negated, is the move's from the node's side.
            const bool is_wrong = (kind >= PruneLog::FIRST_MOVE_KIND)
                                ? -score > record.alpha
                                : (kind == PruneLog::RAZORING)
                                ? score > record.alpha
                                : score < record.beta;
            verified++;
            wrong     += is_wrong ? 1 : 0;
            depth_sum += uint64_t(record.depth);
        }

        report << "  " << std::left << std::setw(LABEL_W)
               << PruneLog::name(kind) << std::right
               << verified << " of " << log.seen[kind]
               << " verified";
        if (skipped > 0)
            report << " (" << skipped << " skipped)";
        report << std::fixed << std::setprecision(DECIMALS)
               << ": " << wrong << " wrong ("
               << (verified ? 100.0 * double(wrong) / double(verified) : 0.0)
               << "%), mean depth "
               << (verified ? double(depth_sum) / double(verified) : 0.0)
               << "\n";
    }
    std::cout << report.str() << std::flush;

    Searcher.reset_prune_log();
    TT.resize(session_hash_mb, /*silent=*/true);
}
#endif

// =============================================================================
// run_bench -- public entry point for CLI bench invocation
// =============================================================================
// Wraps cmd_bench() so that main.cpp can dispatch "bench" from the command
// line without having to construct an istringstream itself or expose the
// private command handler. The args string is parsed the same way as the
// argument to a UCI "bench" command (e.g. "verbose depth 22"). Returns what
// cmd_bench() returns: whether the bench ran, false when it refused an
// option.

bool UCI::run_bench(const std::string& args) {
    std::istringstream ss(args);
    return cmd_bench(ss);
}


// =============================================================================
// MAIN UCI LOOP
// =============================================================================
// Reads one command per line from stdin and dispatches to the appropriate
// handler. Unknown commands are silently ignored as required by the UCI spec.

void UCI::loop() {
    board_.set_startpos();

    if (IS_INTERACTIVE()) std::cerr << "> " << std::flush;

    std::string line;

    while (std::getline(std::cin, line)) {
        // A fresh token for every line, and lines without one are skipped.
        // operator>> leaves its target untouched when it extracts nothing,
        // so a token reused across lines made a line of only whitespace --
        // a blank line ending in a Windows "\r" -- repeat the previous
        // command, including a second bestmove for a single "go".
        std::istringstream ss(line);
        std::string token;
        if (!(ss >> token)) {
            if (IS_INTERACTIVE()) std::cerr << "> " << std::flush;
            continue;
        }

        if      (token == "uci")        cmd_uci();
        else if (token == "isready")    cmd_isready();
        else if (token == "ucinewgame") cmd_ucinewgame();
        else if (token == "position")   cmd_position(ss);
        else if (token == "go")         cmd_go(ss);
        else if (token == "stop")       cmd_stop();
        else if (token == "ponderhit")  cmd_ponderhit();
        else if (token == "setoption")  cmd_setoption(ss);
        else if (token == "d")          cmd_display();
        else if (token == "eval")       cmd_eval();
        else if (token == "trace")      cmd_trace();
        else if (token == "perft")      cmd_perft(ss);
        else if (token == "bench")      cmd_bench(ss);
#ifdef FACON_DEBUG
        else if (token == "profile")    cmd_profile();
        else if (token == "precision")  cmd_precision();
#endif
#ifdef FACON_TUNE
        else if (token == "spsa")       cmd_spsa();
#endif
        else if (token == "quit")       break;  // search stopped and waited for below

        if (IS_INTERACTIVE()) std::cerr << "> " << std::flush;
    }

    // "quit" or end of input: stop a running search and wait for it before
    // returning, so that it prints its bestmove and the threads are idle
    // when main() ends them (Searcher.shutdown()). Leaving the loop with a
    // search running used to end in std::terminate() (destroying a joinable
    // std::thread) when the input closed mid-search -- a GUI or match
    // runner that crashed or closed the pipe while the engine was thinking
    // got an aborted process.
    Searcher.stop_and_wait();
}
