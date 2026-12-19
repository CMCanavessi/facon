// =============================================================================
// Last modified: 2026-12-08 12:36
// search.h -- Search engine declarations
//
// Implements iterative deepening with negamax alpha-beta search and
// quiescence search. Uses the transposition table and time manager.
//
// Facon 1.0 -- Oxido
//   - Initial implementation: SearchResult, SearchStats (nodes, TT hits and
//     quiescence nodes) and the Search class -- go(), the iterative
//     deepening; negamax(); quiescence(); and the move-ordering helpers
//     move_score() and sort_moves() --, with its global instance, Searcher.
//
// Facon 1.1 -- Herrumbre
//   - Killer move heuristic, seldepth tracking, abort flag, root_best_move_,
//     dynamic time management (soft_stop + extend_time).
//
// Facon 1.2 -- Rojo Vivo
//   - Null Move Pruning (NMP): NMP_MIN_DEPTH, NMP_REDUCTION.
//   - Triangular PV array: pv_table_, pv_length_.
//   - Verbosity: currmove, new-best SAN, heartbeat (last_heartbeat_ms_).
//
// Facon 1.3 -- Yunque
//   - depth == 0: quiescence entry condition changed from <= to == as LMR
//     prerequisite. All reduction call sites use std::max(0, reduced_depth).
//   - EXTENSION_FULL_DEPTH: depth at which TM extensions apply their full
//     factor. Below this, the quadratic scaling in go() makes them near-zero.
//     Calibrated from 1.2 VVLTC showcase data (avg depth 17.0).
//   - stable_iters_: counts consecutive iterations where PV move and score
//     are both stable. Drives the easy move reduction in go().
//   - LMR (Late Move Reductions): moves searched after the first LMR_MIN_MOVES
//     legal moves at depth >= LMR_MIN_DEPTH are searched at reduced depth if
//     they are quiet and not in check. Re-searched at full depth if they raise
//     alpha. Constants: LMR_MIN_DEPTH=3, LMR_MIN_MOVES=3, LMR_DIVISOR=2.25.
//   - History heuristic (two-sided, gravity): a quiet that causes a beta
//     cutoff gets a depth^2 bonus; every quiet searched before it at the
//     same node gets the symmetric malus. Entries live in
//     [-HISTORY_MAX, HISTORY_MAX] and move_score() maps them back into the
//     classic [0, HISTORY_MAX] ordering band. Reset each search.
//   - Aspiration windows: the ID loop searches with a narrow window around
//     the previous iteration's score instead of (-INFINITE, +INFINITE). On
//     fail-low or fail-high, the window widens on the failing side and the
//     search repeats. Applied from depth >= 4. ASP_WINDOW=50cp initial width.
//
// Facon 1.3 -- Yunque (post-gauntlet fixes)
//   - mate_reduction_applied_: one-shot guard so reduce_time("mate found")
//     fires at most once per search. Without it, is_mate_score() is true on
//     every iteration after a mate is found, applying x0.05 repeatedly and
//     collapsing the soft limit exponentially (x0.05^N).
//   - Complex position TM path: extend_time() now accepts a depth parameter.
//     When depth >= EMERGENCY_DEPTH (25, defined in timeman.cpp) and new_soft
//     would exceed the hard limit, hard is raised to match soft instead of
//     capping soft. Both limits rise together on subsequent extensions, capped
//     at 50% of raw remaining clock. Only triggered by real instability (a
//     stable position at depth 25+ would have fired easy-move reduction first).
//     EMERGENCY_DEPTH removed from search.h -- it is a TM internal constant.
//   - Aspiration window fail-low fix: beta_asp is no longer modified on a
//     fail-low. The old "beta_asp = (alpha_asp + beta_asp) / 2" squeezed the
//     upper bound and could cause artificial fail-highs on re-search via TT
//     and LMR interactions (yo-yo / see-saw effect). Fix: widen only in the
//     failing direction.
//   - Aspiration window verbosity: fail-low and fail-high events emit
//     "info string AW:" lines in the same style as TM messages.
//
// Facon 1.4 -- Hoja
//   - total_nodes(): public getter returning stats_.nodes + stats_.qnodes
//     after a go() call. Used by the bench command to report per-position
//     node counts without exposing the full SearchStats struct.
//   - LMR reduction table: precomputed int LMR_table[MAX_PLY][MAX_MOVES]
//     replaces the per-move std::log(depth) * std::log(move) / LMR_DIVISOR
//     calculation in the negamax hot path. Initialized once at startup via
//     init_lmr_table(). Same formula, same results -- pure speedup.
//   - FACON_DEBUG diagnostic counters: LMR attempted/re-searched, NMP
//     attempted/cutoffs, TT cutoffs. Compiled only with -DFACON_DEBUG.
//     Reported via "info string ST:" after each completed iteration.
//     Zero cost in release builds.
//   - Futility pruning constants: RFP_MAX_DEPTH, RFP_MARGIN, FUTILITY_MAX_DEPTH,
//     FUTILITY_MARGIN. Used by reverse futility pruning (node-level) and
//     move-level futility pruning in negamax.
//
// Facon 1.5 -- Espiga
//   - negamax() takes a new Move prev_move parameter (default MOVE_NONE),
//     used by the countermove heuristic to look up the move that most
//     recently refuted the opponent's last move at this node. The default
//     argument keeps existing call sites (root entry from go(), NMP
//     recursion) compatible without code changes.
//   - move_score() and sort_moves() take a new Move countermove parameter,
//     pre-computed once per node by the caller. Inserted as a new ordering
//     tier (ORDER_COUNTERMOVE = 65000) between killer2 (80000) and history
//     (max 50000).
//   - countermoves_[15][64]: new table indexed by [piece][to_square]. The
//     first dimension is sized 15 because the Piece enum uses non-contiguous
//     values (0=NO_PIECE, 1..6=W_PAWN..W_KING, 9..14=B_PAWN..B_KING).
//     Reset along with killers_ and history_ at the start of each search.
//   - Internal Iterative Reductions (IIR_MIN_DEPTH = 4): at PV nodes
//     without a TT hit, depth is reduced by 1 to avoid wasting nodes on
//     poorly-ordered first moves.
//   - Razoring (RAZOR_MAX_DEPTH = 2, RAZOR_MARGIN = 250): non-PV nodes at
//     shallow depth where static_eval falls far below alpha drop into a
//     quiescence verification that may return early.
//   - Late Move Pruning (LMP_MAX_DEPTH = 6): in non-PV nodes at shallow
//     depth, after enough legal quiet moves have been searched, additional
//     quiets are pruned entirely. Per-depth thresholds in LMP_TABLE
//     (search.cpp). Captures, promotions, and killers are exempt.
//   - SEE-aware capture ordering: captures are split into GOOD (SEE >= 0,
//     scored above killers) and BAD (SEE < 0, scored below history).
//     Replaces the single ORDER_CAPTURE constant. SEE is computed only
//     when needed; captures with attacker no more valuable than victim
//     skip the SEE call as they are always favorable.
//
// Facon 1.7 -- Filo
//   - History heuristic upgraded to the standard two-sided gravity scheme:
//     beta-cutoff quiets earn a bonus, the quiets searched before them at
//     the same node earn the symmetric malus, and both updates use the
//     gravity form so entries converge on +/-HISTORY_MAX instead of
//     clamping. move_score() maps entries back into the classic
//     [0, HISTORY_MAX] ordering band, leaving every other tier untouched.
//   - Continuation history (1-ply): a second two-sided gravity table
//     conditioned on the opponent's previous move, combined 1:1 with the
//     butterfly in move ordering. Persists across searches within a game
//     (cleared per game via new_game(), called from ucinewgame); the
//     butterfly keeps its per-search reset.
//   - Static evaluation channel: every non-check node evaluates once (the
//     TT eval is reused and bound-refined when available), records it in
//     eval_stack_[ply], and derives `improving` -- eval rising versus two
//     plies ago. The TT entry gained a 16-bit eval field by packing the
//     stored move into its natural 16 bits, keeping entries at 16 bytes.
//     RFP prunes more when improving, move-level futility prunes less, and
//     LMP tightens to two thirds of its threshold when not improving.
//   - Singular extensions: when the TT knows this node's best move to
//     serious depth with a usable bound, the node is re-searched with that
//     move excluded (excluded_[ply]) at reduced depth against a window
//     just below the TT score; if everything else fails low, the TT move
//     is singular and searches one ply deeper. The verification skips the
//     TT cutoff, stores nothing, and skips the excluded move before the
//     legal count -- an only-move is therefore correctly singular.
//   - ProbCut: at non-PV nodes of depth >= PC_MIN_DEPTH, SEE-safe captures
//     are tried at (depth - 4) against a null window at beta + PC_MARGIN;
//     the first one to reach it cuts the node immediately. Gated by the
//     static-eval channel (only attempted when plausibly failing high) and
//     vetoed by deep TT entries whose score already sits below the target.
//
// Facon 1.8 -- Cabo
//   - node_limit_: the "go nodes N" limit, copied from the time manager at
//     the start of each search and checked at every node of negamax() and
//     quiescence(), so a node-limited search stops at the limit and is
//     reproducible. 0 means no limit.
//   - eval_ctx_: the search's evaluation context (the pawn-structure cache),
//     passed to every evaluate() call. The cache used to be a static table
//     inside eval.cpp, shared with anything else that evaluated -- including
//     the debug commands the UCI thread runs during a search.
//   - The search is split in two. SearchWorker holds everything one search
//     thread owns -- the move-ordering tables, the evaluation context, the
//     per-ply stacks, the node counters, the root result -- together with
//     the search functions that use them. Search, the global Searcher, owns
//     the worker and is what the rest of the program calls: go(),
//     new_game(), total_nodes(). The worker lives on the heap and starts
//     in the state the static object started in; the tables, their reset
//     policies and the search itself are unchanged.
//   - move_score() and sort_moves() removed, with the ordering constants
//     ORDER_COUNTERMOVE, ORDER_CAPTURE_GOOD and ORDER_CAPTURE_BAD: the move
//     pickers (movepick.h) order the moves now, in stages rather than by
//     score bands. The history tables keep their range and updates;
//     HISTORY_MAX is no longer an ordering band, only the bound the gravity
//     updates converge on.
//   - quiescence_evasions(): quiescence search for a side in check, which
//     searches every legal evasion instead of standing pat and scores a
//     side without one as mated.
//   - LMP_SPARE_CHECKS_MAX_DEPTH: up to this depth, late move pruning
//     spares the quiet moves that give check. Move-level futility pruning
//     spares them at every depth it acts on.
//   - eval_in_use(): the evaluation the search uses, one function for every
//     static evaluation it reads -- the raw evaluation, scaled toward a
//     draw as the half-move clock nears the 50-move limit (from
//     FIFTY_MOVE_SCALE_START on), and clamped to +/-EVAL_LIMIT, below the
//     mate scores. The transposition table keeps the raw evaluation.
//   - SearchProfile (FACON_DEBUG builds only): counters of what the search
//     does -- nodes by kind, how often each pruning, reduction and
//     extension fires, how the nodes end and how early their cutting move
//     comes -- kept by each worker and accumulated across searches until
//     reset. Search::profile() returns them summed over the workers and
//     Search::reset_profile() zeroes them; "bench" and the "profile"
//     command (uci.cpp) print them. They replace the five diagnostic
//     counters SearchStats carried in FACON_DEBUG builds, which go() reset
//     on every search.
//   - tt_store(): every TT store of the search goes through it, so that the
//     profile counts what each store did (TTStore, tt.h): five counters,
//     TT_STORE_EMPTY to TT_STORE_CURRENT, in TTStore's order.
//   - quiescence() and quiescence_evasions() probe the TT, store their
//     results at depth 0 and are fail-soft (search.cpp); the profile counts
//     their TT hits, the cutoffs and the stores (Q_TT_HITS, Q_TT_CUTOFFS,
//     Q_TT_STORES).
//   - negamax() takes cut_node (default false, the root's): whether the
//     node is expected to fail high. Internal iterative reductions read it:
//     they now apply at expected cut nodes as well as at PV nodes, which
//     principal variation search leaves few (search.cpp).
//   - SearchProfile: PVS_SCOUTS, PVS_RESEARCHES and PVS_RESEARCH_LOWS count
//     the zero-window searches of later moves at PV nodes and the
//     open-window searches that follow them, in place of LATE_OPEN_PV, the
//     later moves searched with the open window. RFP_CUTS_PV is gone:
//     reverse futility pruning no longer runs at PV nodes.
//   - Null-move pruning: its reduction grows with the depth and with the
//     static evaluation's margin over beta (NMP_DEPTH_DIVISOR,
//     NMP_EVAL_DIVISOR, NMP_EVAL_REDUCTION_MAX); NMP_REDUCTION is the base.
//   - PC_REDUCTION names the plies ProbCut's searches drop, and a
//     static_assert keeps PC_MIN_DEPTH above it (the searches keep at
//     least one ply).
//   - SearchProfile: NMP_PLIES, the plies the null-move reductions took
//     off, replaces NMP_TRIES_BELOW and NMP_CUTS_BELOW: the null move no
//     longer runs with the static evaluation below beta.
//   - PruneLog (FACON_DEBUG builds only): a sample of the nodes reverse
//     futility, razoring, the null move and ProbCut end, kept by each
//     worker, which the "precision" command (uci.cpp) searches again to
//     count the wrong decisions. Search::prune_log() and
//     Search::reset_prune_log() reach it.
//   - Late move reductions (search.cpp): LMR_MIN_MOVES drops from 3 to 1,
//     and LMR_MIN_MOVES_PV (2) is new; LMR_BASE (0.5) joins LMR_DIVISOR,
//     both now public, since init_lmr_table() reads them instead of a copy
//     of the divisor. New: the adjustments' constants (LMR_PV_ADJ,
//     LMR_CUT_NODE_ADJ, LMR_NOT_IMPROVING_ADJ, LMR_KILLER_ADJ, LMR_CHECK_ADJ,
//     LMR_HISTORY_DIVISOR, LMR_HISTORY_MAX_ADJ) and the re-search's
//     (LMR_DEEPER_MARGIN, LMR_DEEPER_MARGIN_PER_PLY,
//     LMR_SHALLOWER_MARGIN_PER_PLY).
//   - SearchProfile: LMR_DEEPER, LMR_SHALLOWER and LMR_NOT_RESEARCHED count
//     how the reduced moves that beat alpha were searched again;
//     LMR_RESEARCHES counts those moves, whether searched again or not.
//   - PruneLog: nine more kinds for the reduction decisions (a reduced move
//     whose reduced search failed low), sorted by what adjusted the
//     reduction, so that "precision" also counts the reduced moves that a
//     search at full depth finds better than alpha.
//   - The evaluation in use is no longer scaled by the half-move clock:
//     FIFTY_MOVE_SCALE_START is gone, and eval_in_use() takes the raw
//     evaluation alone and clamps it to +/-EVAL_LIMIT.
//   - Move-level futility pruning acts up to depth 10 (FUTILITY_MAX_DEPTH,
//     2 before), and its margin gains a base: FUTILITY_MARGIN_BASE (50,
//     new) plus FUTILITY_MARGIN (60, 150 before) per ply.
//   - PruneLog: two more kinds, for the quiet moves that late move pruning
//     and futility pruning skip, so that "precision" also counts the
//     skipped moves a search finds better than alpha. FIRST_MOVE_KIND
//     replaces FIRST_REDUCTION: the move prunings come before the
//     reductions. quiescence_value(), on the worker and on Search, gives a
//     position's quiescence value, for the moves skipped at depth 1.
//   - Correction history: tables in each worker that learn, per class of
//     position, how far the static evaluation misses what the search finds,
//     and correct it -- five keyed by the board's keys over classes of
//     pieces (pawns, minor pieces, major pieces, each color's non-pawn
//     pieces), two by the last two moves. correction() reads them,
//     update_correction() trains them; their constants are CORRECTION_*.
//     new_game() clears them with the continuation history.
//   - The butterfly history (history_) is halved at the start of each
//     search instead of cleared, and cleared per game: new_game() clears
//     it with the continuation history. HISTORY_BONUS_SCALE and
//     HISTORY_BONUS_MAX set the step of a cutoff's history updates,
//     HISTORY_BONUS_SCALE times depth^2 up to HISTORY_BONUS_MAX, where it
//     was depth^2 up to HISTORY_MAX.
//   - Comment correction: the 1.7 note above on singular extensions does
//     not always hold. Out of check, a verification left with no legal move
//     but the excluded one scores a stalemate, 0, and the only move is not
//     singular whenever the verification's bound is at or below 0
//     (search.cpp).
//   - root_first_ and root_raised_: what an iteration proved at the root,
//     the first root move it completed and the last one after it to beat
//     alpha, so that go() can play the second when the search stops inside
//     the iteration; a fail-low of the aspiration window clears both.
//     root_raised_score_ and root_raised_pv_ keep that move's score and
//     line, for go()'s output when it is played. Late move reductions apply
//     at nodes in check too (the comment of the LMR parameters).
//   - Lazy SMP. Search is a pool of search threads, from THREADS_DEFAULT
//     (1) to THREADS_MAX (1024), each with a worker that the thread creates
//     itself. Thread 0 is the main thread: it runs every search the UCI
//     layer asks for -- the std::thread uci.cpp started for each "go" is
//     gone -- prints the output and bestmove, applies the time manager and
//     decides the move. The others, the helpers, run the same iterative
//     deepening on the same position for as long as the main thread
//     searches, silently, and share nothing with it but the transposition
//     table. A worker knows its pool and its index (0 for the main thread):
//     help() is a helper's search; begin_iteration(), aspiration_search()
//     and reset_search_state() are what go() and help() share; poll_stop()
//     is the check every 2048 nodes, which also publishes the worker's
//     node count (nodes_published_) for the main thread's totals. The node
//     limit of "go nodes" is node_limit_ with one thread (checked at every
//     node, exact) and shared_node_limit_ with helpers (the total of every
//     thread, checked by the main thread every 2048 of its nodes).
//   - The move is chosen by a vote of the threads when helpers search too
//     and no depth limit is set. Every worker keeps its opinion (opinion_,
//     a RootOpinion: the move of its last completed iteration, or the one
//     an interrupted iteration proved better, with its score, depth and
//     line), written by record_iteration() and record_interrupted(); the
//     main thread has Search::vote() weigh them once the helpers are idle
//     (VOTE_SCORE_OFFSET, VoteResult, opinion_of()).
//   - The correction history's five position tables (pawn, minor, major and
//     each color's non-pawn) are shared by the pool's threads:
//     CorrectionTables, owned by Search (correction_tables_) and reached
//     by each worker through corr_; correction_gravity() reads and writes
//     an entry as a relaxed atomic. The two move tables (corr_move_) stay
//     each worker's. A worker shrinks by about 320 KB, and with one thread
//     the search is the same, node for node.
//   - The shared position tables live in a block of their own, which the
//     pool allocates once, before its first worker (set_threads(),
//     allocate_correction_tables()): on a page boundary, and on Linux on a
//     2 MB one with a huge page asked for, as for the TT's table. Inside
//     the Search object, among the program's static data, they cost the
//     bench about 4% of its speed with one thread on the developer's
//     machine. Search holds the block (correction_memory_) and points to
//     the tables (correction_tables_).
//   - EVAL_LIMIT sits below the tablebase band (SCORE_TB_WIN_MIN, types.h):
//     27974, 28487 before, far above any evaluation the engine makes. The
//     vote lets a proven win decide alone -- a tablebase win as well as a
//     mate -- and keeps the proven losses out.
//   - Syzygy tablebases in the search (syzygy.h): the pool's
//     tb_cardinality_ and tb_probe_depth_, which negamax() reads, set for
//     each search -- by start() from the tables loaded and the options, by
//     search() to no probes, so the bench and "precision" never probe.
//     SearchStats::tbhits counts the hits, published like the node count
//     (tbhits_published_, helper_tbhits(), search_tbhits()) for the
//     "tbhits" of the info lines.
//   - The comment of LMR_table says which row a node deeper than its last
//     reads (search.cpp clamps the index).
//   - The root's ranking by the tablebases: the pool's tb_root_, written by
//     the main thread as its search begins -- which turns the probes in the
//     tree off, tb_cardinality_ to 0, for a root ranked by DTZ or not won
//     --; root_move_allowed(), which negamax() asks at the root;
//     tb_in_use(), for "tbhits", and tb_root_score(), the tables' verdict;
//     and the worker's shown_score() and table_shown(), for the scores the
//     output shows.
//
// Facon 1.9 -- Vaina
//   - A static_assert keeps SE_MIN_DEPTH high enough for the singular
//     verification to keep a ply of search: at depth 0 it would run in
//     quiescence, which does not know the excluded move.
//   - Removed, never read: SearchStats::tt_hits (the search profile has its
//     own count) and last_output_ms_.
//   - Comment corrections: help() also shares the correction history's
//     position tables; the aspiration window is left out after any decisive
//     score, a tablebase result included; current_depth_ is set by
//     begin_iteration() and read by more than the heartbeat; and
//     root_move_count_ serves the "new best" line, not currmove. The
//     comments on the search's constants describe them as they are.
//   - Header: the 1.0 section, which this file lacked, added.
//   - SearchStats: a node is in one of its two node counters, not in both.
//     A node that negamax() receives at depth 0 and passes to quiescence()
//     was counted by each of them; negamax() now takes it out of its own
//     count (search.cpp). The comments of nodes and qnodes, and of the
//     search profile's NODES, say what each one counts.
//   - The search profile's NMP_CUTS: a null-move search that fails high with
//     a mate or a tablebase score no longer cuts (search.cpp), and the
//     comment says which ones the counter counts.
//   - Comment of root_first_ and root_raised_: after a fail-high of the
//     aspiration window root_raised_ carries over until the next search
//     finds that move below alpha; negamax() then clears it (search.cpp).
//   - negamax() and quiescence() take in_check, whether the side to move is
//     in check, from their caller (search.cpp).
//   - LMR_table is declared int8_t: its values fit in a byte.
//   - Comments of IIR: it reduces a node that has no TT move, with or
//     without a TT entry (search.cpp).
//   - Comment of eval_ctx_: the evaluation context holds a second cache, of
//     the kings' pawn terms (eval.h).
//   - The search's parameters are declared FACON_TUNABLE (tune.h), which a
//     normal build reads as constexpr: there they are the same constants.
//     In the tune build they are variables, each one set by a UCI option;
//     there the static_asserts on SE_MIN_DEPTH and on ProbCut's depths are
//     left out, as the options' ranges and tune_apply() keep what they
//     check. tune_params() and tune_apply(), tune build only.
//   - The search's parameters take the values of an SPSA tune of the fifty
//     of them together (30,000 game pairs of self-play at 10+0.1), rounded.
//     PC_MIN_DEPTH is 6, not the tune's 5: it must stay above PC_REDUCTION,
//     now 5, and the tune build raised it to 6 whenever the two met. The
//     comments that stated the old values state the new ones; a note says
//     where the values come from.
//   - MultiPV: MULTIPV_DEFAULT and MULTIPV_MAX, the option's default and
//     largest value; start() takes the number of lines, which the pool
//     keeps in multipv_ (search() always one). The main thread's worker
//     searches them one after another in each iteration (go(),
//     search.cpp): RootLine, lines_ and prev_lines_ hold them,
//     multipv_line_ says which one is being searched, root_hint_ is the
//     root move tried first for it, and root_line_taken() the root moves
//     its search leaves out.
//   - Ponder: SearchResult::ponder, the move bestmove names for the GUI to
//     ponder on; start() takes the "Ponder" option, which the pool keeps
//     in report_ponder_ (search() never names one); ponderhit(), for the
//     "ponderhit" command, under the stop mutex, which guards TM.pondering
//     too. Comments of go(), start() and stop(): bestmove waits for
//     "ponderhit" or "stop" while the search ponders.
//   - searchmoves: start() takes the root moves the search may play, which
//     the pool keeps in search_moves_ (search() none, for every move);
//     root_move_allowed() keeps the root to them. A mate search ("go
//     mate") probes no tables: tb_cardinality_ is 0 for it.
// =============================================================================

#pragma once

#include "types.h"
#include "board.h"
#include "tt.h"
#include "timeman.h"
#include "movegen.h"
#include "eval.h"
#include "syzygy.h"           // Syzygy::RootRanking -- the root the tablebases rank
#include "tune.h"             // FACON_TUNABLE, TuneParam -- the tune build
#include <atomic>             // std::atomic -- the helpers' stop flag, the published node counts
#include <condition_variable> // std::condition_variable -- the pool threads' waits
#include <memory>             // std::unique_ptr -- each pool thread owns its worker
#include <mutex>              // std::mutex -- the pool threads' job slots
#include <thread>             // std::thread -- the pool's threads
#include <vector>             // std::vector -- the pool's threads (and PruneLog's records)
#ifdef FACON_DEBUG
#  include <iosfwd> // std::ostream -- SearchProfile::print()
#  include <string> // std::string -- PruneLog's positions
#endif

// =============================================================================
// SEARCH RESULT
// =============================================================================
// Returned by the top-level search function with the best move and score.
// 'ponder' is the move "bestmove X ponder Y" names for the GUI to ponder on
// (Y), legal in the position after best_move: found only when the "Ponder"
// option is on (Search::start()), and MOVE_NONE otherwise or when there is
// none (go(), search.cpp).

struct SearchResult {
    Move  best_move = MOVE_NONE;
    Score score     = 0;
    int   depth     = 0;  // Depth of the last completed iteration
    Move  ponder    = MOVE_NONE;
};

// =============================================================================
// SEARCH STATS
// =============================================================================
// Counters updated during search, used for UCI info output.
//
// The node count the engine reports is nodes + qnodes, and a node is counted
// by the function that searches it. negamax() counts every node it is called
// on; one that arrives at depth 0 it passes to quiescence(), which searches
// it and counts it, and negamax() takes it out of its own count at the
// hand-over. Both functions were called on that node, and it is counted
// once, as a quiescence node.
//
// A node searched more than once is counted each time: by a re-search, by
// the singular verification, and by razoring, whose verification is a
// quiescence search of the node negamax() is at.

struct SearchStats {
    uint64_t nodes    = 0;  // negamax()'s nodes, less those it passed to
                            // quiescence() at depth 0
    uint64_t qnodes   = 0;  // quiescence()'s nodes, those negamax() passed
                            // to it included
    uint64_t tbhits   = 0;  // Positions the tablebases answered (negamax())
    int      seldepth = 0;  // Maximum depth reached including quiescence
    // Note: use (nodes + qnodes) for total node count and NPS reporting.
};

// =============================================================================
// SEARCH PROFILE (FACON_DEBUG builds only)
// =============================================================================
// Counters of what the search does: how many nodes of each kind it visits,
// how often each pruning, reduction and extension fires, how the nodes end
// and how early the move that cuts a node comes. They measure a change to
// the search on its tree, in minutes, before games measure it in Elo.
//
// Compiled only when FACON_DEBUG is defined (the CMake option of that name).
// A release build has neither the counters nor the code that updates them:
// the search updates them through the PROFILE_ macros of search.cpp, which
// expand to nothing there. With them compiled in, the search visits exactly
// the same tree, so the bench signature is the same.
//
// Each worker keeps its own profile, so no counter is shared between
// threads; Search::profile() sums them over the workers. Unlike SearchStats,
// a profile is not reset by go(): it accumulates over every search until
// reset_profile(), so a whole bench run, or a batch of positions searched
// one after another, adds up to one profile. "bench" resets it before its
// first position and prints it after the results; the "profile" command
// prints what has accumulated and resets it.

#ifdef FACON_DEBUG
struct SearchProfile {
    // One slot of count[] per counter. "Main search" is negamax(). A node is
    // "expanded" when it gets past the TT cutoff test at a depth above 0;
    // every expanded node then ends in exactly one way: a pruning that
    // returns (reverse futility, razoring, null move, ProbCut), a cutoff, a
    // fail-low, an exact score or no legal move -- unless the search is
    // aborted on the way.
    enum Counter {
        // Nodes
        NODES,               // main-search nodes, counted on entry:
                             // SearchStats::nodes plus TO_QUIESCENCE
        QNODES,              // quiescence nodes, as SearchStats::qnodes counts them
        IN_CHECK,            // main-search nodes in check, extended one ply
        DRAWS,               // main-search draws: repetition, the 50-move rule
        TO_QUIESCENCE,       // main-search nodes at depth 0, passed to quiescence()
        TT_HITS,             // main-search nodes whose position the TT held
        TT_CUTOFFS,          // ... that returned the TT score without searching
        TT_STORE_EMPTY,      // TT stores into an empty entry (these five
                             // follow TTStore's order, tt.h)
        TT_STORE_SAME,       // ... over the same position's entry
        TT_STORE_SAME_KEPT,  // stores not made: the same position's deeper
                             // entry from this search was kept
        TT_STORE_OLDER,      // stores over another position's entry from an
                             // earlier search
        TT_STORE_CURRENT,    // ... from this search
        PV_NODES,            // expanded nodes with an open window (beta - alpha > 1)
        NONPV_NODES,         // expanded nodes with a null window
        IIR,                 // PV and expected cut nodes reduced one ply for
                             // lack of a TT move

        // Pruning of whole nodes
        RFP_CUTS,            // nodes reverse futility pruning returned from
        RAZOR_TRIES,         // razoring verifications run (a quiescence search each)
        RAZOR_CUTS,          // ... after which the node returned
        NMP_TRIES,           // null-move searches
        NMP_PLIES,           // the plies their reductions took off, summed
        NMP_CUTS,            // null-move searches that failed high without a
                             // decisive score: the node returned
        PROBCUT_TRIES,       // nodes that passed ProbCut's gate and TT veto
        PROBCUT_CUTS,        // ... and returned on one of its captures

        // Extensions, reductions and pruning of moves
        SINGULAR_TRIES,      // singular verifications run
        SINGULAR_EXTENSIONS, // ... that extended the TT move
        MOVES_SEARCHED,      // legal moves searched by the main search
        LMR_REDUCED,         // ... searched first at a reduced depth
        LMR_PLIES,           // the plies those reductions took off, summed
        LMR_RESEARCHES,      // reduced searches that beat alpha, each searched
                             // again with the zero window -- normally at full
                             // depth -- unless LMR_NOT_RESEARCHED says not
        LMR_RESEARCHES_PV,   // ... of them at PV nodes
        LMR_DEEPER,          // ... searched again one ply deeper than normal
        LMR_SHALLOWER,       // ... set one ply shallower than normal
        LMR_NOT_RESEARCHED,  // ... of those, not searched again: one ply
                             // shallower was no deeper than the reduced search
        PVS_SCOUTS,          // moves after the first at a PV node searched at
                             // full depth with a zero window, without a
                             // reduction
        PVS_RESEARCHES,      // moves after the first at a PV node searched
                             // again with the open window, their zero-window
                             // search (reduced or not) having beaten alpha
        PVS_RESEARCH_LOWS,   // ... that came back at or below alpha
        LMP_NODES,           // nodes where late move pruning gave up on the
                             // remaining quiet moves (up to
                             // LMP_SPARE_CHECKS_MAX_DEPTH, all but the checks)
        FUTILITY_NODES,      // nodes where move-level futility pruning gave up
                             // on the remaining quiet moves, all but the checks
        FUTILITY_NODES_PV,   // ... of them PV nodes

        // How the expanded nodes that reach the move loop end
        CUTOFFS,             // a move failed high
        CUTOFFS_PV,          // ... at a PV node
        CUTOFF_PLACE_SUM,    // each cutting move's place (1 = first searched), summed
        CUTOFF_AT_1,         // the cutting move was the 1st move searched,
        CUTOFF_AT_2,         // the 2nd, ...
        CUTOFF_AT_3,
        CUTOFF_AT_4,
        CUTOFF_AT_5,
        CUTOFF_AT_6,
        CUTOFF_AT_7,
        CUTOFF_AT_LATER,     // ... the 8th or a later one (CUTOFF_BUCKETS below)
        CUTOFF_BY_TT,        // the cutting move was the TT move,
        CUTOFF_BY_CAPTURE,   // another capture or a promotion,
        CUTOFF_BY_KILLER,    // a killer,
        CUTOFF_BY_COUNTER,   // the countermove,
        CUTOFF_BY_QUIET,     // another quiet move
        FAIL_LOWS,           // no move raised alpha
        FAIL_LOWS_PV,        // ... at a PV node
        FAIL_LOW_MOVES,      // the moves those nodes searched, summed
        EXACTS,              // a move raised alpha and none failed high: PV nodes
                             // only, since a null window has no score between
                             // its bounds
        NO_LEGAL_MOVE,       // mate or stalemate

        // Quiescence
        Q_IN_CHECK,          // quiescence nodes in check, which search the evasions
        Q_STAND_PAT_CUTS,    // quiescence nodes whose stand pat failed high
        Q_MOVES,             // legal moves searched by quiescence, evasions included
        Q_CUTOFFS,           // quiescence nodes where a move failed high
        Q_TT_HITS,           // quiescence nodes whose position the TT holds
        Q_TT_CUTOFFS,        // ... ended by the stored bound
        Q_TT_STORES,         // results quiescence stored (the TT_STORE_ counters
                             // above count them too, with the main search's)

        COUNTERS             // the number of counters above
    };

    // The places CUTOFF_AT_1 to CUTOFF_AT_LATER count: 8, the last one also
    // taking every later place. They cover the first moves -- the first one
    // never reduced, the quiet ones open to late move reductions from the
    // second (the third at a PV node; LMR_MIN_MOVES) -- up to the 8th: the
    // count of moves searched after which late move pruning gives up on the
    // quiet moves of a node at depth 1 (LMP_TABLE in search.cpp; fewer when
    // the position is not improving). Most cutoffs come from the first move;
    // the places after it show how the rest are spread.
    static constexpr int CUTOFF_BUCKETS = CUTOFF_AT_LATER - CUTOFF_AT_1 + 1;

    uint64_t count[COUNTERS] = {};

    // Adds another profile's counters to these: the totals over the workers.
    void add(const SearchProfile& other);

    // Prints the profile as plain text: the counts, and the shares and
    // averages that make them comparable from one version to the next.
    void print(std::ostream& out) const;
};
#endif

// =============================================================================
// PRUNING LOG (FACON_DEBUG builds only)
// =============================================================================
// A sample of the search's pruning and reduction decisions, to measure how
// often each one is wrong -- the precision half of the search's profile. A
// pruning record is a node that one of the node prunings ended without
// searching its moves: the position, its ply, the depth left and the
// window. A move record is a quiet move judged no better than alpha
// without a full search -- a move that late move pruning or futility
// pruning skipped, or a late move whose reduced search failed low: the
// position after the move, its ply, the full depth the move would have
// had, and the window of the node it was played from. The "precision"
// command (uci.cpp) searches each recorded position again, normally, at
// that depth, and counts the decisions that search contradicts: a node
// ended as failing high (reverse futility, null move, ProbCut) whose search
// ends below beta, one ended as failing low (razoring) whose search ends
// above alpha, or a move whose search, seen from the node, beats alpha. A
// move skipped at depth 1 has a full depth of 0: its search is a
// quiescence search.
//
// Of the moves a pruning skips, the first at a node is recorded: once a
// pruning skips a quiet move, the move picker stops handing out the moves
// it would skip after it (skip_quiets(), movepick.h), so the first is the
// one the picker ranks highest of those skipped. Late move pruning decides
// before the move is made: a move it skips is made to be recorded, and an
// illegal one is not.
//
// The sample is uniform over a run, whatever its length: reservoir sampling
// keeps SAMPLES records of each kind, and every decision offered since the
// last reset is equally likely to be among them. The generator has a fixed
// seed, so the same run samples the same decisions; the kinds share it, so
// a kind added or taken out changes the samples of the others too. The
// decisions taken in a singular verification, which searches a node with
// its best move left out, are not recorded: a recorded node would not say
// which move was missing, and the moves decided there are left out with
// it.
//
// Like SearchProfile it is kept by each worker, filled through one-line
// macros (LOG_PRUNING, LOG_SKIPPED_MOVE and LOG_REDUCTION, search.cpp) and
// reset only on request (Search::reset_prune_log(); "bench" does it before
// its first position), and a release build has neither the log nor the
// code that fills it.
#ifdef FACON_DEBUG
struct PruneLog {
    // The node prunings, in the order negamax() tries them; the move
    // prunings, in the order its move loop tries them; then the reduction
    // decisions, sorted by what adjusted the reduction, each record under
    // the first kind that fits it: the reductions at PV nodes, of the
    // killers and the countermove, of the moves that give check, of the
    // moves whose history moves the reduction a ply or more (one way or the
    // other), and the rest by node type and the improving flag.
    enum Kind {
        REVERSE_FUTILITY, RAZORING, NULL_MOVE, PROBCUT,
        LATE_MOVE_PRUNING, FUTILITY,
        LMR_PV, LMR_KILLER, LMR_CHECK, LMR_GOOD_HISTORY, LMR_BAD_HISTORY,
        LMR_CUT_NOT_IMPROVING, LMR_CUT_IMPROVING,
        LMR_ALL_NOT_IMPROVING, LMR_ALL_IMPROVING,
        KINDS
    };

    // The first kind whose records are moves: the move prunings, then the
    // reductions. The precision command judges the records of this kind and
    // the later ones against alpha, from the node's side.
    static constexpr int FIRST_MOVE_KIND = LATE_MOVE_PRUNING;

    // Records kept of each kind: a rate near 0.5% then shows as a handful
    // of wrong decisions, and the fifteen samples of a bench at depth 16
    // verify in about a minute.
    static constexpr int SAMPLES = 1500;

    struct Record {
        std::string fen;    // the position, as Board::get_fen() writes it:
                            // the node, or after the move
        int         ply;    // that position's distance from the root: the
                            // window counts a mate from the root, a new
                            // search of the position from the position
        int         depth;  // the depth left at the node; for a move, its
                            // full depth
        Score       alpha;  // the window of the node
        Score       beta;
    };

    // The sample of each kind, in no particular order.
    std::vector<Record> records[KINDS];

    // Decisions of each kind offered since the last reset.
    uint64_t seen[KINDS] = {};

    // Offers a decision to its kind's sample: kept outright while the
    // sample has room, then in place of a random record with probability
    // SAMPLES / seen.
    void note(Kind kind, const Board& board, int ply, int depth,
              Score alpha, Score beta);

    // The kind's name, as the precision report prints it.
    static const char* name(int kind);

private:
    // xorshift64 state, from a fixed seed.
    uint64_t rng_ = 0x9E3779B97F4A7C15ULL;
};
#endif

// =============================================================================
// SEARCH WORKER
// =============================================================================
// Everything one search thread owns: the move-ordering tables (killers,
// butterfly and continuation history, countermoves), the evaluation context,
// the per-ply stacks (static evaluations, singular exclusions, principal
// variation), the node counters and the abort flag, the root result -- and
// the search functions that read and write them. Nothing in a worker is
// shared with another worker. What threads do share lives outside it: the
// transposition table (TT), the correction history's position tables (the
// pool's, Search), and, for the main thread alone, the time manager (TM). A
// new search table belongs here too, so that it is per-thread from the
// start, unless it is meant to be shared.
//
// Each thread of the pool (Search, below) has a worker, which the thread
// creates itself: its pages are first written by that thread, so on a
// machine with several memory nodes they sit on the thread's own. The
// worker of thread 0, the main thread, runs go(): the search the UCI layer
// asks for, with its output and the time manager. The others, the helpers,
// run help(): the same iterative deepening, silent, until the main thread
// stops them. A worker is large -- the continuation history alone is about
// 3.5 MB -- so it lives on the heap. Every member starts at its default
// member initializer (the arrays at zero, through "= {}"): the state the
// search object started in when it was a static object.

class Search;  // The pool of search threads, below: each worker knows its own.

class SearchWorker {
    // The pool zeroes a helper's published counts before the helper starts
    // (nodes_published_ and tbhits_published_, below), and reads every
    // worker's opinion_ for the vote that chooses the move (Search::vote()).
    friend class Search;

public:

    // A worker of the pool 'pool', its thread's index there: 0 for the main
    // thread, which runs go(); 1 and up for the helpers, which run help().
    // Out of line (search.cpp): it takes the pool's correction tables,
    // which this header declares only after the worker.
    SearchWorker(Search& pool, int index);

    // Per-GAME reset (called from ucinewgame, through Search::new_game()):
    // clears the worker's tables whose signal persists across searches
    // within a game -- the butterfly, the continuation history and the
    // correction history's move tables; the pool clears the position tables
    // it shares. Per-search resets, and the butterfly's halving, live in
    // reset_search_state(), at the start of every search.
    void new_game();
    // The main thread's search: a full iterative deepening search on the
    // given board. Reads its limits from TM (TimeManager): the clock or
    // movetime, the depth limit, the node limit, and whether this is
    // "go infinite" or "go ponder". Starts the helpers once it knows there
    // is something to search, and stops them before it returns. Prints UCI
    // info lines to stdout and returns the best move found, with the move
    // to ponder on when the "Ponder" option asks for it. Does not print
    // bestmove: the pool does (Search, in search.cpp), after waiting for
    // "stop" under "go infinite", or for "ponderhit" or "stop" while the
    // search ponders.
    SearchResult go(Board& board);

    // A helper's search: the same iterative deepening as go(), from depth
    // 1, on its own copy of the root position, with its own aspiration
    // windows and tables, sharing only the transposition table and the
    // correction history's position tables. It prints nothing, never reads
    // the time manager, and has no limit of its own: it searches until the
    // main thread stops it (Search::stop_helpers()).
    void help(Board& board);

    // Returns total nodes searched in this worker's last search (negamax +
    // quiescence). For the main thread's worker, Search::total_nodes() adds
    // the helpers' counts to it, for the bench's per-position and total
    // node counts.
    uint64_t total_nodes() const { return stats_.nodes + stats_.qnodes; }

    // The node count this worker last published (poll_stop(), every 2048
    // nodes, and the exact count when help() ends), for the main thread's
    // totals: a relaxed atomic, the one counter another thread reads while
    // the worker searches.
    uint64_t nodes_published() const {
        return nodes_published_.load(std::memory_order_relaxed);
    }

    // The same for the tablebase hits (tbhits_published_).
    uint64_t tbhits_published() const {
        return tbhits_published_.load(std::memory_order_relaxed);
    }

#ifdef FACON_DEBUG
    // This worker's search profile (see SearchProfile), accumulated since
    // the last reset_profile(), and that reset.
    const SearchProfile& profile() const { return profile_; }
    void reset_profile() { profile_ = SearchProfile{}; }

    // This worker's pruning log (see PruneLog), filled since the last
    // reset_prune_log(), and that reset, which also restarts its generator.
    const PruneLog& prune_log() const { return prune_log_; }
    void reset_prune_log() { prune_log_ = PruneLog{}; }

    // The value of the quiescence search of a position, with the full
    // window: the search a move skipped at depth 1 would have had, for the
    // "precision" command (uci.cpp). As go(), it resets the per-search
    // state first -- the butterfly history halved, not cleared -- and
    // reads its limits from TM; unlike it, it prints nothing.
    Score quiescence_value(Board& board);
#endif

    // -------------------------------------------------------------------------
    // PUBLIC SEARCH CONFIGURATION CONSTANTS
    // -------------------------------------------------------------------------
    // Constants used by structures defined outside the class (e.g. LMP_TABLE
    // in search.cpp) must be public to be accessible from the global scope.
    //
    // The search's parameters, here and in the private section below, are
    // declared FACON_TUNABLE (tune.h). Their values are those of an SPSA
    // tune of the fifty of them together, rounded: 30,000 game pairs of
    // self-play at 10+0.1 (1.9).

    // Maximum depth where LMP applies. Beyond this, threshold is too large
    // to provide meaningful savings vs the risk of pruning a critical move.
    // Used by LMP_TABLE (defined in search.cpp) to size and index the
    // per-depth move-count threshold array.
    static constexpr int LMP_MAX_DEPTH = 6;

    // The base of late move reductions: the entry of LMR_table for depth d
    // and the m-th legal move is int(LMR_BASE + ln(d) * ln(m) / LMR_DIVISOR).
    // The offset, just under a half, all but rounds to the nearest ply; a
    // larger divisor reduces less.
    // Read by init_lmr_table() (search.cpp), which is not a member.
    static FACON_TUNABLE double LMR_BASE    = 0.49;
    static FACON_TUNABLE double LMR_DIVISOR = 2.17;

#ifdef FACON_TUNE
    // The tune build's parameters (tune.h): the search's constants declared
    // FACON_TUNABLE, LMP_TABLE's entries and the two above, each with the
    // range and the SPSA step of its option. count receives how many there
    // are. The UCI handler lists them, sets them and prints them for a
    // tuner (uci.cpp).
    static TuneParam* tune_params(int& count);

    // Puts the options' values in place: every parameter gets its option's
    // value -- LMR_BASE and LMR_DIVISOR a hundredth of it --, PC_MIN_DEPTH
    // is raised above PC_REDUCTION when it is not, and LMR_table is worked
    // out again. With no search running: the search threads read them.
    static void tune_apply();
#endif

private:
    SearchStats stats_;

#ifdef FACON_DEBUG
    // The search profile: counters of what this worker's searches did,
    // updated through the PROFILE_ macros (search.cpp). Not reset by go();
    // see SearchProfile.
    SearchProfile profile_;

    // The pruning log: a sample of the nodes this worker's prunings ended,
    // of the moves its move prunings skipped and of its reduction
    // decisions, filled through LOG_PRUNING, LOG_SKIPPED_MOVE and
    // LOG_REDUCTION (search.cpp). Not reset by go(); see PruneLog.
    PruneLog prune_log_;

    // Offers a quiet move that late move pruning or futility pruning skips
    // to the log, under kind: the position after the move, its ply
    // (ply + 1), its full depth (depth - 1) and the node's window. A move
    // not made yet (made false: late move pruning's) is made for it and
    // unmade, and not offered if illegal; a made one is legal already.
    void log_skipped_move(PruneLog::Kind kind, Board& board, Move m,
                          bool made, int ply, int depth,
                          Score alpha, Score beta);

    // The log's kind for a reduction decision: the first kind that fits, in
    // PruneLog::Kind's order -- a PV node, a killer or the countermove, a
    // move that gives check, a history at or beyond LMR_HISTORY_DIVISOR
    // either way, then the node type and the improving flag.
    static PruneLog::Kind reduction_kind(bool pv_node, bool killer_or_counter,
                                         bool gives_check, int history,
                                         bool cut_node, bool improving);
#endif

    // The pool this worker belongs to, and its thread's index there (0: the
    // main thread). Set at construction, never changed.
    Search&   pool_;
    const int index_;

    // Abort flag: set to true when the search must stop -- for the main
    // thread, the hard time limit, "stop" or the node limit; for a helper,
    // the main thread's signal (poll_stop()). Checked at the top of every
    // negamax() and quiescence() call so the recursion unwinds naturally --
    // all unmake_move() calls execute, the board stays consistent, and no
    // TT pollution occurs from partial results. Reset to false at the start
    // of each search (reset_search_state()).
    bool abort_search_ = false;

    // Node limit for this search ("go nodes N"), copied from TM.node_limit
    // at the start of go() when the main thread searches alone; 0 = no
    // limit, and always 0 for a helper. Checked at every node of negamax()
    // and quiescence() -- not every 2048 like the clock -- so the search
    // stops when the total node count reaches it, and two searches with the
    // same limit are identical. A local copy keeps the per-node test to one
    // compare against a member that nothing else writes.
    uint64_t node_limit_ = 0;

    // The same limit when helpers search too (0 otherwise, and always 0 for
    // a helper): it applies to the nodes of every thread together, which
    // the main thread adds up in poll_stop(), every 2048 of its own nodes.
    // A search with helpers is not reproducible anyway -- the threads' timing
    // decides what each finds in the shared table -- so it stops within a
    // few thousand nodes per thread of the limit rather than exactly on it.
    uint64_t shared_node_limit_ = 0;

    // The node count, nodes plus quiescence nodes, as this worker last
    // published it (nodes_published(), above): stored by poll_stop() every
    // 2048 nodes and by help() when it ends, zeroed by the pool as a
    // helper starts (Search::start_helpers()), read by the main thread for
    // its totals. A relaxed atomic -- its own load and store, which on
    // x86-64 are plain moves -- because another thread reads it during the
    // search; the counters the search increments (stats_) stay plain.
    std::atomic<uint64_t> nodes_published_{0};

    // The tablebase hits (stats_.tbhits), published with the node count, at
    // the same moments, for the "tbhits" the main thread prints.
    std::atomic<uint64_t> tbhits_published_{0};

    // This search's evaluation context: the caches, of pawn structures and of
    // the kings' pawn terms, that every evaluate() call reads and fills (see
    // EvalContext in eval.h). Used only by the thread that runs the search;
    // the UCI thread's debug commands evaluate with a context of their own
    // (uci.h), so the caches are never shared between threads. Never cleared,
    // not even by "ucinewgame": an entry is used only when its full key
    // matches, and what the terms under a key add up to never changes while
    // the engine runs.
    EvalContext eval_ctx_;

    // Best move at the root (ply 0), updated directly inside negamax() whenever
    // a new best move is found at the root node. We never do TT early returns
    // at ply 0, so this is always set from the actual move loop. This is the
    // authoritative source for bestmove -- always legal in the current position.
    // Reset to MOVE_NONE at the start of each iteration.
    Move root_best_move_ = MOVE_NONE;

    // What an interrupted iteration proved, for go() to keep when the search
    // stops inside it: root_first_ is the first root move whose search the
    // iteration completed -- normally the previous iteration's best, which
    // the move picker hands out first -- and root_raised_ the last root move
    // after it that beat alpha. A move that beat alpha after the previous
    // best was searched at the same depth is better than it at that depth,
    // even if the iteration never finishes. Both reset at the start of each
    // iteration and when the aspiration window fails low, since the search
    // again may then start from another move, and one that beats its lowered
    // alpha is not shown better than the previous best, which failed below
    // the old one. After a fail-high they carry over: alpha stays where it
    // was, so what beat it still did -- until the search that follows finds
    // root_raised_ itself below alpha, as an unstable search can: negamax()
    // then clears it, since that search no longer shows it better.
    Move root_first_  = MOVE_NONE;
    Move root_raised_ = MOVE_NONE;

    // root_raised_'s score and line when it beat alpha, for go()'s output
    // when it plays that move: the interrupted iteration's info line shows
    // them, the score as a lower bound for the position at that depth. The
    // line is a copy of pv_table_[0], which the aspiration window's next
    // search clears as it starts. Set with root_raised_; read only when go()
    // plays it.
    Score root_raised_score_       = 0;
    Move  root_raised_pv_[MAX_PLY] = {};
    int   root_raised_pv_length_   = 0;

    // What this worker's search would play if it ended now: the move of its
    // last completed iteration, with that iteration's score, depth and
    // line -- or, once an interrupted iteration has proved another move
    // better (root_raised_, as go() plays it), that move, with its score
    // there as a lower bound and its line. Every thread keeps one, written
    // by its own search (record_iteration(), record_interrupted()) and read
    // by the main thread once the helpers are idle, for the vote that
    // chooses the move (Search::vote()). Empty (depth 0) until an
    // iteration completes; reset at the start of every search.
    struct RootOpinion {
        Move  move        = MOVE_NONE;
        Score score       = 0;
        int   depth       = 0;
        bool  lower_bound = false;
        Move  pv[MAX_PLY] = {};
        int   pv_length   = 0;
    };
    RootOpinion opinion_;

    // Killer moves: up to two quiet moves per ply that caused a beta cutoff.
    // They are likely to be good in sibling nodes at the same ply, so we
    // search them before other quiet moves.
    // Indexed by [ply][slot] where slot is 0 (most recent) or 1 (older).
    // Reset at the start of each search -- killers from previous positions
    // are irrelevant and can mislead move ordering.
    Move killers_[MAX_PLY][2] = {};

    // History heuristic table (two-sided): a quiet that causes a beta cutoff
    // receives a bonus, and every quiet searched before it at that node
    // receives the symmetric malus. Both updates use the gravity form
    // (entry += delta - entry * delta / HISTORY_MAX), which pulls entries
    // toward the +/-HISTORY_MAX asymptote and decays stale values instead of
    // saturating them into indistinguishable clamps. The move picker orders
    // the quiet moves by it (plus the continuation history below), reading
    // the side to move's [from][to] table, and late move reductions adjust
    // by the same sum.
    //
    // Halved at the start of each search, not cleared: what the game's
    // earlier searches learned about a move still orders the next search,
    // at half its weight, and fades out over the following ones unless
    // their own cutoffs renew it. Cleared per game, in new_game(). In
    // self-play the halving scored better than a clear per search, which
    // threw that away; a table kept whole for the game scored worse.
    static constexpr int HISTORY_MAX = 50000;  // Bound of every entry
    int history_[2][64][64] = {};              // [color][from][to]

    // The step of a cutoff's history updates -- delta in the gravity form,
    // the bonus and the malus alike, in the butterfly and the continuation
    // history: HISTORY_BONUS_SCALE times depth^2, up to HISTORY_BONUS_MAX.
    // A step of depth^2 alone (16 at depth 4, against a bound of 50,000)
    // left the entries too small for what reads them as amounts: late move
    // reductions adjust by one ply per LMR_HISTORY_DIVISOR (1,063) of
    // history. The cap, a little under a quarter of the bound, is reached
    // at depth 26.
    static FACON_TUNABLE int HISTORY_BONUS_SCALE = 18;
    static FACON_TUNABLE int HISTORY_BONUS_MAX   = 11885;

    // Countermove table: for each (piece, to_square) of the previous move
    // played, remembers the quiet move that refuted it (caused a beta cutoff)
    // most recently. The move picker tries it right after the killers,
    // before the other quiet moves.
    //
    // Indexed by [piece][to_square]. The Piece enum uses values 0..14 with
    // gaps (1..6 for WPAWN..WKING, 9..14 for BPAWN..BKING, 0 for NO_PIECE),
    // so we size the first dimension to 15 to accommodate the maximum value.
    // Color is part of the index so refutations to white's pawn-to-e4 are
    // kept separate from refutations to black's pawn-to-e4 -- they are
    // different positions with different responses.
    //
    // Total size: 15 * 64 * 4 bytes = 3840 bytes. Negligible.
    // Reset at the start of each search alongside killers_.
    Move countermoves_[15][64] = {};

    // Continuation history (1-ply): history conditioned on the opponent's
    // previous move. Indexed [prev_piece][prev_to][piece][to] -- where the
    // butterfly table asks "how good has from->to been in general", this
    // one asks "how good has this piece-to-this-square been as a reply to
    // that move". It is the generalization of the countermove above: that
    // remembers one refutation per opponent move, this learns the whole
    // distribution. Two-sided gravity updates, same delta and asymptote as
    // the butterfly (see the cutoff update in negamax); added 1:1 to the
    // butterfly in the move picker's quiet-move score and in the history
    // late move reductions adjust by. First dimension sized 15 for the same
    // reason as countermoves_ (Piece enum gaps).
    // ~3.5 MB -- the main reason the worker lives on the heap (see the
    // class comment).
    //
    // Reset per GAME (new_game(), called from ucinewgame), not per search:
    // clearing 3.5 MB on every "go" would cost ~0.5 ms per move, and the
    // signal learned earlier in the game is exactly what later moves want.
    // The butterfly is also cleared per game, and halved per search (see
    // history_ above).
    int conthist_[15][64][15][64] = {};  // [prev_piece][prev_to][piece][to]

    // Correction history: how far the static evaluation has missed what the
    // search finds, learned per class of position, and added back to the
    // evaluation the search uses (correction(), eval_in_use()). A raw
    // evaluation that misjudges, say, a pawn structure misjudges it in every
    // position of the game that has it; the search finds out, node after
    // node, and the pawn table's entry for that structure learns the miss,
    // so the next position with the structure is evaluated closer to what
    // its search will find. update_correction() trains the entries of a node
    // on its result, at the nodes negamax() picks.
    //
    // Seven tables. Five are keyed by the board's keys over classes of
    // pieces (board.h) -- pawn_hash, minor_hash, major_hash and each color's
    // nonpawn_hash -- through the key's top CORRECTION_INDEX_BITS bits, and
    // by the side to move: the same arrangement can be misjudged one way for
    // the side to move and another for its opponent. Two are keyed by a move
    // that led to the node -- the piece that moved and its destination --
    // the move just played and the one before it: what a move tends to
    // leave behind that the evaluation does not see (a threat, a weakness).
    // They are sized 15 by piece for the same reason as countermoves_.
    // Entries are int16 and have no unit of their own: their sum divided by
    // CORRECTION_SCALE is the correction in centipawns. Reset per game, as
    // conthist_: what was learned in a game holds for the rest of it.
    //
    // The five position tables, about 320 KB, are shared by every thread of
    // the pool (CorrectionTables, below, in a block Search allocates): how the
    // evaluation misjudges a class of position is the same for every
    // thread, and each thread's results train the one copy all of them
    // read. Their entries are read and written as relaxed atomics (plain
    // 16-bit moves on x86-64), like the TT's words: several threads may
    // update an entry at once, and of two updates at the same moment one may
    // be lost, a small loss for a statistic. Search::new_game() clears them.
    // The two move tables, about 4 KB, stay each worker's: they follow the
    // line a thread is searching. new_game() clears them.
    //
    // The values below are the ones the prototype was measured with.
    //
    // A position table holds 16,384 entries per side to move (32 KB),
    // indexed by a key's top 14 bits.
    static constexpr int CORRECTION_INDEX_BITS = 14;
    static constexpr int CORRECTION_SIZE       = 1 << CORRECTION_INDEX_BITS;
    // An entry stays within +/-1024 (the gravity update's bound): over
    // CORRECTION_SCALE, at most 78 centipawns from one table.
    static constexpr int CORRECTION_LIMIT      = 1024;
    // The entries' sum divided by this is the correction in centipawns.
    static FACON_TUNABLE int CORRECTION_SCALE      = 13;
    // Training: a node's miss counts up to 241 centipawns, nearly two and a
    // half pawns -- beyond that it is more likely tactics than a misjudged
    // arrangement. The step, in entry units, is the miss times depth / 6 --
    // it grows with the depth, since a deeper result says more -- and at
    // most about a quarter of an entry's range, so that no single result
    // swings a table.
    static FACON_TUNABLE int CORRECTION_RESIDUAL_MAX  = 241;
    static FACON_TUNABLE int CORRECTION_DEPTH_DIVISOR = 6;
    static FACON_TUNABLE int CORRECTION_STEP_MAX      = 264;

    // The five position tables, shared by the pool's threads.
    struct CorrectionTables {
        // [side to move][index]: indexed by pawn_hash, minor_hash, major_hash.
        int16_t pawn[2][CORRECTION_SIZE]  = {};
        int16_t minor[2][CORRECTION_SIZE] = {};
        int16_t major[2][CORRECTION_SIZE] = {};
        // [color][side to move][index]: indexed by that color's nonpawn_hash.
        int16_t nonpawn[2][2][CORRECTION_SIZE] = {};
    };
    // The pool's tables (Search::correction_tables_), the same for every
    // worker of the pool.
    CorrectionTables& corr_;
    // [0 the move just played, 1 the one before][piece][destination]: this
    // worker's own.
    int16_t corr_move_[2][15][64] = {};

    // The entry of a key in a position table, and the gravity update of one
    // entry (search.cpp): a relaxed atomic load and store, since a shared
    // entry may be read and written by several threads.
    static int  correction_index(uint64_t key);
    static void correction_gravity(int16_t& entry, int step);

    // The move that led to each negamax() node, as the move tables index
    // it: the piece that moved (on its destination, as the board shows it
    // after the move) and that destination; -1 for the destination at the
    // root and after a null move, which have no such move. Set on entry to
    // negamax(); correction() and update_correction() read the node's ply
    // and the ply before it.
    int corr_prev_piece_[MAX_PLY] = {};
    int corr_prev_to_[MAX_PLY] = {};

    // Static-eval stack, one slot per ply: eval_stack_[ply] holds the
    // node's static evaluation (EVAL_NONE while in check). Read two plies
    // up to derive the `improving` flag -- whether our position has been
    // getting better since our previous move -- which modulates RFP,
    // move-level futility, LMP and LMR (see the pipeline in negamax).
    Score eval_stack_[MAX_PLY] = {};

    // Singular-verification exclusion, one slot per ply: when non-null at
    // a ply, negamax is re-searching that node with this move excluded
    // (see SINGULAR EXTENSIONS in search.cpp). Set and cleared in a tight
    // pair around the verification call; zeroed with the worker
    // (MOVE_NONE is 0), so it needs no per-search reset.
    Move excluded_[MAX_PLY] = {};

    // Triangular PV array: stores the principal variation at each ply.
    // pv_table_[ply] holds the PV line from that ply to the end of the search.
    // pv_length_[ply] is the number of valid moves in that line.
    // The table is triangular because the line at ply N can be at most
    // (MAX_PLY - N) moves long -- deeper plies have shorter remaining lines.
    Move pv_table_[MAX_PLY][MAX_PLY] = {};
    int  pv_length_[MAX_PLY] = {};

    // -------------------------------------------------------------------------
    // NULL MOVE PRUNING PARAMETERS
    // -------------------------------------------------------------------------

    // Minimum remaining depth to attempt a null move.
    static FACON_TUNABLE int NMP_MIN_DEPTH = 2;

    // The null move's reduction R, in plies beyond the move itself: the null
    // search runs at std::max(0, depth - 1 - R), with
    //   R = NMP_REDUCTION + depth / NMP_DEPTH_DIVISOR
    //     + min(NMP_EVAL_REDUCTION_MAX,
    //           (static_eval - beta) / NMP_EVAL_DIVISOR).
    // It grows with the depth -- a deep node's null search stays deep enough
    // to trust with a larger reduction -- and with the static evaluation's
    // margin over beta, one ply per NMP_EVAL_DIVISOR centipawns up to
    // NMP_EVAL_REDUCTION_MAX: the further the evaluation stands above beta,
    // the less a shallower search risks. The null move runs only with the
    // static evaluation at or above beta, so that term is never negative.
    // The std::max(0, ...) floor is required: without it a node at shallow
    // depth would pass a negative depth, causing infinite recursion since a
    // negative depth does not enter quiescence (only exactly 0 does).
    static FACON_TUNABLE int NMP_REDUCTION          = 3;
    static FACON_TUNABLE int NMP_DEPTH_DIVISOR      = 4;
    static FACON_TUNABLE int NMP_EVAL_DIVISOR       = 205;
    static FACON_TUNABLE int NMP_EVAL_REDUCTION_MAX = 3;

    // Depth at which TM extensions apply their full factor.
    // The quadratic scaling in go() gives near-zero effect at low depths
    // and the full factor at EXTENSION_FULL_DEPTH. Set to 15 so that
    // PV changes at depth 10+ have meaningful impact. The progressive
    // easy-move reduction counterbalances by returning time when the
    // position is stable.
    static constexpr int EXTENSION_FULL_DEPTH = 15;

    // -------------------------------------------------------------------------
    // LATE MOVE REDUCTIONS (LMR) PARAMETERS
    // -------------------------------------------------------------------------
    // A late quiet move -- at a node in check too -- is searched first at a
    // reduced depth with the zero window, and again only if it beats alpha
    // (search.cpp). The reduction starts from LMR_table (LMR_BASE and
    // LMR_DIVISOR, public above) and is adjusted, in plies, by what the node
    // and the move say:
    //   - LMR_PV_ADJ less at a PV node, where the exact score matters;
    //   - LMR_CUT_NODE_ADJ more at an expected cut node, where one of the
    //     first moves was expected to fail high and a late one matters less;
    //   - LMR_NOT_IMPROVING_ADJ more when the position is not improving, as
    //     a node in check, which has no static evaluation, never is;
    //   - LMR_KILLER_ADJ less for the killers and the countermove, moves that
    //     have refuted something before;
    //   - LMR_CHECK_ADJ less for a move that gives check;
    //   - less by the move's history (butterfly plus continuation), more
    //     when it is negative: one ply per LMR_HISTORY_DIVISOR,
    //     LMR_HISTORY_MAX_ADJ at most either way. On game positions searched
    //     to depth 12 it acts on more than half of the moves LMR sees -- 25%
    //     have a history below -1000, 32% above +1000 -- and their reduced
    //     searches beat alpha 1.0% of the time below -1000, 1.2% in between
    //     and 3.9% above +1000. With history steps of depth squared (before
    //     HISTORY_BONUS_SCALE) nine in ten stayed within +/-1000, and the
    //     adjustment hardly acted.
    // A move whose reduction comes to 0 or less is not reduced.

    // Minimum remaining depth to attempt LMR. At depth 2 the reduced search
    // cannot go below one ply (search.cpp), the full depth there: what LMR
    // changes at that depth is the child's node type -- a cut node, as for
    // any reduced search -- and the search again one ply deeper of a move
    // that beat the best score by far (below).
    static FACON_TUNABLE int LMR_MIN_DEPTH = 2;

    // Legal moves searched before LMR applies, never reduced: the first one
    // at a non-PV node, the first two at a PV node.
    static FACON_TUNABLE int LMR_MIN_MOVES    = 1;
    static FACON_TUNABLE int LMR_MIN_MOVES_PV = 2;

    // The adjustments (see above). LMR_CHECK_ADJ is 0: the SPSA tune took
    // it to the bottom of its range, and a quiet move that gives check is
    // reduced like any other.
    static FACON_TUNABLE int LMR_PV_ADJ            = 1;
    static FACON_TUNABLE int LMR_CUT_NODE_ADJ      = 2;
    static FACON_TUNABLE int LMR_NOT_IMPROVING_ADJ = 1;
    static FACON_TUNABLE int LMR_KILLER_ADJ        = 1;
    static FACON_TUNABLE int LMR_CHECK_ADJ         = 0;
    static FACON_TUNABLE int LMR_HISTORY_DIVISOR   = 1063;
    static FACON_TUNABLE int LMR_HISTORY_MAX_ADJ   = 1;

    // The search again of a reduced move that beat alpha: normally at full
    // depth; one ply deeper when its reduced score beat the best score so
    // far at the node by more than LMR_DEEPER_MARGIN plus
    // LMR_DEEPER_MARGIN_PER_PLY per ply of full depth (a move that strong
    // gets a closer look); one ply shallower when it beat it by less than
    // LMR_SHALLOWER_MARGIN_PER_PLY per ply (a move barely better is
    // unlikely to need all of it). When one ply shallower is no deeper than
    // the reduced search, the reduced score stands.
    static FACON_TUNABLE int LMR_DEEPER_MARGIN            = 28;
    static FACON_TUNABLE int LMR_DEEPER_MARGIN_PER_PLY    = 2;
    static FACON_TUNABLE int LMR_SHALLOWER_MARGIN_PER_PLY = 1;

    // Easy move reduction factor per iteration. When a position qualifies as
    // easy (PV and score stable for >= 5 iterations at depth >= 10), each
    // subsequent stable iteration multiplies the soft limit by this factor.
    // The effect is progressive: 0.95^5 = 0.77, 0.95^10 = 0.60. If the PV
    // changes or score drops significantly, the cumulative reduction is
    // reversed via cancel_easy_move(easy_cumulative_).
    static constexpr double EASY_REDUCE_FACTOR = 0.95;

    // -------------------------------------------------------------------------
    // FUTILITY PRUNING PARAMETERS
    // -------------------------------------------------------------------------

    // Reverse futility pruning (RFP): at the node level, if static_eval minus
    // a margin already exceeds beta, skip the entire node -- never a PV node.
    // Maximum depth for RFP.
    static FACON_TUNABLE int RFP_MAX_DEPTH = 4;

    // Margin per depth level for reverse futility pruning (centipawns).
    // At depth d, prune if eval - RFP_MARGIN * d >= beta.
    static FACON_TUNABLE int RFP_MARGIN = 83;

    // Move-level futility pruning: skip quiet moves when static_eval plus a
    // margin is still at or below alpha -- never a move that gives check.
    // Maximum depth for move-level futility.
    static FACON_TUNABLE int FUTILITY_MAX_DEPTH = 10;

    // The margin of move-level futility pruning (centipawns): a base plus
    // FUTILITY_MARGIN per ply. At depth d, skip quiet moves if
    // eval + FUTILITY_MARGIN_BASE + FUTILITY_MARGIN * d <= alpha (the
    // margin grows by FUT_IMPROVING_BONUS when improving, below).
    static FACON_TUNABLE int FUTILITY_MARGIN_BASE = 47;
    static FACON_TUNABLE int FUTILITY_MARGIN      = 52;

    // Improving modulation (see the eval pipeline in search.cpp).
    // RFP prunes MORE when improving -- above beta and rising, trust the
    // fail-high: its margin shrinks by RFP_IMPROVING_BONUS. Move-level
    // futility prunes LESS when improving -- below alpha but rising, quiet
    // moves may keep recovering: its margin grows by FUT_IMPROVING_BONUS.
    static FACON_TUNABLE int RFP_IMPROVING_BONUS = 64;
    static FACON_TUNABLE int FUT_IMPROVING_BONUS = 63;

    // Singular extensions: the verification fires only at
    // depth >= SE_MIN_DEPTH, with a TT entry searched to at least
    // depth - 3 and a non-UPPER bound. The verification window sits
    // SE_MARGIN * depth below the TT score.
    static FACON_TUNABLE int SE_MIN_DEPTH = 8;
    static FACON_TUNABLE int SE_MARGIN    = 3;

    // The verification is searched at (depth - 1) / 2 (search.cpp), which
    // must leave it at least one ply. At depth 0 negamax() hands the node to
    // quiescence, which knows nothing of the excluded move: the node would
    // be "verified" with the very move in question among those it tries.
    // The shallowest verification is that of a node at SE_MIN_DEPTH. In
    // the tune build, where it is not a constant, its option's range keeps
    // it there (tune_params(), search.cpp).
#ifndef FACON_TUNE
    static_assert((SE_MIN_DEPTH - 1) / 2 >= 1,
                  "the singular verification must keep at least one ply of"
                  " search: quiescence ignores the excluded move");
#endif

    // ProbCut: at non-PV nodes of depth >= PC_MIN_DEPTH, a SEE-safe capture
    // whose (depth - PC_REDUCTION) search reaches beta + PC_MARGIN triggers
    // an immediate cutoff. The eval gate skips the attempt unless static_eval
    // is within PC_EVAL_GATE of beta or above.
    static FACON_TUNABLE int PC_MIN_DEPTH = 6;
    static FACON_TUNABLE int PC_REDUCTION = 5;
    static FACON_TUNABLE int PC_MARGIN    = 175;
    static FACON_TUNABLE int PC_EVAL_GATE = 101;
    // The reduced search keeps at least one ply: negamax() takes no
    // negative depth (it enters quiescence only at exactly 0, and a
    // negative depth would recurse without end). In the tune build, where
    // the two are not constants, tune_apply() keeps PC_MIN_DEPTH above
    // PC_REDUCTION whatever their options say (search.cpp).
#ifndef FACON_TUNE
    static_assert(PC_MIN_DEPTH > PC_REDUCTION,
                  "ProbCut's reduced search needs a depth of at least 1");
#endif

    // -------------------------------------------------------------------------
    // INTERNAL ITERATIVE REDUCTIONS (IIR)
    // -------------------------------------------------------------------------
    // When a node has no TT move -- no TT entry, or one without a move it
    // can play -- move ordering at this node is less reliable. Rather than
    // searching at full depth with a poor first move, reduce the depth by 1
    // and let a shallower search produce a better ordering signal that
    // propagates back via the TT.
    // Applied at PV nodes and at expected cut nodes (cut_node), where the
    // first move counts most -- a PV node gives it the open window, a cut
    // node expects it to fail high -- and not at expected all nodes, which
    // search every move anyway.

    // Minimum depth for IIR. Below this, the savings from reducing are
    // negligible and the loss of accuracy is not worth it.
    static FACON_TUNABLE int IIR_MIN_DEPTH = 3;

    // -------------------------------------------------------------------------
    // RAZORING
    // -------------------------------------------------------------------------
    // At very shallow depths, if static_eval is so far below alpha that even
    // a generous margin does not bring it close, drop directly into quiescence
    // instead of doing a full search. This is the dual of RFP: RFP prunes
    // when we are clearly above beta, razoring prunes when we are clearly
    // below alpha. Applied only at non-PV nodes.

    // Maximum depth for razoring. Standard value used by HCE engines.
    static FACON_TUNABLE int RAZOR_MAX_DEPTH = 2;

    // Margin per depth level for razoring (centipawns). At depth d, razor
    // is considered if static_eval + RAZOR_MARGIN * d < alpha. Then a
    // quiescence verification is run; if it confirms eval is well below
    // alpha, we return the qsearch score and skip the full search.
    static FACON_TUNABLE int RAZOR_MARGIN = 241;

    // -------------------------------------------------------------------------
    // LATE MOVE PRUNING (LMP)
    // -------------------------------------------------------------------------
    // After searching enough quiet moves at shallow depth in non-PV nodes,
    // the remaining quiets are unlikely to produce a beta cutoff that the
    // earlier ones missed. Skip them entirely. This is the dual of LMR --
    // LMR reduces depth, LMP cuts the move out of the search.
    //
    // The threshold per depth is taken from a precomputed table indexed by
    // depth (0..LMP_MAX_DEPTH). At depth d, once LMP_TABLE[d] legal moves
    // have been searched (two thirds of that when the position is not
    // improving), every later quiet move is pruned, and the move picker is
    // told to stop producing them. Captures, promotions, killers, and check
    // evasions are exempt, and so are the quiet moves that give check at
    // depth LMP_SPARE_CHECKS_MAX_DEPTH or less.
    //
    // LMP_MAX_DEPTH is declared in the public section (above) so LMP_TABLE
    // in search.cpp can size and index by it from the global scope.

    // Up to this depth LMP spares the quiet moves that give check; deeper it
    // prunes them like any other quiet move. A spared check leads to a node
    // in check, which is extended and searches every move, so sparing
    // checks costs nodes, the more the deeper the node; and most of the
    // mates that pruning checks hides are at depth 1.
    static FACON_TUNABLE int LMP_SPARE_CHECKS_MAX_DEPTH = 1;

    // -------------------------------------------------------------------------
    // ASPIRATION WINDOW PARAMETERS
    // -------------------------------------------------------------------------

    // Initial half-width of the aspiration window around the previous score.
    // 25 cp, half the common starting value the tune began from: a narrower
    // window saves more nodes when it holds, at the cost of more searches
    // again when it fails.
    static FACON_TUNABLE int ASP_WINDOW = 25;  // centipawns

    // -------------------------------------------------------------------------
    // VERBOSITY / OBSERVABILITY
    // -------------------------------------------------------------------------
    // This block and the time-management tracking after it (stable_iters_,
    // easy_cumulative_, mate_reduction_applied_) serve the worker that drives
    // the search: it alone prints UCI output and adjusts the time manager.

    // Heartbeat interval in milliseconds. If no output has been emitted for
    // this long, a status line is printed to stdout. Only relevant at very
    // long time controls (VVLTC) where a single iteration can run for many
    // minutes -- allows distinguishing a live deep search from a crash.
    static constexpr int64_t HEARTBEAT_INTERVAL_MS = 300000;  // 5 minutes

    // Timestamp of the last VISIBLE output. The heartbeat fires when
    // (now - last_heartbeat_ms_) >= HEARTBEAT_INTERVAL_MS, and exists to
    // prevent long silent stretches in the operator's log. Updated by:
    //   - end-of-iteration UCI info lines (go())
    //   - the heartbeat itself (negamax())
    //   - new-best info strings (negamax()) -- these appear as text lines
    //     in the GUI log, so they constitute visible activity that resets
    //     the silence counter.
    // NOT updated by currmove lines -- GUIs consume currmove internally
    // to update a dedicated panel, but it never appears in the text log.
    // The operator sees nothing from currmove, so it cannot be treated as
    // a sign of activity from their perspective.
    int64_t last_heartbeat_ms_ = 0;

    // Depth of the iteration currently in progress. Set by begin_iteration(),
    // at the top of each iteration of go() and of help(). The main thread's
    // heartbeat, currmove and new-best lines print it, so the operator knows
    // which depth is being searched, and it is the depth of the opinion an
    // interrupted iteration leaves (record_interrupted()).
    int current_depth_ = 0;

    // Number of moves the search has at the root: its legal moves, or those
    // the tablebases' ranking kept (go()). Set at the top of each iteration
    // of go(). The "new best" info string prints it after the move's own
    // place among the moves searched, as "move N/total".
    int root_move_count_ = 0;

    // Best move from the previous completed iteration of iterative deepening.
    // Used by negamax() at ply 0 to suppress the "new best" info string when
    // the same move is re-confirmed at a new depth (alpha resets to -INFINITY
    // each iteration, so the first alpha-raise would fire every depth without
    // this guard). Set at the end of each completed iteration in go().
    Move prev_best_move_ = MOVE_NONE;

    // MultiPV (go(), search.cpp): with more than one line the main thread
    // searches them one after another in every iteration. The first is the
    // search of a single line, untouched; the k-th searches the root without
    // the moves of the k-1 lines before it in that iteration, so its best
    // is the best of the moves left. A line is one root move, its score --
    // exact, at the iteration's depth --, the seldepth its search reached
    // and its principal variation. lines_ holds the iteration's, prev_lines_
    // the last completed iteration's (prev_line_count_ of them, 0 before the
    // first): each line's aspiration window is centered on its score there,
    // and a line after the first tries its move there first at the root
    // (root_hint_). The two vectors are sized as the search begins, only
    // when it reports more than one line; a single line leaves them empty,
    // and the search as it was.
    struct RootLine {
        Move  move      = MOVE_NONE;
        Score score     = 0;
        int   seldepth  = 0;
        int   pv_length = 0;
        Move  pv[MAX_PLY] = {};
    };
    std::vector<RootLine> lines_;
    std::vector<RootLine> prev_lines_;
    int prev_line_count_ = 0;

    // The line being searched, from 0: 0 for the first -- and always 0 for a
    // single line and for the helpers --, k for the (k+1)-th. negamax()
    // reads it at the root: a later line skips the root moves the lines
    // before it took (root_line_taken()), tries root_hint_ first, stores no
    // root entry in the TT and trains no correction there -- its result is
    // the best of some of the moves, not the position's value --, does not
    // reduce the root (IIR) for want of a TT move, and prints no "new best"
    // line; aspiration_search() prints no window lines for it.
    int  multipv_line_ = 0;
    Move root_hint_    = MOVE_NONE;

    // Whether root move m belongs to one of the lines before the one being
    // searched (lines_[0] to lines_[multipv_line_ - 1]): its search leaves
    // it out. Never true for the first line.
    bool root_line_taken(Move m) const;

    // Counter for consecutive completed iterations where both the PV move
    // and score have been stable (same move, score change < 5cp).
    // When this reaches >= 5 at depth >= 10, go() applies progressive
    // easy-move reductions (x0.95 per stable iteration). Resets to 0
    // whenever the PV or score changes meaningfully.
    int stable_iters_ = 0;

    // Cumulative easy-move reduction factor. Starts at 1.0 (no reduction).
    // Each stable iteration multiplies by EASY_REDUCE_FACTOR (0.95).
    // When a PV change or score drop triggers cancel_easy_move(), the
    // soft limit is divided by this factor to restore the original value,
    // then easy_cumulative_ resets to 1.0 and stable_iters_ to 0.
    double easy_cumulative_ = 1.0;

    // Set to true when the "mate found" TM reduction has been applied this move.
    // Without this guard, is_mate_score(last_score) is true on every subsequent
    // iteration after a mate is first found, applying x0.05 repeatedly and
    // collapsing the soft limit exponentially (x0.05^N).
    bool mate_reduction_applied_ = false;

    // -------------------------------------------------------------------------
    // THE EVALUATION IN USE
    // -------------------------------------------------------------------------

    // Bound of every evaluation in use: +/-EVAL_LIMIT, strictly below the
    // tablebase scores and the mates (SCORE_TB_WIN_MIN, types.h), so that
    // no evaluation can be taken for either.
    static constexpr Score EVAL_LIMIT = SCORE_TB_WIN_MIN - 1;

    // The evaluation the search uses, given the raw evaluation of the
    // position (evaluate(), or the copy a TT entry keeps) plus its
    // correction (correction(), below; the evaluation at the ply limit has
    // none): that sum clamped to +/-EVAL_LIMIT. Every static evaluation the
    // search reads comes through here, so a change to what the search makes
    // of the evaluation is made once, here. The TT keeps the raw value, and
    // the correction and the clamp apply on every read. The half-move clock
    // plays no part: the search applies the 50-move rule itself, scoring a
    // node at the limit as a draw.
    Score eval_in_use(Score raw) const;

    // -------------------------------------------------------------------------
    // CORRECTION HISTORY
    // -------------------------------------------------------------------------

    // The correction of this position's raw evaluation, in centipawns: the
    // sum of its entries in the correction tables (see CorrectionTables and
    // corr_move_) divided by CORRECTION_SCALE. with_moves adds the two
    // tables keyed by the moves that led to the node -- negamax() knows them
    // (corr_prev_piece_, corr_prev_to_); quiescence() reads the five
    // position tables alone.
    int correction(const Board& board, int ply, bool with_moves) const;

    // Trains the tables of this negamax() node on its result: pushes each of
    // its entries (all seven, as correction(..., true) reads them) in the
    // direction of residual -- the node's score minus its corrected
    // evaluation -- by a step of residual * depth /
    // CORRECTION_DEPTH_DIVISOR (residual and step both clamped), in the
    // gravity form of the history tables: an entry stays within
    // +/-CORRECTION_LIMIT, and older evidence fades as new arrives.
    // negamax() decides which results train (see its two calls).
    void update_correction(const Board& board, int ply, int residual,
                           int depth);

    // -------------------------------------------------------------------------
    // ITERATIVE DEEPENING -- the parts go() and help() share
    // -------------------------------------------------------------------------

    // The per-search reset, at the start of go(), help() and
    // quiescence_value(): the node counters and the published count, the
    // abort flag, the heartbeat's timestamp, the iteration depth and root
    // move count, the time-management tracking, the killers and countermoves
    // (cleared) and the butterfly history (halved, see history_). The node
    // limits are each search's own business.
    void reset_search_state();

    // The per-iteration reset, at the top of each iteration: seldepth,
    // root_best_move_, root_first_, root_raised_, current_depth_ and the
    // lengths of the principal variations.
    void begin_iteration(int depth);

    // opinion_'s updates: a completed iteration's move, score and depth,
    // with the root's line (pv_table_[0]) when it begins with that move;
    // and, when the search stops inside an iteration that proved another
    // move better, that move (root_raised_score_ and root_raised_pv_, at
    // the iteration's depth, as a lower bound).
    void record_iteration(Move move, Score score, int depth);
    void record_interrupted(Move move);

    // MultiPV (go()): lines_[k] from the search of line k just completed --
    // root_best_move_, its score, the seldepth reached and the root's line
    // (pv_table_[0], when it begins with that move; the move alone
    // otherwise). print_lines() prints lines_[0] to lines_[count - 1], the
    // iteration's at 'depth', as one block of info lines with "multipv".
    void save_line(int k, Score score);
    void print_lines(const Board& board, int count, int depth);

    // One iteration at the root: the search of 'depth' with the aspiration
    // window around 'previous', the last completed iteration's score --
    // from depth 4 on and unless that score is decisive, a mate or a
    // tablebase result; the full window otherwise. The window widens on the
    // failing side until the score falls inside it (search.cpp has the
    // details). Returns the score; meaningless if the search was aborted
    // (abort_search_). Counts the fail-highs in 'fail_highs', which the
    // main thread's time management reads. Only the main thread logs the
    // window's changes.
    Score aspiration_search(Board& board, int depth, Score previous,
                            int& fail_highs);

    // The check every 2048 nodes (negamax()) or quiescence nodes
    // (quiescence()): publishes this worker's node count (nodes_published_)
    // and tablebase hits (tbhits_published_) and says whether the search
    // must stop -- for the main thread, the time manager's hard limit or
    // "stop" (TM.should_stop()), or the shared node limit; for a helper,
    // the main thread's signal. A helper never reads the time manager,
    // which the main thread writes during the search (its limits, extended
    // or raised).
    bool poll_stop();

    // The node count the output shows: this worker's own, plus, for the
    // main thread, what its helpers last published (Search::helper_nodes()).
    // With one thread, the worker's own count, as before.
    uint64_t search_nodes() const;

    // The tablebase hits the output shows, counted the same way
    // (Search::helper_tbhits()).
    uint64_t search_tbhits() const;

    // The score the output shows for the search's score s: the tables'
    // verdict on the root (Search::tb_root_score()) when they ranked it and
    // s is not a mate -- a win, a draw or a loss is exact, whatever the
    // evaluation says on the way --, else s itself; table_shown() tells
    // which. The search itself -- the vote, the aspiration window, the time
    // manager -- keeps s.
    bool  table_shown(Score s) const;
    Score shown_score(Score s) const;

    // -------------------------------------------------------------------------
    // CORE SEARCH FUNCTIONS
    // -------------------------------------------------------------------------

    // Negamax alpha-beta search.
    // Returns the score from the perspective of the side to move.
    //   ply     = distance from the root (0 at root, increases with each move)
    //   depth   = remaining depth to search (decreases toward 0)
    //   in_check: whether the side to move is in check here (what
    //             board.in_check() returns), which the caller knows or tests
    //             once for the call: the move loop tests each child right
    //             after its legality test and hands the answer to every
    //             search of that child; after a null move it is false, and
    //             the singular verification passes the node's own
    //             (search.cpp).
    //   do_null = whether null move pruning is allowed at this node.
    //             Set to false for the node immediately after a null move to
    //             prevent two consecutive null moves (infinite loop / unsound pruning).
    //   prev_move: the move played by the opponent to reach this node (i.e.
    //             the most recent move on the board). Used by the countermove
    //             heuristic to find the move that refuted prev_move when this
    //             node was reached previously. MOVE_NONE at the root and
    //             after a null move (no real previous move).
    //   cut_node: whether the node is expected to fail high -- the classic
    //             node types of alpha-beta. A node searched with the open
    //             window is a PV node (false), the root included. A
    //             zero-window search of a move expects a cut node below a PV
    //             node or an expected all node, and an all node (false)
    //             below a cut node. A move searched at a reduced depth is
    //             expected to fail low, so its child is a cut node either
    //             way. Internal iterative reductions and late move
    //             reductions read it.
    Score negamax(Board& board, Score alpha, Score beta, int depth, int ply,
                  bool in_check, bool do_null = true,
                  Move prev_move = MOVE_NONE, bool cut_node = false);

    // Quiescence search: called at depth=0 to resolve tactical sequences.
    // Searches captures only until the position is "quiet".
    // Prevents the horizon effect (missing that a piece can be immediately recaptured).
    // Updates stats_.seldepth when it reaches a new maximum depth.
    // A position in check goes to quiescence_evasions() instead; in_check
    // says whether this one is, from the caller, as negamax()'s does.
    // Probes the TT and stores its results at depth 0; returns the best
    // score it found (fail-soft), not alpha or beta in its place.
    Score quiescence(Board& board, Score alpha, Score beta, int ply,
                     bool in_check);

    // Quiescence search for a side in check, called by quiescence(): no
    // stand pat, every legal evasion searched (quiet ones included), the TT
    // move first, and the mated score when there is none. A position
    // repeated in the line is a draw, as in negamax(). TT and fail-soft
    // returns as in quiescence().
    Score quiescence_evasions(Board& board, Score alpha, Score beta, int ply);

    // -------------------------------------------------------------------------
    // TRANSPOSITION TABLE
    // -------------------------------------------------------------------------
    // Stores a result in the TT (TT.store(), tt.h) and, in FACON_DEBUG
    // builds, counts in the profile what the store did. Every store of the
    // search goes through it.
    void tt_store(uint64_t key, Move move, Score score, Score eval, int depth,
                  BoundType bound, int ply);

    // -------------------------------------------------------------------------
    // MOVE ORDERING
    // -------------------------------------------------------------------------
    // The order itself comes from the move pickers (movepick.h), which read
    // the tables above. The search's part is to fill them at each beta
    // cutoff (see negamax).

    // Store a killer move for the given ply.
    // Does nothing if the move is already in slot 0.
    // Otherwise shifts slot 0 to slot 1 and stores the new move in slot 0.
    void store_killer(Move m, int ply);

};

// =============================================================================
// SEARCH -- the pool of search threads
// =============================================================================
// The engine's search as the rest of the program sees it. It owns the search
// threads -- as many as the "Threads" option says, THREADS_DEFAULT to
// THREADS_MAX -- and each thread's worker. Thread 0 is the main thread: it
// runs every search, the one the UCI layer starts with start() and the ones
// "bench" and "precision" run with search(), and it starts and stops the
// helpers, threads 1 and up, from inside that search (SearchWorker::go()).
// The UCI thread never searches: it hands the work to the pool and waits
// for it.
//
// Each thread has a job slot (PoolThread). The thread sleeps on the slot's
// condition variable until a job arrives, runs it, empties the slot and
// wakes whoever waits for it. The jobs are the main search, a helper's
// search, a part of the transposition table's clear, a new game's reset of
// the thread's own worker, and the end of the thread. A thread lives from
// set_threads() until the pool shrinks or the program ends, and between
// jobs it is idle: it takes no CPU.
//
// The UCI thread calls everything public, with no search running unless
// said otherwise: stop() and stop_and_wait() at any time, and
// clear_tt_if_pending() does nothing while a search runs.

// The "Threads" UCI option: its default and its largest value, which the
// option declares and the parser enforces (uci.cpp). 1024 is twice the 512
// threads of TCEC's CPU server; the pool itself has no other limit.
constexpr int THREADS_DEFAULT = 1;
constexpr int THREADS_MAX     = 1024;

// The "MultiPV" UCI option: how many lines the search reports, the best
// first (go(), search.cpp). Its default and its largest value, which the
// option declares and the parser enforces (uci.cpp): MAX_MOVES, more than
// any position has legal moves (218 at most). The lines a search reports
// are never more than its root's moves.
constexpr int MULTIPV_DEFAULT = 1;
constexpr int MULTIPV_MAX     = MAX_MOVES;

class Search {
public:
    // No threads yet: main() creates the main thread (set_threads()) once
    // the program runs, rather than during static initialization, and with
    // it the correction tables' block.
    Search() = default;

    // Ends the threads that are left (shutdown()).
    ~Search();

    // One pool, the global Searcher: its threads hold its address.
    Search(const Search&)            = delete;
    Search& operator=(const Search&) = delete;

    // Sets the number of threads, clamped to [1, THREADS_MAX]. Threads
    // beyond the new count end, with their workers; new threads start, each
    // creating its own worker, which begins empty, as after a new game. The
    // main thread and its worker are never replaced, so its tables keep
    // what the game has taught them. If the system refuses a new worker's
    // memory, the engine says so and exits, as for "Hash" (tt.cpp).
    void set_threads(int count);

    // The number of threads now.
    int threads() const { return int(threads_.size()); }

    // Prints the number of threads and the memory of their workers to
    // stderr, as TT.print_info() prints the table's: "setoption name
    // Threads" calls it.
    void print_info() const;

    // Ends every thread and frees its worker. main() calls it before it
    // returns; the destructor calls it for a program that ends otherwise
    // (std::exit() after a refused "Hash"). Every thread must be idle.
    void shutdown();

    // The search of "go": hands it to the main thread and returns at once.
    // The main thread searches with every thread of the pool, prints the
    // info lines and, when the search is over -- under "go infinite" only
    // once "stop" or "quit" has arrived, while pondering ("go ponder") only
    // once "ponderhit" or "stop" has -- bestmove. The limits come from TM,
    // which the caller has set. 'multipv' is the number of lines to report,
    // the "MultiPV" option (1 to MULTIPV_MAX); 'report_ponder' whether
    // bestmove names a move to ponder on, the "Ponder" option;
    // 'search_moves' the root moves it may play ("go searchmoves"), legal
    // moves of 'board', or none for every move.
    void start(const Board& board, int multipv, bool report_ponder,
               const MoveList& search_moves);

    // "stop": the search in progress must end (TM.stop), and a "go
    // infinite" or pondering search that already ended may print its
    // bestmove. Harmless with no search running: TM.reset() clears the
    // flag before the next.
    void stop();

    // "ponderhit": the opponent played the move the search ponders on. The
    // search goes on as any search, its limits counted from "go ponder"
    // (TM.pondering cleared, timeman.h), or, if it ended while pondering,
    // prints its bestmove now. Harmless without a pondering search.
    void ponderhit();

    // Stops the search start() began, if one is running, and returns once
    // it has printed its bestmove: the signal-then-join of every command
    // that cannot run during a search.
    void stop_and_wait();

    // A search on the main thread with 'threads' threads (at most the
    // pool's), returning its result when it ends: what "bench" and
    // "precision" run. It prints the info lines as start() does, but no
    // bestmove.
    SearchResult search(const Board& board, int threads);

    // Per-game reset: every worker's per-game tables (see
    // SearchWorker::new_game()), each worker cleared by its own thread, and
    // the correction tables the workers share. Called from ucinewgame and
    // bench.
    void new_game();

    // The transposition table's clear, if one is pending (a resize or
    // TT.request_clear(), tt.h): each thread zeroes a part of the table.
    // "isready" calls it, and so does every search before it begins.
    void clear_tt_if_pending();

    // Nodes searched by the last search, over every thread that took part.
    uint64_t total_nodes() const;

#ifdef FACON_DEBUG
    // The search profile summed over every worker, and the reset of every
    // worker's profile (see SearchProfile).
    SearchProfile profile() const;
    void reset_profile();

    // The pruning log of the main thread's worker, and the reset of every
    // worker's log (see PruneLog).
    PruneLog prune_log() const;
    void reset_prune_log();

    // A position's quiescence value, from the main thread's worker
    // (SearchWorker::quiescence_value()), on the calling thread: a single
    // quiescence search, nothing for the pool to share.
    Score quiescence_value(Board& board);
#endif

private:
    // The main thread's worker starts and stops the helpers from go(),
    // reads their node counts and their stop signal, and has the threads
    // vote for the move (vote()).
    friend class SearchWorker;

    // What a pool thread is asked to do. NONE is an empty slot: the thread
    // is idle, and waiting for it is over. CREATE is the slot of a thread
    // still creating its worker.
    enum class Job { NONE, CREATE, MAIN, HELP, CLEAR_TT, NEW_GAME, EXIT };

    // One search thread: the thread, its worker, and its job slot with the
    // mutex and condition variable that guard it. Allocated on its own and
    // never moved, so the thread can keep its address.
    struct PoolThread {
        std::thread                   handle;
        std::mutex                    mutex;
        std::condition_variable       cv;
        Job                           job = Job::NONE;
        std::unique_ptr<SearchWorker> worker;
    };

    // The body of every pool thread (search.cpp): creates the worker, then
    // runs the jobs it is given until EXIT.
    void thread_main(PoolThread* thread, int index);

    // Runs one job on thread 'index' (the thread's own).
    void run_job(PoolThread& thread, int index, Job job);

    // The MAIN job, on thread 0: the search of start() or search().
    void main_job();

    // Puts a job in an idle thread's slot and wakes the thread.
    static void dispatch(PoolThread& thread, Job job);

    // Waits until the thread's slot is empty: its job is done.
    static void wait_idle(PoolThread& thread);

    // From the main thread's search (SearchWorker::go()): starts the
    // helpers of the search in progress on root_, and stops them and waits
    // until they are idle again. Both do nothing without helpers.
    void start_helpers();
    void stop_helpers();

    // The node counts the helpers of the search in progress last
    // published, summed, and their tablebase hits. 0 without helpers.
    uint64_t helper_nodes() const;
    uint64_t helper_tbhits() const;

    // The vote that chooses the move when helpers searched too, called by
    // the main thread once they are idle (SearchWorker::go()). Every thread
    // of the search with an opinion (SearchWorker::opinion_) votes for its
    // move. A proven win decides alone -- a mate, or a win a tablebase
    // decided --: the highest score, so the shortest mate, then the nearest
    // tablebase win, then the deepest search. Otherwise the threads proven
    // lost -- mated, or lost by a tablebase -- stay out unless every thread
    // is -- then the longest defence decides --, and each other
    // thread gives its move (score - worst + VOTE_SCORE_OFFSET) * depth
    // votes, where 'worst' is the lowest score among them: a higher score
    // and a deeper search weigh more, and the thread with the lowest score
    // still weighs its offset per ply. The move with the most votes wins
    // (on a tie, the one of the lowest thread, the main thread first), and
    // the thread that reports it is the one of its voters that searched
    // deepest (then the highest score, then the lowest thread). Returns
    // that thread -- 0, the main thread, when no other thread completed an
    // iteration -- with the number of threads that voted for its move and
    // the number that voted at all.
    struct VoteResult {
        int thread     = 0;
        int supporters = 0;
        int voters     = 0;
    };
    VoteResult vote() const;

    // A thread's opinion, for the main thread's output of the vote.
    const SearchWorker::RootOpinion& opinion_of(int thread) const {
        return threads_[thread]->worker->opinion_;
    }

    // The vote's offset: a fifth of a pawn.
    static constexpr int VOTE_SCORE_OFFSET = 20;

    // The correction history's position tables, shared by every worker of
    // the pool (SearchWorker::CorrectionTables, reached through its corr_),
    // in a block of their own: correction_memory_ holds it, and
    // allocate_correction_tables() allocates it once, before the first
    // worker (set_threads()). Not a member of this object: there, among the
    // program's static data, the bench ran about 4% slower with one thread
    // on the developer's machine, and in a block of its own -- on huge
    // pages or not -- as fast as with the tables inside each worker.
    // Cleared by new_game(), with every thread idle. One copy for the whole
    // machine, 320 KB that every thread reads and writes: on a machine with
    // several memory nodes, one copy per node would keep each node's
    // updates on its own node, a question for when threads are bound to
    // memory nodes.
    SearchWorker::CorrectionTables*  correction_tables_ = nullptr;
    std::unique_ptr<unsigned char[]> correction_memory_;

    // Allocates the correction tables' block and zeroes the tables
    // (search.cpp); false if the system refuses the memory.
    bool allocate_correction_tables();

    // The threads, thread 0 first.
    std::vector<std::unique_ptr<PoolThread>> threads_;

    // The position of the search in progress, set by start() and search().
    // The main thread searches a copy of it, and each helper a copy of its
    // own, taken as it starts.
    Board root_;

    // How many threads take part in the search in progress: the pool's
    // count for start(), the caller's for search().
    int active_ = 1;

    // Whether the search in progress prints bestmove: start()'s does,
    // search()'s does not.
    bool report_bestmove_ = false;

    // The number of lines the search in progress reports: start()'s
    // argument, the "MultiPV" option; always 1 for search(), so the bench
    // and "precision" search the same tree whatever the option says. The
    // main thread reads it as its search begins (go()); with more than one
    // line the helpers still search one, and do not vote.
    int multipv_ = 1;

    // Whether the search in progress finds a move to ponder on for its
    // bestmove: start()'s argument, the "Ponder" option; never for
    // search(). The main thread reads it as its search ends (go()).
    bool report_ponder_ = false;

    // The root moves the search in progress may play ("go searchmoves",
    // uci.cpp): start()'s argument, none for every move; always none for
    // search(). Set before the search starts, then read by every thread
    // at the root (root_move_allowed()) and by the main thread as its
    // search begins (go()), for the root's moves and the tables' ranking.
    MoveList search_moves_;

    // The tablebase probes of the search in progress (syzygy.h; TABLEBASES
    // in negamax(), search.cpp), set by start() and search() and read by
    // every thread at every node. tb_cardinality_ is the most pieces a
    // position may have to be probed, 0 for no probes: for start() the
    // largest tables loaded or SyzygyProbeLimit, whichever is smaller --
    // set to 0 by the main thread, before the helpers start, when the
    // tables ranked the root by DTZ or not as a win (TABLEBASES AT THE ROOT
    // in go()) --, and always 0 for a mate search ("go mate"), which the
    // tables would hide mates from (start()); for search() always 0, so
    // the bench and "precision" search the same tree with tables or
    // without. tb_probe_depth_ is SyzygyProbeDepth: the least depth at
    // which a position with exactly tb_cardinality_ pieces is probed.
    int tb_cardinality_ = 0;
    int tb_probe_depth_ = 0;

    // The root's ranking by the tablebases for the search in progress
    // (Syzygy::rank_root(); TABLEBASES AT THE ROOT in go(), search.cpp):
    // written by the main thread as its search begins, before the helpers
    // start, then read by every thread at the root (root_move_allowed()) and
    // by the output. Cleared by start() and search(): not ranked for the
    // bench and "precision", nor for a root outside the tables.
    Syzygy::RootRanking tb_root_;

    // Whether the root's move m is searched. At a root the tables ranked,
    // one of tb_root_'s moves -- which they chose among the moves of
    // search_moves_ when it names any --; at any other, one of
    // search_moves_, or any move when it is empty.
    bool root_move_allowed(Move m) const;

    // Whether the search in progress uses the tables -- its tree probes
    // them, or they ranked its root --: its info lines give "tbhits".
    bool tb_in_use() const { return tb_cardinality_ > 0 || tb_root_.ranked; }

    // The tables' verdict on a root they ranked, as a score: SCORE_TB_WIN
    // for a win, -SCORE_TB_WIN for a loss, SCORE_DRAW for a draw -- and for
    // a cursed win or a blessed loss, which the 50-move rule draws.
    Score tb_root_score() const;

    // Whether a search start() began has not been waited for yet. Read and
    // written only by the UCI thread.
    bool searching_ = false;

    // The result of the last search, written by the main thread, read by
    // search() once the main thread is idle.
    SearchResult result_;

    // The number of parts of the clear in progress: one per thread.
    int clear_parts_ = 1;

    // The helpers' stop signal, set by the main thread when its search
    // ends and read by every helper every 2048 nodes (poll_stop()). It
    // starts a cache line: every helper reads that line, so nothing written
    // often may share it -- what follows on it, the stop mutex below, is
    // written only when a search is stopped.
    alignas(64) std::atomic<bool> helpers_stop_{false};

    // Guards TM.stop and TM.pondering for the main thread's wait under "go
    // infinite" and while pondering: stop() sets the one, ponderhit()
    // clears the other, under this mutex, and notifies, so the wait cannot
    // miss either between its test and its sleep.
    std::mutex              stop_mutex_;
    std::condition_variable stop_cv_;
};

// The engine's search (search.cpp).
extern Search Searcher;

// =============================================================================
// LMR REDUCTION TABLE
// =============================================================================
// The base reductions of Late Move Reductions, indexed by [depth][move
// number]: int(LMR_BASE + ln(depth) * ln(move) / LMR_DIVISOR), 0 where
// either is 0. Filled once at startup by init_lmr_table(); the search adds
// its adjustments to the entry (search.cpp), and reads the last row for a
// node the extensions took deeper than MAX_PLY - 1. One byte per entry, as
// the values are small (search.cpp).

extern int8_t LMR_table[MAX_PLY][MAX_MOVES];

// Must be called once at startup (from main.cpp) to fill LMR_table.
void init_lmr_table();
