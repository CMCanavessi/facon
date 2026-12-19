// =============================================================================
// Last modified: 2026-12-08 12:36
// search.cpp -- Negamax alpha-beta search with iterative deepening
//
// Facon 1.0 -- Oxido
//   - Initial implementation: iterative deepening (go()), which prints a UCI
//     info line per iteration and takes each iteration's best move from the
//     transposition table; negamax alpha-beta with a transposition-table
//     probe and store, draw detection (repetition and the 50-move rule) and
//     the mate and stalemate scores; a quiescence search over the captures,
//     with stand pat; move ordering by a selection sort -- the TT move, the
//     captures by MVV-LVA, then the quiet moves --; and the clock polled
//     every 2048 nodes.
//
// Facon 1.1 -- Herrumbre
//
//   KILLER MOVES (search improvement):
//     Quiet moves that cause a beta cutoff are stored as "killers" for that ply.
//     On the next search of the same ply, killers are tried before other quiet
//     moves. Improves move ordering significantly in quiet positions where
//     MVV-LVA has no effect.
//
//   SELDEPTH (UCI output):
//     The maximum depth reached including quiescence search is now tracked in
//     stats_.seldepth and reported in the UCI info line each iteration.
//
//   ABORT FLAG (stability):
//     When the hard time limit is hit inside the search, abort_search_ is set
//     and every level of the call stack returns immediately. This ensures all
//     unmake_move() calls execute, leaving the board consistent. Without this,
//     returning mid-recursion would leave make_move() calls unmatched and
//     corrupt the board for the next search.
//
//   SAFE BESTMOVE (stability):
//     root_best_move_: the best move at ply 0 is saved directly inside
//     negamax() whenever a new best is found at the root. We never do TT
//     early returns at ply 0, so root_best_move_ is always set from the
//     actual move loop -- never from a potentially stale or collided TT entry.
//
//     safe_move: pre-seeded before the loop with the first legal move found
//     from generate_all_moves(). Last-resort fallback that guarantees
//     bestmove is never "0000" even under extreme time pressure.
//
//   ILLEGAL PV MOVE FIX (bugfix):
//     TT entries from earlier positions can contain moves that were valid then
//     but are illegal now (wrong piece, wrong color, or hash collision). These
//     are now caught by is_legal() in board.cpp, which checks piece ownership
//     on the from-square before doing the expensive board copy. This fixes the
//     "ghost move" bug where is_legal() would accept moves from empty squares.
//
//   DYNAMIC TIME MANAGEMENT (time control):
//     Replaced the single hard stop with a soft/hard limit model. After each
//     completed iteration, the search checks soft_stop() instead of should_stop().
//     If the PV move changed or the score dropped significantly, the soft limit
//     is extended to give the engine more time on difficult positions.
//
// Facon 1.2 -- Rojo Vivo
//
//   SINGLE MOVE GENERATION IN TT PROBE PATH (cleanup):
//     In 1.1, negamax() called generate_all_moves() twice per node when a TT
//     hit with a valid tt_move was found: once to validate the TT move, and
//     again for the main move loop. Fixed by generating the list once before
//     the TT probe and reusing it for both purposes.
//
//   NULL MOVE PRUNING -- NMP (search improvement):
//     If the side to move can pass without moving and the resulting search at
//     (depth - 1 - NMP_REDUCTION) still returns a score >= beta, the position
//     is likely so good that a cutoff is safe. Disabled in check, at the root,
//     when do_null=false (prevents consecutive null moves), and when the side
//     to move has only pawns and king (zugzwang guard).
//
//   TRIANGULAR PV ARRAY (search improvement):
//     Tracks the full principal variation using a MAX_PLY x MAX_PLY table.
//     pv_table_[ply][0..pv_length_[ply]-1] holds the PV from that ply onward.
//     Updated whenever a move raises alpha. Table is reset at the start of
//     each iterative deepening iteration.
//
//   PV REPETITION DETECTION (bugfix):
//     The PV walk in go() seeds a seen[] array with hashes from the full game
//     history plus the root position. After each make_move() in the walk, if
//     the resulting hash appears in seen[], the move is not printed and the
//     walk stops. This prevents the GUI warning "PV continues after threefold
//     repetition". The underlying root cause was the unmake_move() hash
//     corruption fixed in board.cpp -- the alternating root hash between ID
//     iterations caused seen[] lookups to fail silently.
//
//   VERBOSITY (observability):
//     Three output mechanisms for better search visibility, especially at
//     long time controls:
//
//     currmove: at the root (ply==0), emit "info currmove X currmovenumber N"
//       before searching each move. Standard UCI fields -- GUIs display this
//       in a dedicated panel. Lets the operator see which move is being
//       explored in real time. Suppressed during the first 2 seconds of
//       search to avoid stdout spam at shallow depths (where currmove changes
//       too rapidly to be useful and saturates the GUI's pipe reader).
//
//     new best: when the best move at the root *changes* relative to the
//       previous completed iteration, emit "info string new best: <SAN>
//       <score> -- move N/total depth D [h:mm:ss,ms]". Suppressed when the
//       same move comes back best at the start of a new depth (alpha resets
//       to -INFINITY each iteration, which would otherwise fire for every
//       depth even with an unchanged move). Time formatted as h:mm:ss,ms
//       for readability at long time controls. Pure integer arithmetic.
//
//     heartbeat: if no output has been emitted for HEARTBEAT_INTERVAL_MS
//       (5 minutes), emit a status line with current depth, nodes, nps,
//       time, and hashfull. Essential for distinguishing a crash from a
//       deep search at very long time controls (e.g. 12h+10min).
//
//   QSEARCH TIME CHECK FIX (bugfix):
//     quiescence() was checking (stats_.nodes & 2047) for its periodic time
//     test, but stats_.nodes is only incremented in negamax(), not in
//     quiescence(). During deep tactical sequences (many recursive qsearch
//     calls without returning to negamax), the condition could never re-fire,
//     leaving the time check effectively disabled for the duration of those
//     sequences. Fixed by using stats_.qnodes in the quiescence time check.
//
//   NODES / NPS REPORTING FIX (bugfix):
//     All UCI output (info line, heartbeat, new-best) was reporting
//     stats_.nodes, which only counts negamax() calls. stats_.qnodes (the
//     quiescence node counter) was never included. In tactical positions
//     qsearch can produce 5-10x more nodes than the main search, causing
//     the reported node count and NPS to be severely underestimated. Fixed
//     by using (stats_.nodes + stats_.qnodes) everywhere nodes are reported.
//
//   SEEN[] ARRAY SIZE FIX (bugfix):
//     The PV repetition detection array was declared as
//     seen[MAX_GAME_HISTORY + MAX_PLY] (1152 slots). In the worst case it
//     needs history_ply+1 entries for the seed (up to 1025) plus one per
//     PV move (up to 128), for a total of 1153. The guard
//     "if (seen_count < ...)" prevented an actual overflow but silently
//     dropped the last position from tracking. Fixed by declaring
//     seen[MAX_GAME_HISTORY + MAX_PLY + 2].
//
// Facon 1.3 -- Yunque (post-gauntlet fixes)
//
//   MATE REDUCTION ONE-SHOT (bugfix):
//     is_mate_score(last_score) is true on every iteration once a mate is
//     found. reduce_time(0.05, "mate found") was firing every depth (13, 14,
//     15...) causing x0.05^N collapse of the soft limit. Fixed by adding
//     mate_reduction_applied_ bool: the reduction fires at most once per
//     search, same pattern as easy_cumulative_.
//
//   COMPLEX POSITION TM PATH (time management):
//     extend_time() now accepts the current depth. When depth >= EMERGENCY_DEPTH
//     (25, an internal TM constant in timeman.cpp) and the new soft would exceed
//     the hard limit, hard is raised to match soft (capped at 50% of remaining
//     clock) instead of capping soft at hard. Both limits then rise together on
//     subsequent extensions. Only triggered by real instability -- a stable
//     position at depth 25+ would have already fired the easy-move reduction.
//     TM.raise_emergency_limit() removed; EMERGENCY_DEPTH removed from search.h.
//
//   ASPIRATION WINDOW FAIL-LOW FIX (correctness):
//     The old fail-low handler set beta_asp = (alpha_asp + beta_asp) / 2,
//     which squeezed the upper bound. When re-searching a position where the
//     TT and LMR interactions cause the score to rebound, this artificial beta
//     ceiling could trigger a fail-high, forcing a third search (yo-yo effect).
//     Fixed: on fail-low, widen alpha only and leave beta untouched. On
//     fail-high, widen beta only and leave alpha untouched. Standard impl.
//
//   ASPIRATION WINDOW VERBOSITY (observability):
//     Fail-low and fail-high events emit "info string AW:" lines following
//     the same style as TM messages: two-letter prefix, description with --
//     separator, before->after window bounds, delta, elapsed timestamp.
//     "ASP" renamed to "AW" for two-letter consistency with "TM".
//
//   SEEN[] GUARD FIX (bugfix):
//     The seen[] array was declared with MAX_GAME_HISTORY + MAX_PLY + 2 slots
//     (1154) in 1.2, but the insertion guard still used MAX_GAME_HISTORY + MAX_PLY
//     (1152), stopping 2 entries early. Updated the guard to match the array size.
//
// Facon 1.3 -- Yunque
//
//   DEPTH == 0 (prerequisite for LMR):
//     Changed quiescence entry condition from depth <= 0 to depth == 0.
//     With LMR, nodes can be called with a reduced depth that is already 0;
//     we want to enter quiescence exactly at that point. A negative depth
//     no longer silently enters quiescence -- it causes a search hang,
//     making depth bugs immediately detectable. All reduction call sites
//     use std::max(0, reduced_depth) to ensure depth never goes negative.
//
//   NMP DEPTH FLOOR (bugfix):
//     The NMP recursive call now uses std::max(0, depth - 1 - NMP_REDUCTION).
//     Without this, at depth == NMP_MIN_DEPTH (3), NMP would pass depth -1.
//     With depth == 0, that -1 no longer entered quiescence, causing
//     infinite recursion and a hang starting at depth 4.
//
//   QUADRATIC EXTENSION SCALING:
//     extend_time() calls in go() now pre-scale the factor by
//     (depth^2 / EXTENSION_FULL_DEPTH^2). PV changes at depth 2-9 (normal,
//     not instability) have near-zero effect; extensions at depth 14+
//     apply the full factor. Cap: 2.0x total per move (in timeman.cpp).
//
//   EASY MOVE REDUCTION:
//     reduce_time() is called after each completed iteration when the
//     position is clearly resolved: mate found (x0.05), single legal move
//     (x0.1), or PV+score stable for 7+ consecutive iterations at depth > 12
//     (x EASY_REDUCE_FACTOR=0.40 -- one-shot cut). The easy move trigger uses
//     == not >= to fire exactly once. If instability is later detected (PV
//     change or score drop), cancel_easy_move() restores the soft limit
//     before applying the extension so the extension acts on the full value.
//     stable_iters_ tracks the stable iteration count; resets on any change.
//
//   LMR (Late Move Reductions):
//     Quiet moves that appear after the first LMR_MIN_MOVES legal moves at
//     depth >= LMR_MIN_DEPTH are searched at reduced depth. Reduction formula:
//     reduction = log(depth) * log(move_number) / LMR_DIVISOR, floored at 1.
//     Skipped for: captures, en passant, promotions, killer moves, in check.
//     If the reduced search raises alpha, the move is re-searched at full depth.
//
//   HISTORY HEURISTIC:
//     history_[color][from][to] is incremented by depth^2 whenever a quiet
//     move causes a beta cutoff. In move_score(), quiet moves return their
//     history score instead of the flat ORDER_QUIET=0. This gives the move
//     ordering meaningful differentiation among quiet moves -- historically good
//     moves rise in the list and are less likely to be LMR-reduced.
//     Table is capped at HISTORY_MAX and reset at the start of each search.
//
//   ASPIRATION WINDOWS:
//     Instead of searching with (-INFINITE, +INFINITE) at the start of each
//     iteration, we use a narrow window centered on the previous iteration's
//     score. If the search falls outside the window (fail-low or fail-high),
//     we widen the window and re-search. Most iterations stay inside the
//     window and save significant node count. Only applied from depth >= 4
//     (below that the score is too unstable to trust for windowing).
//     Also bypassed when the previous score is a mate score -- a window of
//     +/-50cp around a mate score can produce pathological re-searches.
//     Initial window: +/- ASP_WINDOW (50cp). On each failure, the window
//     doubles on the failing side until the score fits or the window reaches
//     SCORE_INFINITE (full window, equivalent to no aspiration).
//
// Move ordering tiers (highest to lowest):
//   1. TT move    -- best move from a previous search at this position
//   2. Captures   -- ordered by MVV-LVA (Most Valuable Victim, Least Valuable Attacker)
//   3. Promotions -- treated similarly to captures
//   4. Killer 1   -- most recent quiet move that caused a beta cutoff at this ply
//   5. Killer 2   -- second killer move at this ply
//   6. Quiet moves -- ordered by history score (higher = caused more beta cutoffs)
//
// Facon 1.4 -- Hoja
//
//   MOVE_TO_UCI() DEDUPLICATION (cleanup):
//     The static move_to_uci() helper was duplicated in search.cpp and uci.cpp.
//     Moved to types.h as an inline function. Both files now use the shared
//     version via #include "types.h" (already included via search.h / uci.h).
//
//   LMR TABLE PRECALCULATION (speedup):
//     The per-move reduction formula log(depth)*log(move)/LMR_DIVISOR is now
//     precomputed into LMR_table[MAX_PLY][MAX_MOVES] at startup. The hot path
//     in negamax replaces two log() calls and a division with a single array
//     lookup. Same formula, same results -- pure speedup.
//
//   MOVE SCORES COMPUTED ONCE (speedup):
//     sort_moves() previously called move_score() on every comparison in
//     the selection sort -- O(n^2) calls for n moves. Now scores are computed
//     once into a parallel array (O(n) calls), and the sort operates on the
//     precomputed scores. The scores array is swapped in parallel with moves.
//
//   MAKE/UNMAKE LEGALITY (speedup):
//     negamax() and quiescence() no longer call is_legal() (which copies the
//     entire Board struct -- about 16 KB per pseudo-legal move, since Board
//     embeds a 1024-entry StateInfo history array). Instead, the move is made
//     on the real board, the king-in-check test is performed directly, and if
//     the move is illegal it is unmade. Legal moves proceed to search and are
//     unmade after. Eliminates ~30 Board copies per node.
//     is_legal() is unchanged and still used by non-hot-path callers (perft,
//     move_to_san, PV walk, root move counting, parse_move).
//
//   FACON_DEBUG DIAGNOSTIC COUNTERS:
//     When compiled with -DFACON_DEBUG, LMR/NMP/TT counters are incremented
//     in the search and reported via "info string ST:" after each completed
//     iteration. Zero cost in release builds -- all behind #ifdef.
//
//   CHECK EXTENSION:
//     When the side to move is in check, depth is extended by 1. Being in
//     check is a forcing situation with very few legal responses. Dropping
//     into quiescence while in check would miss critical evasions (qsearch
//     only considers captures). Applied before the depth==0 quiescence
//     entry, so a node at depth 0 in check gets extended to depth 1.
//
//   STATIC EXCHANGE EVALUATION (SEE):
//     see(board, m) simulates the full capture sequence on the target square
//     and returns the material gain/loss. Used in qsearch to skip losing
//     captures (SEE < 0), preventing the engine from wasting time on lines
//     like QxP where the pawn is defended.
//
//   REVERSE FUTILITY PRUNING (RFP):
//     At shallow depths (1-3), if the static eval minus a margin already
//     exceeds beta, the node is pruned entirely -- like a cheaper NMP without
//     the null move search. Margin: 100cp per depth level.
//
//   MOVE-LEVEL FUTILITY PRUNING:
//     At depth 1-2, quiet moves (non-capture, non-promotion) are skipped if
//     static_eval + margin is below alpha. At least one legal move is always
//     searched to detect checkmate/stalemate. Margin: 150cp per depth level.
//
// Facon 1.5 -- Espiga
//
//   MATE-IN-1 INSTANT PLAY:
//     When the iterative deepening loop completes an iteration with last_score
//     equal to SCORE_MATE - 1, the search exits the loop immediately and plays
//     the move. The score (SCORE_MATE - 1) is unambiguous: it is only assigned
//     when the opponent has no legal moves and is in check after our move (a
//     ply-1 mate from the root). Any further searching would only confirm
//     what we already know.
//
//     This is orthogonal to the existing "mate found" reduction (which fires
//     at depth >= 10 and reduces, rather than aborts, the search). Mate-in-1
//     fires at the earliest possible iteration (depth 1) and exits the loop
//     entirely.
//
//   TT AGING INTEGRATION:
//     Search::go() calls TT.new_search() at the start of every search to
//     advance the TT's generation counter. Entries from previous searches
//     become eligible for replacement by aging when slots are contested.
//     The TT probe call site is unchanged in flow but now uses bound_of()
//     to extract the bound type from the packed gen_bound byte.
//
//   PV / NON-PV CLASSIFICATION:
//     Inside negamax, a single-line check is_pv = (beta - alpha > 1)
//     determines whether the current node is a PV node (real window) or
//     a non-PV node (zero-window). This dynamic classification avoids
//     adding an explicit parameter while still letting individual pruning
//     and reduction techniques restrict themselves to the appropriate
//     node type. Stockfish-style multi-bit node-type propagation (PV vs
//     cut vs all) is not implemented -- it requires a refactor that
//     would only pay off when re-evaluating PVS in a future version.
//
//   INTERNAL ITERATIVE REDUCTIONS (IIR):
//     At PV nodes with depth >= 4 and no TT move, the depth is reduced
//     by 1 before the move loop. Without a TT hint, the first move of
//     the ordering is essentially a guess, and a full-depth search of
//     a poorly-ordered move wastes nodes. The reduced search produces
//     a better TT move that subsequent iterations can exploit. Restricted
//     to PV nodes because non-PV ordering quality matters less (we only
//     need any cutoff, not the best move).
//
//   RAZORING:
//     The dual of RFP. At non-PV nodes with depth in [1, 2], if static_eval
//     is far below alpha (margin RAZOR_MARGIN=250 cp per depth), a
//     quiescence verification is run; if quiescence also fails to reach
//     alpha-margin, the qsearch score is returned and the full search is
//     skipped. Restricted to non-PV to protect the principal variation
//     from premature pruning.
//
//   COUNTERMOVE HEURISTIC:
//     For each (piece, to_square) of the opponent's previous move, the
//     quiet move that most recently refuted it is recorded in a per-Search
//     table (countermoves_[piece][to]). Move ordering inserts the
//     countermove between killers and history with bonus ORDER_COUNTERMOVE.
//     To support this, negamax now takes a Move prev_move parameter
//     (default MOVE_NONE) that flows through the existing call sites
//     (NMP recursion gets MOVE_NONE since a null move is not a real move;
//     move-loop recursive calls get the current move m).
//
//   LATE MOVE PRUNING (LMP):
//     In non-PV nodes at shallow depth, after enough legal quiet moves have
//     been searched, additional quiet moves are skipped entirely (continue
//     before make_move). The threshold per depth is read from a precomputed
//     table LMP_TABLE indexed by depth (1..LMP_MAX_DEPTH=6). Captures,
//     promotions, and killers are exempt from LMP. The dual of LMR -- LMR
//     reduces, LMP cuts.
//
//   SEE-AWARE CAPTURE ORDERING:
//     Captures are split by Static Exchange Evaluation (SEE) into two
//     ordering tiers. GOOD captures (SEE >= 0) are scored above killers
//     and tried before quiets; BAD captures (SEE < 0) are scored below
//     history and tried last. To avoid the cost of SEE on every capture,
//     captures where the attacker is no more valuable than the victim
//     (PxQ, NxQ, BxR, etc.) are classified GOOD without computing SEE --
//     they are favorable trades regardless of recapture.
//
//   FINAL SUMMARY ON ABORTED ITERATION:
//     When the search is interrupted mid-iteration (hard time limit hit,
//     "stop" command, etc.) the gap between the last heartbeat and the
//     bestmove output can be several minutes long, during which node
//     counts, time, and NPS information is silently lost. Just before
//     returning, if abort_search_ is true, the search emits a final UCI
//     "info depth" line (with the depth at which the search was aborted,
//     plus total nodes/time/nps/hashfull) and an "info string" with a
//     human-readable summary including the score from the last completed
//     iteration. No-op when the search ends cleanly at iteration boundary.
//
//   SCORE SIGN CONVENTION:
//     The "+" prefix on positive scores is now applied only when the
//     score is strictly positive (was: >= 0, which produced "+0cp").
//     Affects the AW fail-low/high info strings, the "new best" info
//     string, and the final summary above. Zero scores now print as
//     "0cp" without sign, consistent with most other engines.
//
// Facon 1.6 -- Temple
//
//   SEE KING-CAPTURE LEGALITY GUARD (correctness fix):
//     Static Exchange Evaluation modelled the king as an ordinary attacker
//     and let it recapture on the target square even when that square was
//     still defended by the opposing side. A king cannot legally capture
//     into a defended square (it would move into check), so this produced
//     an illegal recapture in the swap-off. Because the king's piece value
//     is 0, the phantom king capture then drove the SEE of the original
//     move spuriously negative. A losing-looking SEE both mis-orders the
//     move (it sinks below all quiet moves) and, more damagingly, causes it
//     to be pruned in quiescence, hiding sound tactics -- most commonly in
//     endgames where a pawn is defended only by the enemy king while the
//     side to move controls the capture square through an x-ray. Fixed by a
//     guard inside see(): when the cheapest remaining attacker is the king
//     and the opponent still attacks the square, the exchange terminates
//     instead of counting the (illegal) king recapture. The guard fires
//     only in the cases where the king recapture would have been illegal;
//     every other exchange is scored exactly as before. SEE still ignores
//     pins, which is the standard limitation of a lightweight SEE and is
//     unchanged here. This alters move ordering and quiescence pruning, so
//     the bench signature changes (expected for a logic change) and the
//     change is measured against the previous development version by
//     self-play, kept on correctness grounds even if the Elo delta is
//     neutral.
//
//   COMMENT AUDIT AND ASCII CLEANUP (no functional change):
//     Comments across this file revised for completeness and didactic
//     clarity, and non-ASCII punctuation (em dashes) replaced with ASCII
//     "--" so every byte reaching a terminal or an editor is portable.
//     No code paths were altered by this pass; only the SEE guard above
//     changes behavior.
//
// Facon 1.7 -- Filo
//   - The iterative-deepening cap is enforced against MAX_PLY - 1 in both
//     branches (with and without a "go depth" limit). Previously an
//     unclamped "go depth" beyond MAX_PLY drove LMR_table[depth] past the
//     end of the table -- an out-of-bounds read yielding garbage
//     reductions -- and the default branch could index LMR_table[MAX_PLY]
//     at the (practically unreachable) last iteration. cmd_go() clamps and
//     reports; the min() here is defense in depth.
//   - History heuristic upgraded to two-sided gravity: bonus for the quiet
//     that produced the cutoff, symmetric malus for the quiets searched
//     before it at the same node (tracked per node, capped at
//     QUIETS_TRIED_CAP). Ordering band preserved via the
//     HISTORY_MAX/2 + entry/2 mapping in move_score(). Changes move
//     ordering and therefore the bench signature.
//   - Continuation history (1-ply): conthist_[prev_piece][prev_to][piece]
//     [to], updated with the same two-sided gravity as the butterfly at the
//     same cutoff site, combined 1:1 in move_score() (sum compressed into
//     the unchanged [0, HISTORY_MAX] band via /4). The row for the node's
//     previous move is computed once per node next to the countermove
//     lookup and threaded through sort_moves()/move_score(). Cleared per
//     game in new_game() (see the per-game reset section). Changes move
//     ordering and therefore the bench signature.
//   - Static-eval pipeline + improving: the static evaluation is computed
//     at every non-check node (sourced from the TT when stored there,
//     refined by usable TT score bounds), pushed to eval_stack_[ply],
//     stored back with every TT entry, and compared against the eval two
//     plies up to derive `improving`. Consumers: the RFP margin shrinks
//     when improving, the move-level futility margin grows, and the LMP
//     threshold tightens to two thirds when not improving. Changes the
//     bench signature.
//   - Singular extensions: at depth >= SE_MIN_DEPTH with a deep-enough,
//     non-UPPER TT entry, the node re-searches itself with the TT move
//     excluded (excluded_[ply]) at (depth-1)/2 against a null window
//     SE_MARGIN * depth below the TT score; a fail-low proves the TT move
//     singular and it searches one ply deeper. The verification skips the
//     TT cutoff, is barred from storing, and hides the excluded move from
//     the legal count. Changes the bench signature.
//   - ProbCut: after NMP, non-PV nodes at depth >= PC_MIN_DEPTH try their
//     SEE-safe captures at (depth - 4) against (pcbeta - 1, pcbeta) with
//     pcbeta = beta + PC_MARGIN; the first to reach pcbeta returns its
//     score, stored at depth - 3 as a LOWER bound (under the exclusion
//     guard, like every store here). Eval-gated and TT-vetoed so hopeless
//     nodes never pay for it. Changes the bench signature.
//
// Facon 1.8 -- Cabo
//   - "go nodes N": negamax() and quiescence() stop the search when the
//     total node count reaches the limit, checked at every node through
//     the same abort flag as the clock. No limit (the default) leaves the
//     tree untouched.
//   - Under "go infinite" the single-legal-move shortcut is skipped:
//     bestmove has to wait for "stop" anyway, and a normal search shows the
//     GUI the real score of the forced line instead of the shortcut's
//     placeholder "score cp 0". A mate in 1 still stops the search in that
//     mode -- the answer is final -- and the engine then waits idle for
//     "stop" (message "mate-in-1 found -- search stopped, waiting for
//     stop"). Every other mode keeps both shortcuts as they were.
//   - The "mate found" time reduction is marked certain, so it still ends
//     a fixed-movetime search early; the heuristic easy-move reduction no
//     longer does.
//   - Elapsed times held in 64 bits.
//   - Every static evaluation passes the search's own evaluation context,
//     eval_ctx_ (search.h): evaluate() no longer reads a cache shared with
//     whoever else calls it.
//   - Comment correction: a Board copy is about 33 KB, not 16 KB. The
//     history entries grew from 16 to 24 bytes when StateInfo gained
//     pawn_hash in 1.7, and to 32 bytes with plies_from_null in 1.8; the
//     two comments that explain why the search tests legality with
//     make/unmake instead of is_legal() still gave the old size.
//   - The search functions and the state they use belong to SearchWorker
//     (search.h): negamax(), quiescence(), the move ordering, the killers,
//     new_game() and the iterative deepening of go() are its members, and
//     their code is unchanged. Search -- the global Searcher, defined below
//     -- allocates the worker on the heap and passes go(), new_game() and
//     total_nodes() on to it.
//   - Moves come from the move pickers (movepick.h) instead of a sorted
//     list. negamax() used to generate every move of a node, score each one
//     (move_score()) and sort them all (sort_moves()) before trying the
//     first -- even at nodes that then returned on the TT or a pruning test
//     without trying any. Now it takes its moves one at a time from a
//     MovePicker, which generates each stage only when the loop reaches it:
//     the TT probe comes before any generation, and the TT move is vetted
//     with is_pseudo_legal() instead of a scan of the generated list.
//     quiescence() and ProbCut take theirs from a CapturePicker, which hands
//     out only the captures that do not lose material, so their own SEE
//     tests are gone. see(), the MVV-LVA table, move_score(), sort_moves()
//     and the ordering constants left this file. The tiers keep their
//     order; what changes is that underpromotions come last (quiescence and
//     ProbCut no longer try the capturing ones), that ProbCut also tries a
//     quiet queen promotion its SEE test used to skip (quiescence always
//     did), that quiet moves are ordered by the plain sum of their two
//     history entries, read when their stage begins, and that equal scores
//     can break differently. The tree changes, and so does the bench
//     signature.
//   - When late move pruning or futility pruning prunes a quiet move, the
//     search calls the picker's skip_quiets(): their tests then hold for
//     every later quiet move (every later one that gives no check, when
//     the pruning spares checks; see below), which is no longer generated
//     or handed out only to be pruned. The pruning decisions are the same
//     as without it (see the comments at both call sites).
//   - 50-move rule: a node whose half-move clock has reached 100 is a draw
//     unless the side to move is checkmated, which negamax() now scores as
//     a mate (has_legal_move() decides it, only for a side in check).
//     Previously every such node was a draw, so the search did not see a
//     mate delivered by the move that reaches the limit -- neither its own
//     (with 6k1/5ppp/8/8/8/8/8/R5K1 w - - 99 60 it played a1b1 for a draw
//     instead of a1a8 mate) nor one it walked into.
//   - Quiescence search in check: a side in check no longer stands pat. It
//     cannot pass, so the static evaluation is no score it can claim:
//     quiescence_evasions() searches every legal evasion instead, quiet
//     ones included, and scores a side without one as mated. Previously
//     such a node stood pat and then tried its captures only: a side mated
//     on the board scored its static evaluation (-316 in a test position),
//     and 41% of the nodes in check cut off on a stand pat the side could
//     not claim. Quiescence reaches a position in check only through a
//     move that gives check -- a capture, a promotion, or now an evasion;
//     negamax() extends checks instead of entering quiescence in check, and
//     the extension's comment no longer gives as its reason that
//     quiescence would miss the evasions.
//   - Positions in check get only their evasions from the move picker:
//     negamax() passes in_check to MovePicker, which then generates each
//     stage with the evasion mask (movegen.h). About three quarters of the
//     moves handed out at those nodes used to be illegal, made and unmade
//     only to find so.
//   - The pruning of quiet moves spares checks. Move-level futility pruning
//     never prunes a move that gives check, and late move pruning does not
//     up to depth LMP_SPARE_CHECKS_MAX_DEPTH (search.h); deeper it prunes
//     them as before. Both used to prune checks like any other quiet move,
//     mates included. LMP asks the picker (gives_check(), before the move
//     is made), futility the board (in_check(), after it). When a pruning
//     that spares checks prunes a quiet move, skip_quiets(true) has the
//     picker hand out only the quiet checks from then on. legal_count now
//     counts only the legal moves searched: a move futility prunes is no
//     longer counted. Under the previous rules that made no difference, as
//     no quiet move followed a futility prune; now it keeps skip_quiets()
//     exact, since LMP can still test a check that follows one.
//   - The evaluation in use: every static evaluation the search reads --
//     negamax()'s, quiescence's stand pat, the evaluation at the ply limit
//     -- comes from eval_in_use() (search.h), which scales the raw
//     evaluation toward a draw once the half-move clock passes
//     FIFTY_MOVE_SCALE_START, down to 0 at the 50-move limit, and clamps it
//     below the mate scores. The TT entry keeps the raw evaluation, as
//     before; a TT entry without one (a collision with a position in check)
//     no longer passes the refined evaluation on as if it were raw.
//     Previously the static evaluation knew nothing of the clock, so a line
//     that ended short of the limit -- reduced or pruned -- scored at full
//     value an advantage that could not be converted in time: king, bishop
//     and knight against king (the bench's position 10) with the clock at
//     85 read +986 at depth 18, and now reads +18.
//   - The search profile (FACON_DEBUG builds only; SearchProfile in
//     search.h): negamax(), quiescence() and quiescence_evasions() count
//     their nodes by kind, every pruning, reduction and extension that
//     fires, how each node ends and the place and kind of the move that
//     cuts it, through the PROFILE_ macros -- one line per counter, each
//     expanding to nothing in a release build, whose machine code they
//     leave unchanged. SearchProfile::print() writes the report that
//     "bench" and the "profile" command show. It replaces the five
//     diagnostic counters of 1.4 (LMR, null move, TT cutoffs) and their
//     "info string ST:" line after every iteration.
//   - The transposition table moved to buckets (tt.h). negamax() reads a
//     probe's result as TTData -- move, score, eval, depth and bound as
//     plain fields -- instead of the stored entry. It asks for the bucket
//     of each child position as soon as the child's key is known (after
//     make_move() in the move loop and in ProbCut, after the null move):
//     TT.prefetch() starts the memory access, and the work before the
//     child's probe overlaps with it. Every store goes through tt_store(),
//     which counts in the profile what the store did (an empty entry, the
//     same position, another position's entry of an earlier search or of
//     this one, or no write because the same position's deeper entry was
//     kept).
//   - quiescence() and quiescence_evasions() use the transposition table.
//     A stored result whose bound settles the window ends the node, and a
//     node that searched its moves stores its result at depth 0 -- never
//     -1, which the TT's unsigned depth field would read as 255. A stand
//     pat cutoff is not stored. quiescence() evaluates first and probes
//     after, so the bucket the parent prefetched has time to arrive; the
//     stored score, when its bound allows, refines the stand pat, as it
//     refines negamax()'s static evaluation. In check the TT move is
//     searched first. Both functions prefetch a child's bucket after
//     make_move(), as negamax() does. Before, quiescence neither probed nor
//     stored: every capture line was searched again at every visit.
//   - quiescence() and quiescence_evasions() are fail-soft: they return the
//     best score found -- the stand pat or a move's -- instead of beta on a
//     cutoff and alpha on a fail-low, so the scores stored, by them and by
//     their callers, are tighter bounds.
//   - The search profile counts quiescence's TT hits, its TT cutoffs and
//     its stores; the main search's line of TT stores counts both searches.
//   - Principal variation search. At a PV node only the first move is
//     searched with the open window; every other move is searched first
//     with a zero window, which only asks whether it beats alpha, and again
//     with the open window if it does. A move reduced by LMR climbs one
//     more step: when its reduced search beats alpha, it is searched at
//     full depth with the zero window before the open one. The nodes of
//     the zero-window searches are non-PV nodes, so the PV nodes shrink to
//     the principal variation and the moves that challenge it -- in a set
//     of game positions searched to depth 12, 0.3% of the expanded nodes,
//     against 15% before, when every move of a PV node that LMR did not
//     reduce was searched with the open window.
//   - Reverse futility pruning and null-move pruning no longer run at PV
//     nodes.
//   - Internal iterative reductions also at expected cut nodes. negamax()
//     takes cut_node (search.h), the node type the search expects, and
//     passes it down every recursive call -- the propagation of node types
//     the 1.5 notes above left for a future version of PVS. With PVS alone
//     the reduction would all but vanish: it ran at PV nodes only, and few
//     remain.
//   - The search profile counts the zero-window searches of later moves at
//     PV nodes and the open-window searches that follow them (PVS_SCOUTS,
//     PVS_RESEARCHES, PVS_RESEARCH_LOWS), instead of the later moves searched
//     with the open window (LATE_OPEN_PV). Reverse futility no longer counts
//     PV nodes apart: it does not run there.
//   - Null-move pruning runs only with the static evaluation at or above
//     beta. Below it a pass that still fails high is rare -- in a set of
//     game positions searched to depth 12, 46,287 of 4,878,651 such tries
//     cut, under 1% -- and every try pays for a reduced search.
//   - The null move's reduction grows with the depth and with the static
//     evaluation's margin over beta (the formula is in search.h), where it
//     was a fixed 3 plies: at depth 8, with the evaluation a pawn above
//     beta, it is 5. With the gate above, the bench at depth 16 searches
//     29% fewer nodes. A cut still returns beta, and no verification search
//     confirms it: one from depth 12 on, measured on that bench, overturned
//     1 cut of 657 and cost 16% more nodes.
//   - ProbCut returns at once when its reduced search was aborted, as every
//     other search here does. Before, the score of the aborted search was
//     still compared with pcbeta, and could be stored in the TT and
//     returned. The reduction has a name, PC_REDUCTION (search.h); the TT
//     veto and the store use pc_depth + 1, the depth - 3 they used before.
//   - The pruning log (FACON_DEBUG builds only; PruneLog in search.h):
//     reverse futility, razoring, the null move and ProbCut offer it each
//     node they end, through LOG_PRUNING -- one line at each, which, like
//     the PROFILE_ macros, expands to nothing in a release build.
//     PruneLog::note() keeps the sample, which the "precision" command
//     (uci.cpp) searches again.
//   - The search profile counts the plies the null move's reductions take
//     off (NMP_PLIES), and the report gives their average. It no longer
//     counts the null-move tries and cuts with the static evaluation below
//     beta, which the gate leaves at zero.
//   - Late move reductions reworked. They start at the second legal move,
//     the third at a PV node (the fourth before), and now reach the
//     killers. The reduction is the table's entry -- now
//     int(0.5 + ln(depth) * ln(move) / 2.25), rounded rather than truncated
//     -- adjusted by the node and the move: less at a PV node, more at an
//     expected cut node and when not improving, less for the killers and
//     the countermove and for a move that gives check, and less or more by
//     the move's history (search.h). A move whose reduction comes to 0 or
//     less is searched at full depth; before, every move that qualified
//     for a reduction lost at least a ply. A reduced move that beats alpha
//     is searched again one ply deeper when it beat the best score by a
//     wide margin and one ply shallower when only barely; when one ply
//     shallower is no deeper than the reduced search, its score stands. In
//     a set of game positions searched to depth 12, 25% fewer nodes; on the
//     bench at depth 16, 42%.
//   - init_lmr_table() reads SearchWorker::LMR_BASE and LMR_DIVISOR instead
//     of a copy of the divisor.
//   - The pruning log takes in the reduction decisions: a reduced move
//     whose reduced search failed low is offered through LOG_REDUCTION, the
//     position after the move with its full depth, under a kind named for
//     what adjusted its reduction (reduction_kind()).
//   - The search profile counts the reduced moves that beat alpha and were
//     searched again one ply deeper or shallower, or not at all
//     (LMR_DEEPER, LMR_SHALLOWER, LMR_NOT_RESEARCHED); LMR_RESEARCHES counts
//     every reduced move that beat alpha.
//   - The evaluation in use is no longer scaled by the half-move clock:
//     eval_in_use() takes the raw evaluation alone and clamps it below the
//     mate scores. With the scaling, a reduced search past clock 50 -- the
//     null move's, LMR's -- ended its lines at a lower clock than the full
//     search it stood in for, and so saw a larger advantage: there the null
//     move was wrong twice as often as in the same positions at clock 0
//     (12.5% of its decisions against 5.5%, depth 12), and the trees were
//     twice as large. In games started from such positions the engine
//     without the scaling scored +14.5 at 3+0.03 and +2.7 at 10+0.1. King,
//     bishop and knight against king at clock 85 reads about +1020 up to
//     depth 16 (with the scaling, about +100) and +17 at depth 18 either
//     way, where the 50-move limit enters the horizon.
//   - Move-level futility pruning acts up to depth 10, where it stopped at
//     2, with a margin of 50 plus 60 per ply (60 more when improving),
//     where it was 150 per ply (search.h). Its other rules stand: never a
//     move that gives check, at PV nodes too, and skip_quiets(true) once it
//     prunes. In self-play at 3+0.03 the change scored about +36, and at
//     10+0.1 +9 (600 games), though the tree searched to a fixed depth is
//     about as large. Reverse futility ends a quarter fewer nodes, as if
//     many of the quiet moves futility now skips had led to a node it
//     would have ended at once.
//   - The pruning log takes in the quiet moves that late move pruning and
//     futility pruning skip: the first each skips at a node, offered
//     through LOG_SKIPPED_MOVE (log_skipped_move()), the position after the
//     move with its full depth. quiescence_value() runs the quiescence
//     search alone, for the "precision" command to verify the moves skipped
//     at depth 1.
//   - Correction history (search.h). negamax() adds correction() to the
//     raw evaluation before eval_in_use() clamps it, with all seven tables,
//     and quiescence() adds it to its stand pat with the five position
//     tables; the TT still keeps the raw evaluation, and its bound still
//     refines the corrected one. negamax() trains the tables
//     (update_correction()) against the corrected evaluation, before the
//     refinement: at a beta cutoff by a quiet move that is not a promotion,
//     when the score is above it; at the end of a node whose result is
//     exact, unless the best move captures or promotes, or a fail-low
//     below it. Never in check, at a singular verification, with a mate
//     score or once the search is aborted. The corrected evaluation feeds
//     every decision the static evaluation fed, the improving flag
//     included. Where the raw and the corrected evaluation disagree, the
//     corrected one decides right far more often: in game positions,
//     checked by a search four plies deeper, reverse futility is wrong in
//     14% of those decisions with the raw evaluation and in 3.5% with the
//     corrected one, the null move's gate in 58% and 10%, quiescence's
//     stand pat in 47% and 20%.
//   - The butterfly history is halved at the top of go() instead of
//     cleared -- quiescence_value() halves it too -- and cleared in
//     new_game() with the other tables kept per game. A quiet move's
//     cutoff updates the history tables by HISTORY_BONUS_SCALE times
//     depth^2, up to HISTORY_BONUS_MAX (search.h), instead of depth^2: with
//     a step of depth^2 the entries stayed small, and late move
//     reductions' history adjustment, one ply per LMR_HISTORY_DIVISOR,
//     hardly acted. On game positions searched to depth 12 it now acts on
//     57% of the moves LMR sees, against 8%, and a quarter fewer of the
//     reduced moves beat alpha in their reduced search.
//   - Comment correction (singular extensions): a verification whose node
//     has no legal move but the excluded one makes that move singular only
//     in check. Out of check the node scores a stalemate, 0, which fails
//     high when the verification's bound is at or below 0, and the only
//     move is judged not singular; the comments said it always was.
//   - Late move reductions also at nodes in check: their quiet evasions are
//     reduced like any other quiet move, and such a node, with no static
//     evaluation, counts as not improving. On game positions searched to
//     depth 12 the tree stays about the same size.
//   - Aspiration windows also after a previous score of 0: a balanced or
//     drawn position used to cost every later iteration the full window.
//   - When the search stops inside an iteration that searched the last
//     completed iteration's best move first and then saw another root move
//     beat alpha, that move is played (root_first_, root_raised_ in
//     search.h): it is better at the interrupted depth. A fail-low of the
//     aspiration window clears both, since the search again may start from
//     another move. The search's result keeps the completed iteration's
//     score; the output shows the move's own. The interrupted iteration's
//     info line carries that move's score there, as a lower bound, and its
//     line (root_raised_score_, root_raised_pv_), so that the last line
//     printed begins with the move played, as GUIs and match runners
//     expect; the summary names the move with that score. print_pv_line()
//     prints both lines' moves.
//   - The aspiration windows' log lines show the delta applied and the next
//     one, "delta 50 (next 100)"; they showed the next one alone.
//   - Lazy SMP (the pool's design is in search.h). Search is a pool of
//     search threads. Thread 0, the main thread, runs every search --
//     start() for "go", search() for "bench" and "precision" -- and prints
//     bestmove itself, after the "go infinite" wait, which now sleeps on a
//     condition variable that stop() notifies (the search thread uci.cpp
//     used to start polled the stop flag every 20 ms). go() starts the
//     helpers once past the single-move shortcut and stops them when its
//     loop ends; help() is their search: the same iterative deepening from
//     depth 1, silent, with no limit of its own. go()'s per-search reset,
//     its per-iteration reset and its aspiration-window loop moved into
//     reset_search_state(), begin_iteration() and aspiration_search(),
//     which help() shares, and quiescence_value() the first; the window's
//     log lines are the main thread's alone, as are currmove, "new best"
//     and the heartbeat. The check every 2048 nodes is poll_stop(): for the
//     main thread the time manager and the node limit shared with the
//     helpers, for a helper the main thread's signal; it also publishes
//     the node count, and the totals the main thread prints count every
//     thread; the nodes per second it prints are 64-bit, since with
//     hundreds of threads they can pass 2^31. With one thread the search,
//     its tree and its output are what they were.
//   - The threads vote for the move (Search::vote()) when helpers searched
//     too and no depth limit was set. Each worker keeps its opinion as it
//     searches -- record_iteration() at each completed iteration,
//     record_interrupted() when an interrupted one proved another move
//     better, the rule go() already applied to its own move, now applied by
//     the helpers too -- and once they are idle the main thread has them
//     vote: a winning mate decides alone; otherwise the threads not being
//     mated give their move (score - worst + VOTE_SCORE_OFFSET) * depth
//     votes. When the vote overrides the main thread's move, go() prints
//     the reporting thread's line last, so the last line begins with the
//     move played, and an "info string vote:" summary. With one thread,
//     or a depth limit, the move is the main thread's, as before.
//   - The correction history's position tables are shared by the pool's
//     threads (search.h): correction() and update_correction() reach them
//     through corr_, as relaxed atomics (load_correction(),
//     correction_gravity()); SearchWorker::new_game() clears only the move
//     tables, and Search::new_game() the shared ones. The worker's
//     constructor moved here, out of line, to take the pool's tables.
//   - The shared tables are allocated in a block of their own
//     (allocate_correction_tables(), from set_threads() before the first
//     worker): on Linux on a 2 MB boundary, with madvise() asking for a
//     huge page, as for the TT's table; elsewhere on a page boundary. A
//     refusal ends the process with a message, as for a worker. Inside the
//     Search object they cost the bench about 4% of its speed with one
//     thread on the developer's machine.
//   - The tablebase band (types.h) is treated as the mates are wherever a
//     score is a proof rather than an estimate: the vote (a proven win
//     decides alone, a proven loss stays out), the guards of ProbCut, of
//     the singular verification and of the correction history, and the
//     full aspiration window. The tests of mates alone stay as they were:
//     the mate's distance, the mate in 1, the time manager's found mate.
//     Every score prints through uci_score() or text_score(), which give a
//     tablebase result as 20000 centipawns less its distance in plies.
//   - Syzygy tablebases (syzygy.h) inside the tree: negamax() probes a
//     position with few enough pieces, its half-move clock at 0 and no
//     castling rights, except at the root and at a singular verification
//     (TABLEBASES, in negamax()). A draw, a win at or above beta or a loss
//     at or below alpha is stored in the TT and returned; otherwise at a PV
//     node a win raises alpha and bounds the result from below, and a loss
//     caps every move's score. The pool sets the probes' limits for each
//     search (tb_cardinality_, tb_probe_depth_): start() from the tables
//     loaded and the options, search() none, so the bench and "precision"
//     search the same tree with tables or without. The hits are counted
//     (SearchStats::tbhits) and published like the nodes, and every info
//     line that gives the nodes gives "tbhits" when the search probes.
//   - LMR reads its table's row for the node's depth up to MAX_PLY - 1, the
//     last. The iterations stop at that depth, but the check and singular
//     extensions can take a node past it, and then the read fell beyond
//     the table. Practically out of reach before the tablebases: a position
//     they settle reaches the last iterations in milliseconds.
//   - The root in the tablebases (TABLEBASES AT THE ROOT, in go()): a root
//     the tables know has its moves ranked by them (Syzygy::rank_root(),
//     DTZ, or WDL when a DTZ table is missing), and every thread searches
//     only the moves of the best rank -- negamax() skips the others at ply
//     0 --; a single one is played at once, as a single legal move is.
//     Ranked by DTZ, or not a win, the tree is not probed for the rest of
//     that search. One info string says what the tables found, the scores
//     shown are their verdict unless the search finds a mate
//     (shown_score()), and the ranking's probes count as tablebase hits:
//     "tbhits" shows on the info lines when the tables ranked the root too.
//
// Facon 1.9 -- Vaina
//   - A search interrupted inside depth 1 ("go nodes" with a few nodes) no
//     longer presents that depth as completed. It printed "info depth 1"
//     with the score the aborted search returned, 0, recorded it for the
//     vote, and its summary gave depth 2 as the interrupted one. Now nothing
//     is printed or recorded for the iteration, the summary names depth 1
//     and ends "no iteration completed", and the move played is the same as
//     before: the best of the root moves depth 1 finished, or the first
//     legal move.
//   - The "new best" line is printed only for a root move that beat alpha.
//     A move whose score was the best so far but at or below alpha -- an
//     upper bound from a search that failed low -- was announced too.
//   - The aspiration window's lines print the score through text_score(),
//     as every other summary does: a mate reads "mate 2", no longer
//     "+28997cp".
//   - The singular verification clears the line it leaves at its ply
//     (pv_length_). After a verification that failed high, a node that then
//     failed low passed that leftover to its parent as the tail of the
//     parent's line. An aborted verification returns at once, as the null
//     move and ProbCut do.
//   - Times are formatted by format_time() (timeman.h) in the five places
//     that repeated its body, and moves by move_to_uci() in the two that
//     repeated it (print_pv_line() and the fallback line of go()). <cstdio>
//     is no longer included.
//   - Removed: the TT-hit counter of SearchStats and last_output_ms_, both
//     written and never read; the legality test of the move an iteration
//     returns in go(), which comes from the root's own move loop; and the
//     "at least one move searched" condition of late move pruning, which
//     its thresholds imply -- a static_assert at LMP_TABLE now checks that
//     they do.
//   - Comment corrections: LMP's thresholds count every legal move searched,
//     apply at two thirds when the node is not improving, and do not grow
//     quadratically; the helpers also share the correction history's
//     position tables; go()'s fallback move no longer speaks of a TT probe
//     it does not make.
//   - Header: the 1.0 section, which this file lacked, added.
//   - A node that negamax() receives at depth 0 is counted once. negamax()
//     counted it and passed it to quiescence(), which counted it again, so
//     the node count and the nps the engine reports were too high by those
//     nodes -- about a fifth to a quarter of the count, depending on the
//     depth -- and "go nodes N" stopped that much early. negamax() now takes
//     the node out of its own count at the hand-over. The search itself is
//     unchanged: the same tree, with the same scores and moves. What it
//     prints as nodes and nps is smaller, the bench's totals included, and
//     negamax()'s stop check, which runs every 2048 nodes of its count,
//     comes a little less often. The search profile's first line shows the
//     nodes passed on, subtracted.
//   - The null move does not cut on a decisive score. When the search after
//     the pass returned a mate or a tablebase result at or above beta, the
//     node returned beta, and beta could be the edge of an aspiration window
//     that had widened that far: the root then reported a mate that no line
//     had ("mate 169" in a position with a mate in 11), the time manager cut
//     its time as for a mate found, and the window opened step by step
//     around that edge. The node is now searched instead; a mate or a
//     tablebase result after a pass can also rest on a zugzwang the pass
//     creates. The search changes, and with it the bench's node count.
//   - Mate distance pruning. At every node but the root, the window is
//     narrowed to what the node can reach: no better than mating at the next
//     ply, no worse than being mated at the node itself. When nothing is left
//     of it, the node returns without searching. Without a mate score in the
//     window it changes no decision, and the bench's node count is the same;
//     with one it cuts most of the search: on 240 positions with a mate,
//     searched to depth 16, a sixth of the nodes, with a mate found in each.
//     It comes after the TT probe, so that the PV shown keeps the mating move.
//   - Late move pruning and move-level futility pruning skip quiet moves
//     only once the node has a line that does not lose by force. While every
//     move searched had been mated, they pruned the rest -- the defenses --
//     and the node returned a mate against that no search had proved, kept
//     in the TT as a bound: on the bench at depth 16, 43 nodes did so; at
//     depth 22, 536. The search changes, and with it the bench's node count.
//   - The root move an interrupted iteration plays, the last one to beat
//     alpha after the last completed iteration's best (root_raised_), is no
//     longer kept once a later search of the iteration -- the one after a
//     fail-high of the aspiration window -- finds it below alpha. It was
//     played, with the score it had beaten alpha by shown as a lower bound,
//     whenever the search stopped before another move beat alpha: about one
//     stop in 4,750, on 500 game positions searched to 2 million nodes. The
//     iteration then plays the last completed one's move, unless another
//     move beats alpha. The tree is the same: the bench's node count does
//     not change.
//   - A single legal move is searched to depth 1 before it is played (not
//     under "go infinite", which searches it as any other position): its
//     info line gives that search's score, where it gave a placeholder
//     "score cp 0", which match runners that adjudicate by score read as a
//     real one. A single move the tablebases keep is still played at once,
//     with their verdict as its score.
//   - Whether the side to move is in check reaches negamax() and
//     quiescence() from their caller, tested once per child: a node no
//     longer tests it on entry after its parent already had, for the
//     futility pruning or the reduction of the move that led there. The
//     caller knows it outright in four places -- at the hand-over from
//     negamax() to quiescence() and in razoring (never in check), after a
//     null move (never in check either: the move that led to the node left
//     the opponent's king unattacked) and in the singular verification
//     (the node's own) -- and tests it elsewhere. The same values, so the
//     same tree.
//   - LMR_table holds int8_t instead of int: its entries run from 0 to 14,
//     and the table takes 64 KB instead of 256 KB. The same values.
//   - Internal iterative reductions apply when the node has no TT move, not
//     only when it has no TT entry: an entry without a move -- a fail-low,
//     a quiescence result, a tablebase answer -- gives the move ordering no
//     hint either, and that is the case the reduction is for.
//   - A node that prunes quiet moves by futility returns at least their
//     bound, the static eval plus the margin: the pruning takes them to
//     score no more than that, so a fail-low reporting less claimed an
//     upper bound the pruning did not support.
//   - The tune build's parameters (tune.h): LMP_TABLE is declared
//     FACON_TUNABLE, a constant in a normal build; tune_params() holds the
//     fifty parameters with the ranges and SPSA steps of their options, and
//     tune_apply() puts the options' values in place, works LMR_table out
//     again and keeps ProbCut's depths apart. In the tune build the
//     static_asserts on LMR_table's bound and on the LMP thresholds are
//     left out: the options' ranges keep what they check.
//   - LMP_TABLE takes the values of the SPSA tune (search.h): 7, 11, 16,
//     25, 37 and 48. The comments that stated old values of the parameters
//     state the new ones, and the reduced depth's covers LMR at depth 2,
//     where no ply comes off.
//   - Comments of go()'s time management: the aspiration window's
//     fail-high extension is the third, each extension scales with the
//     depth up to EXTENSION_FULL_DEPTH (15), not 14, and the first easy-move
//     reduction comes with the fifth stable iteration, at depth 14 at the
//     earliest, not 15.
//   - Castling is never a capture: the move loop's capture test and the
//     correction history's test for a best move that wins material leave
//     it out. Both looked for a piece on the move's destination, which in
//     Chess960 may hold the castling rook (king f1, rook g1, O-O).
//   - Moves are printed as UCI writes them in the position (bestmove,
//     currmove, pv): Board::move_to_uci(), which writes castling as the
//     king taking its own rook under the rules of Chess960.
//   - MultiPV (go()): with more than one line, each iteration searches the
//     lines one after another. The first is the search of a single line,
//     untouched; each later one searches the root without the moves the
//     lines before it took, with its own aspiration window around its
//     score in the last iteration, and tries first the move it had there.
//     It stores no root entry in the TT, trains no correction at the root,
//     does not reduce the root for want of a TT move (IIR), and prints
//     neither "new best" nor the window's lines. The iteration's lines are
//     sorted by score, the best first, and printed as one block with
//     "multipv"; the first is the move and what the time manager reads.
//     Stopped inside a later line, the search plays the best of the lines
//     it completed, and prints them. A mate in 1 ends the search only with
//     a single line: with more, the other lines go on. With more than one
//     line the helpers still search one and do not vote. A single line --
//     the default, and always the bench and "precision" -- searches and
//     prints as before.
//   - print_pv_line(): a line's first move is printed even when it repeats
//     a position of the game, and the line ends with it. Such a line --
//     the move played, or a MultiPV line's -- used to show an empty "pv".
//     A later move that repeats is still left out, as before.
//   - Ponder: "go ponder" searches on the opponent's time, with the limits
//     of any "go" with a clock, counted from "go ponder" (timeman.h).
//     Nothing stops it on time until "ponderhit"; then it stops at once if
//     the time manager would already have ended it, and goes on otherwise.
//     While pondering, a single move is searched on, as under "go
//     infinite", and played at once on "ponderhit"; a mate in 1 with a
//     single line ends the loop; bestmove waits for "ponderhit" or "stop"
//     (main_job(), Search::ponderhit()). With the "Ponder" option on,
//     bestmove names the move to ponder on: the reply the line of the move
//     played expects, or the table's move after it (ponder_reply()).
//   - "go searchmoves": Search::start() takes the root moves the search
//     may play, and root_move_allowed() keeps every thread to them at the
//     root; the root's move count, the fallback move and the number of
//     MultiPV lines count them alone. At a root in the tables, the tables
//     rank those moves alone against each other (Syzygy::rank_root()).
//   - "go mate N" (go(), MATE SEARCH): the search stops after an iteration
//     whose score is a mate in N moves or fewer, for either side, and says
//     so in an info string. It probes no tables (Search::start()): their
//     wins have no distance to the mate, and would hide the mates it looks
//     for.
//   - Neither "searchmoves" nor "go mate" takes the single-move shortcut:
//     an analysis searches to its limits, a single move as any other.
// =============================================================================

#include "search.h"
#include "movepick.h"   // MovePicker, CapturePicker -- the order moves are tried in
#include "syzygy.h"     // Syzygy::probe_wdl(), rank_root() and the probes' settings -- TABLEBASES
#include <iostream>
#include <algorithm>
#include <cmath>
#include <cstdlib>      // std::exit() -- memory the system refuses (set_threads())
#include <cstring>
#include <new>          // std::nothrow -- the workers, the correction tables
#if defined(__linux__)
#include <sys/mman.h>   // madvise() -- the correction tables' huge page
#endif
#ifdef FACON_DEBUG
#  include <iomanip>    // std::setw, std::setprecision -- the profile report
#  include <ostream>    // std::ostream -- SearchProfile::print()'s output
#  include <sstream>    // std::ostringstream -- the profile report
#  include <string>     // std::string -- the report's formatted numbers
#endif

// =============================================================================
// SEARCH PROFILE COUNTERS
// =============================================================================
// The search updates its profile (SearchProfile in search.h) through these:
//   PROFILE_COUNT(c)          adds 1 to counter c;
//   PROFILE_COUNT_IF(cond, c) adds 1 to counter c when cond holds;
//   PROFILE_ADD(c, n)         adds n to counter c;
//   PROFILE_COUNT_AT(i)       adds 1 to the counter at index i, an expression
//                             that picks the counter as the search runs (the
//                             place or the kind of a cutting move).
// c is a counter's name (NODES, RFP_CUTS, ...); i is written with
// SearchProfile:: names. In a FACON_DEBUG build they update profile_, so
// they are usable only inside SearchWorker's member functions. Otherwise
// each one expands to ((void)0), which is still a whole statement and
// compiles to nothing, its arguments included: a release build is the same
// code, instruction for instruction, as without them. A condition therefore
// goes inside the macro, never in an "if" around it: the "if" would stay in
// a release build, and even with an empty body it changes the code the
// compiler generates (measured on this search: its machine code differed).
#ifdef FACON_DEBUG
#  define PROFILE_COUNT_AT(i)       (++profile_.count[i])
#  define PROFILE_COUNT(c)          PROFILE_COUNT_AT(SearchProfile::c)
#  define PROFILE_COUNT_IF(cond, c) ((cond) ? (void)PROFILE_COUNT(c) : (void)0)
#  define PROFILE_ADD(c, n)         (profile_.count[SearchProfile::c] += uint64_t(n))
#else
#  define PROFILE_COUNT_AT(i)       ((void)0)
#  define PROFILE_COUNT(c)          ((void)0)
#  define PROFILE_COUNT_IF(cond, c) ((void)0)
#  define PROFILE_ADD(c, n)         ((void)0)
#endif

// =============================================================================
// PRUNING LOG
// =============================================================================
// LOG_PRUNING(kind) offers the node a pruning is about to end to the pruning
// log (PruneLog in search.h), as a decision of that kind, named without the
// prefix: LOG_PRUNING(NULL_MOVE). It reads negamax()'s board, ply, depth and
// window, so it is usable only at negamax()'s node prunings. It leaves out
// the nodes of a singular verification (excluded_[ply] set) and every
// decision taken once the search is aborted, whose scores mean nothing.
// Like the PROFILE_ macros it is a whole statement, which a release build
// compiles to nothing.
#ifdef FACON_DEBUG
#  define LOG_PRUNING(kind)                                                 \
       ((excluded_[ply] == MOVE_NONE && !abort_search_)                     \
            ? prune_log_.note(PruneLog::kind, board, ply, depth, alpha, beta) \
            : (void)0)
#else
#  define LOG_PRUNING(kind) ((void)0)
#endif

// LOG_REDUCTION(failed_low, kind) offers a reduction decision to the same
// log: right after a reduced search, with the move still made, when
// failed_low holds -- the reduced search did not beat alpha, so the move is
// judged no better than alpha. It records the position after the move, its
// ply (ply + 1), the full depth the move would have had (new_depth) and the
// node's window, under kind, an expression evaluated only then. Usable only
// in negamax()'s move loop. It leaves out what LOG_PRUNING leaves out, and
// a release build compiles it to nothing, its arguments included.
#ifdef FACON_DEBUG
#  define LOG_REDUCTION(failed_low, kind)                                    \
       (((failed_low) && excluded_[ply] == MOVE_NONE && !abort_search_)     \
            ? prune_log_.note((kind), board, ply + 1, new_depth, alpha, beta) \
            : (void)0)
#else
#  define LOG_REDUCTION(failed_low, kind) ((void)0)
#endif

// LOG_SKIPPED_MOVE(kind, made) offers the quiet move m that late move
// pruning or futility pruning is about to skip to the same log, under kind
// (named without the prefix), through log_skipped_move(): the position
// after the move with its full depth (depth - 1) and the node's window.
// made tells whether m is on the board already. Usable only in negamax()'s
// move loop; it leaves out what LOG_PRUNING leaves out, and a release build
// compiles it to nothing.
#ifdef FACON_DEBUG
#  define LOG_SKIPPED_MOVE(kind, made)                                       \
       ((excluded_[ply] == MOVE_NONE && !abort_search_)                     \
            ? log_skipped_move(PruneLog::kind, board, m, (made), ply, depth, \
                               alpha, beta)                                 \
            : (void)0)
#else
#  define LOG_SKIPPED_MOVE(kind, made) ((void)0)
#endif

// The engine's search: the pool of search threads. Constructed before
// main() with no threads; main() creates the main thread (set_threads()).
Search Searcher;

// =============================================================================
// SCORES AS THE ENGINE PRINTS THEM
// =============================================================================
// In a UCI "score": "mate N", N moves to the mate, negative when the engine
// is mated; "cp X" otherwise, where a tablebase result prints as
// TB_DISPLAY_CP less its distance from the root in plies, negative for a
// loss -- the figure GUIs already read as a tablebase win -- rather than as
// its place in the band. In a summary written for a person: "mate N", or
// the centipawns with their sign, "+35cp", "-120cp", "0cp", a tablebase
// result's as in the UCI line.
namespace {

constexpr int TB_DISPLAY_CP = 20000;

// Moves to the mate a mate score stands for, counted from the root.
int moves_to_mate(Score s) {
    return (SCORE_MATE - std::abs(s) + 1) / 2;
}

// The centipawns a score prints as: itself, or for a tablebase result
// TB_DISPLAY_CP less its distance in plies, with its sign.
int shown_cp(Score s) {
    if (!is_tb_score(s))
        return s;
    const int shown = TB_DISPLAY_CP - (SCORE_TB_WIN - std::abs(s));
    return s > 0 ? shown : -shown;
}

// The score as a UCI info line's "score" field gives it, without the word.
std::string uci_score(Score s) {
    if (is_mate_score(s))
        return "mate " + std::to_string(s > 0 ? moves_to_mate(s) : -moves_to_mate(s));
    return "cp " + std::to_string(shown_cp(s));
}

// The score as the engine's summaries give it.
std::string text_score(Score s) {
    if (is_mate_score(s))
        return "mate " + std::to_string(s > 0 ? moves_to_mate(s) : -moves_to_mate(s));
    const int cp = shown_cp(s);
    return (cp > 0 ? "+" : "") + std::to_string(cp) + "cp";
}

// A tablebase result as the root's info string names it (TABLEBASES AT
// THE ROOT, go()).
const char* wdl_name(Syzygy::Wdl wdl) {
    switch (wdl) {
        case Syzygy::Wdl::WIN:          return "win";
        case Syzygy::Wdl::CURSED_WIN:   return "cursed win";
        case Syzygy::Wdl::DRAW:         return "draw";
        case Syzygy::Wdl::BLESSED_LOSS: return "blessed loss";
        case Syzygy::Wdl::LOSS:         return "loss";
        default:                        return "unknown";  // FAILED: never, once ranked
    }
}

} // namespace

// The scores the output shows (search.h): the tables' verdict on a root
// they ranked, unless the search's score is a mate, which says more.
bool SearchWorker::table_shown(Score s) const {
    return pool_.tb_root_.ranked && !is_mate_score(s);
}

Score SearchWorker::shown_score(Score s) const {
    return table_shown(s) ? pool_.tb_root_score() : s;
}

// A worker of the pool: its thread's index, and the pool's correction
// tables, which every worker of the pool shares (search.h), allocated
// before the first worker (set_threads()).
SearchWorker::SearchWorker(Search& pool, int index)
    : pool_(pool), index_(index), corr_(*pool.correction_tables_) {}

// =============================================================================
// SEARCH -- the pool of search threads
// =============================================================================
// The threads, their job slots and the jobs (see the Search class in
// search.h). Every job runs on a pool thread; the UCI thread dispatches and
// waits, and so does the main thread for its helpers. The slot's mutex
// orders everything a job needs: what the dispatcher wrote before
// dispatch() is visible to the job, and what the job wrote is visible to
// whoever returns from wait_idle() -- the position and the limits of a
// search, its result, the workers' counters.

Search::~Search() { shutdown(); }

void Search::shutdown() {
    for (auto& thread : threads_) {
        // A thread whose worker could not be created has already returned
        // (thread_main()), so only the others are told to end.
        if (thread->worker)
            dispatch(*thread, Job::EXIT);
        if (thread->handle.joinable())
            thread->handle.join();
    }
    threads_.clear();
}

void Search::dispatch(PoolThread& thread, Job job) {
    {
        std::lock_guard<std::mutex> lock(thread.mutex);
        assert(thread.job == Job::NONE);  // only an idle thread takes a job
        thread.job = job;
    }
    thread.cv.notify_all();
}

void Search::wait_idle(PoolThread& thread) {
    std::unique_lock<std::mutex> lock(thread.mutex);
    thread.cv.wait(lock, [&thread] { return thread.job == Job::NONE; });
}

// The body of a pool thread. The worker is created here, by the thread that
// will use it, so that its pages -- written first by the constructor, which
// zeroes them -- belong to this thread: on a machine with several memory
// nodes the system places them on the thread's own node. new(std::nothrow)
// rather than std::make_unique: under -fno-exceptions a refused allocation
// would end the process without a word, and set_threads() reports it.
// Then the thread waits for jobs, runs each one, empties its slot and wakes
// whoever is waiting for it, until EXIT. The slot is notified with
// notify_all(): the thread and its waiters sleep on the same condition
// variable, for different conditions.
void Search::thread_main(PoolThread* thread, int index) {
    thread->worker.reset(new (std::nothrow) SearchWorker(*this, index));
    const bool created = thread->worker != nullptr;
    {
        std::lock_guard<std::mutex> lock(thread->mutex);
        thread->job = Job::NONE;
    }
    thread->cv.notify_all();
    if (!created)
        return;

    while (true) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(thread->mutex);
            thread->cv.wait(lock, [thread] { return thread->job != Job::NONE; });
            job = thread->job;
        }
        if (job == Job::EXIT)
            return;

        run_job(*thread, index, job);

        {
            std::lock_guard<std::mutex> lock(thread->mutex);
            thread->job = Job::NONE;
        }
        thread->cv.notify_all();
    }
}

void Search::run_job(PoolThread& thread, int index, Job job) {
    switch (job) {
        case Job::MAIN:
            main_job();
            break;
        case Job::HELP: {
            // The helper's own copy of the root: the main thread searches
            // another, and root_ stays as it is until the search ends.
            Board board = root_;
            thread.worker->help(board);
            break;
        }
        case Job::CLEAR_TT:
            TT.clear_part(index, clear_parts_);
            break;
        case Job::NEW_GAME:
            thread.worker->new_game();
            break;
        default:
            break;
    }
}

// The search of start() or search(), on thread 0. The main thread searches
// a copy of root_ -- the helpers copy root_ as they start, and the search
// moves pieces on its board as it goes. Its worker starts and stops the
// helpers itself (SearchWorker::go()). For start(), the bestmove follows:
// under "go infinite" (TM.wait_for_stop) only once "stop" or "quit" has
// arrived, and while pondering (TM.pondering) only once "ponderhit" or
// "stop" has, even when the search ended on its own -- a depth cap, a mate
// in 1 -- as UCI requires. The wait sleeps on stop_cv_, which stop() and
// ponderhit() notify: no CPU, and the answer comes the moment the command
// does. It replaces the 20 ms polling of the thread uci.cpp used to start.
// With the "Ponder" option on, bestmove names the move to ponder on, when
// the search found one (go()), written in the position after the move
// played.
void Search::main_job() {
    Board board = root_;
    result_ = threads_[0]->worker->go(board);

    if (!report_bestmove_)
        return;

    if (TM.wait_for_stop || TM.pondering) {
        std::unique_lock<std::mutex> lock(stop_mutex_);
        stop_cv_.wait(lock, [] {
            return TM.stop.load()
                || (!TM.wait_for_stop && !TM.pondering.load());
        });
    }
    std::cout << "bestmove " << root_.move_to_uci(result_.best_move);
    if (result_.ponder != MOVE_NONE) {
        Board after = root_;
        after.make_move(result_.best_move);
        std::cout << " ponder " << after.move_to_uci(result_.ponder);
    }
    std::cout << "\n" << std::flush;
}

void Search::set_threads(int count) {
    count = std::clamp(count, 1, THREADS_MAX);

    // Fewer threads: the last ones end, and their workers with them.
    while (int(threads_.size()) > count) {
        PoolThread& thread = *threads_.back();
        dispatch(thread, Job::EXIT);
        thread.handle.join();
        threads_.pop_back();
    }

    // The correction tables every worker shares, before the first worker
    // takes their address: once, the first time threads are created. If
    // the system refuses the memory, the engine says so and exits, as for
    // a worker below.
    if (!correction_tables_ && !allocate_correction_tables()) {
        std::cout << "info string Correction history could not be allocated"
                     " (not enough memory), exiting\n"
                  << std::flush;
        std::exit(EXIT_FAILURE);
    }

    // More: every new thread starts at once and creates its worker; then
    // each one is waited for. The slot says CREATE until the worker exists
    // (or the allocation failed). Each PoolThread is allocated apart and
    // never moves, so the thread may keep its address while the vector
    // grows. A thread the system will not start at all (a limit on the
    // number of threads, or no address space left for its stack) ends the
    // process instead: std::thread reports that only by throwing, and the
    // engine catches nothing (release builds are compiled without
    // exceptions), so std::terminate() prints the runtime's message to
    // stderr and aborts.
    const int first = int(threads_.size());
    for (int index = first; index < count; index++) {
        threads_.push_back(std::make_unique<PoolThread>());
        PoolThread* thread = threads_.back().get();
        thread->job    = Job::CREATE;
        thread->handle = std::thread(&Search::thread_main, this, thread, index);
    }
    bool refused = false;
    for (int index = first; index < count; index++) {
        wait_idle(*threads_[index]);
        if (!threads_[index]->worker)
            refused = true;
    }

    // A worker the system would not give memory to: the engine says so and
    // exits, as for a "Hash" it cannot allocate (tt.cpp), rather than play
    // on with fewer threads than it was asked for. The threads end first.
    if (refused) {
        shutdown();
        std::cout << "info string Threads " << count
                  << " could not be allocated (not enough memory), exiting\n"
                  << std::flush;
        std::exit(EXIT_FAILURE);
    }
}

// Where the correction tables' block starts. On Linux on a 2 MB boundary,
// the size of a huge page, and madvise() asks the kernel to back the block
// with one, as for the TT's table (tt.cpp, allocate()): the block is then a
// whole huge page, 2 MB for the 320 KB of tables. Elsewhere on a page
// boundary, 4 KB. Either way the tables start on a page boundary of a
// block of their own, where they were measured, and the two page sizes
// gave the same speed.
#if defined(__linux__)
constexpr std::size_t CORRECTION_ALIGNMENT = 2 * 1024 * 1024;
#else
constexpr std::size_t CORRECTION_ALIGNMENT = 4 * 1024;
#endif

bool Search::allocate_correction_tables() {
    const std::size_t bytes = (sizeof(SearchWorker::CorrectionTables) + CORRECTION_ALIGNMENT - 1)
                            & ~(CORRECTION_ALIGNMENT - 1);
    unsigned char* raw = new (std::nothrow) unsigned char[bytes + CORRECTION_ALIGNMENT];
    if (!raw)
        return false;

    const uintptr_t start = (reinterpret_cast<uintptr_t>(raw) + CORRECTION_ALIGNMENT - 1)
                          & ~uintptr_t(CORRECTION_ALIGNMENT - 1);

#if defined(__linux__)
    // Advice, not a request that can fail the allocation: if huge pages
    // are disabled or unavailable, the block keeps normal pages. Given
    // before the tables are zeroed, which is when the kernel picks the
    // pages' size.
    (void)madvise(reinterpret_cast<void*>(start), bytes, MADV_HUGEPAGE);
#endif

    // Value-initialized: the tables start at zero, as new_game() leaves
    // them.
    correction_memory_.reset(raw);
    correction_tables_ = new (reinterpret_cast<void*>(start)) SearchWorker::CorrectionTables();
    return true;
}

void Search::print_info() const {
    // Both sizes to a tenth of a MB, so that one thread's total and its
    // per-thread figure agree.
    const double each_mb  = double(sizeof(SearchWorker)) / (1024.0 * 1024.0);
    const double total_mb = each_mb * double(threads_.size());
    std::cerr << "Search threads: " << threads_.size() << " ("
              << int(total_mb * 10.0 + 0.5) / 10.0 << " MB of per-thread tables";
    if (threads_.size() > 1)
        std::cerr << ", " << int(each_mb * 10.0 + 0.5) / 10.0 << " MB each";
    std::cerr << ")\n";
}

void Search::start(const Board& board, int multipv, bool report_ponder,
                   const MoveList& search_moves) {
    clear_tt_if_pending();
    root_            = board;
    active_          = threads();
    report_bestmove_ = true;
    multipv_         = std::clamp(multipv, 1, MULTIPV_MAX);
    report_ponder_   = report_ponder;
    search_moves_    = search_moves;
    // The tablebase probes of this search (search.h): up to the largest
    // tables loaded or SyzygyProbeLimit, whichever is smaller. None for a
    // mate search ("go mate", TM.mate_limit): the tables tell a win
    // without its distance to the mate, so a probe can end a line that
    // enters them with a tablebase win -- never a mate, which is what ends
    // that search. Without them, the search sees the mate.
    tb_cardinality_  = TM.mate_limit > 0
                     ? 0 : std::min(Syzygy::largest(), Syzygy::probe_limit);
    tb_probe_depth_  = Syzygy::probe_depth;
    // Not ranked until the main thread's search ranks it (go()).
    tb_root_.ranked  = false;
    tb_root_.count   = 0;
    searching_       = true;
    dispatch(*threads_[0], Job::MAIN);
}

void Search::stop() {
    {
        std::lock_guard<std::mutex> lock(stop_mutex_);
        TM.stop = true;
    }
    stop_cv_.notify_all();
}

// Under the stop mutex, as stop() sets TM.stop: a search that ended while
// pondering waits for either in main_job(), and must not miss it.
void Search::ponderhit() {
    {
        std::lock_guard<std::mutex> lock(stop_mutex_);
        TM.pondering = false;
    }
    stop_cv_.notify_all();
}

void Search::stop_and_wait() {
    if (!searching_)
        return;
    stop();
    wait_idle(*threads_[0]);
    searching_ = false;
}

SearchResult Search::search(const Board& board, int threads) {
    clear_tt_if_pending();
    root_            = board;
    active_          = std::clamp(threads, 1, this->threads());
    report_bestmove_ = false;
    multipv_         = 1;  // one line, whatever "MultiPV" says (search.h)
    report_ponder_   = false;  // no bestmove, so no move to ponder on
    search_moves_.count = 0;   // every root move
    // No tablebase probes: the bench and "precision" search the same tree
    // with tables loaded or not (search.h).
    tb_cardinality_  = 0;
    tb_probe_depth_  = Syzygy::probe_depth;
    tb_root_.ranked  = false;
    tb_root_.count   = 0;
    dispatch(*threads_[0], Job::MAIN);
    wait_idle(*threads_[0]);
    return result_;
}

void Search::new_game() {
    for (auto& thread : threads_)
        dispatch(*thread, Job::NEW_GAME);
    for (auto& thread : threads_)
        wait_idle(*thread);
    // The correction tables the workers share, on this thread: every
    // worker is idle, so the plain writes race with nothing.
    std::memset(correction_tables_->pawn, 0, sizeof(correction_tables_->pawn));
    std::memset(correction_tables_->minor, 0, sizeof(correction_tables_->minor));
    std::memset(correction_tables_->major, 0, sizeof(correction_tables_->major));
    std::memset(correction_tables_->nonpawn, 0, sizeof(correction_tables_->nonpawn));
}

void Search::clear_tt_if_pending() {
    if (searching_ || !TT.clear_pending())
        return;
    clear_parts_ = threads();
    for (auto& thread : threads_)
        dispatch(*thread, Job::CLEAR_TT);
    for (auto& thread : threads_)
        wait_idle(*thread);
    TT.clear_done();
}

uint64_t Search::total_nodes() const {
    uint64_t nodes = threads_[0]->worker->total_nodes();
    for (int index = 1; index < active_; index++)
        nodes += threads_[index]->worker->nodes_published();
    return nodes;
}

// Called by the main thread's worker in go(), once it knows there is a
// search to run. Before the helpers start, the signal is cleared and their
// published counts -- nodes and tablebase hits -- are zeroed -- each helper
// zeroes its own as it starts, but the main thread may print a line before
// a helper gets to run, and it would show the last search's counts -- and
// each helper then takes its own copy of root_.
void Search::start_helpers() {
    if (active_ <= 1)
        return;
    helpers_stop_.store(false, std::memory_order_relaxed);
    for (int index = 1; index < active_; index++) {
        threads_[index]->worker->nodes_published_.store(0, std::memory_order_relaxed);
        threads_[index]->worker->tbhits_published_.store(0, std::memory_order_relaxed);
        dispatch(*threads_[index], Job::HELP);
    }
}

// Called by the main thread's worker when its search is over, whatever
// ended it: the helpers see the signal within 2048 nodes (poll_stop()), and
// wait_idle() returns once each has unwound and published its final count.
void Search::stop_helpers() {
    if (active_ <= 1)
        return;
    helpers_stop_.store(true, std::memory_order_relaxed);
    for (int index = 1; index < active_; index++)
        wait_idle(*threads_[index]);
}

uint64_t Search::helper_nodes() const {
    uint64_t nodes = 0;
    for (int index = 1; index < active_; index++)
        nodes += threads_[index]->worker->nodes_published();
    return nodes;
}

uint64_t Search::helper_tbhits() const {
    uint64_t hits = 0;
    for (int index = 1; index < active_; index++)
        hits += threads_[index]->worker->tbhits_published();
    return hits;
}

// A linear scan of the moves kept, or of those allowed: it runs at the root
// alone, once per move there.
bool Search::root_move_allowed(Move m) const {
    // A root the tables ranked: the moves they kept, which are among those
    // of "searchmoves" when it names any (Syzygy::rank_root()).
    if (tb_root_.ranked)
        return std::find(tb_root_.moves, tb_root_.moves + tb_root_.count, m)
            != tb_root_.moves + tb_root_.count;
    // Any other: the moves of "searchmoves", or every move.
    return search_moves_.count == 0
        || std::find(search_moves_.moves,
                     search_moves_.moves + search_moves_.count, m)
           != search_moves_.moves + search_moves_.count;
}

// The tables' verdict as a score (search.h).
Score Search::tb_root_score() const {
    return tb_root_.result == Syzygy::Wdl::WIN  ?  SCORE_TB_WIN
         : tb_root_.result == Syzygy::Wdl::LOSS ? -SCORE_TB_WIN
         :                                         SCORE_DRAW;
}

// The vote (search.h has the rules). Every helper is idle when it runs, so
// every opinion is final.
Search::VoteResult Search::vote() const {
    VoteResult result;

    // The threads with an opinion: an iteration completed, a move found.
    std::vector<int> voters;
    for (int index = 0; index < active_; index++) {
        const SearchWorker::RootOpinion& opinion = opinion_of(index);
        if (opinion.depth > 0 && opinion.move != MOVE_NONE)
            voters.push_back(index);
    }
    if (voters.empty())
        return result;
    result.voters = int(voters.size());

    // How many voters chose a thread's move.
    auto supporters = [&](int thread) {
        int count = 0;
        for (int index : voters)
            if (opinion_of(index).move == opinion_of(thread).move)
                count++;
        return count;
    };

    // The best of some voters by score, then by depth, the lowest thread
    // on a tie (the candidates come in thread order).
    auto best_by_score = [&](const std::vector<int>& candidates) {
        int best = candidates.front();
        for (int index : candidates) {
            const SearchWorker::RootOpinion& a = opinion_of(index);
            const SearchWorker::RootOpinion& b = opinion_of(best);
            if (a.score > b.score || (a.score == b.score && a.depth > b.depth))
                best = index;
        }
        return best;
    };

    // A proven win decides alone -- a mate, or a win a tablebase decided --:
    // the highest score, so the shortest mate, then the nearest tablebase
    // win.
    std::vector<int> winning;
    for (int index : voters)
        if (opinion_of(index).score >= SCORE_TB_WIN_MIN)
            winning.push_back(index);
    if (!winning.empty()) {
        result.thread     = best_by_score(winning);
        result.supporters = supporters(result.thread);
        return result;
    }

    // The threads proven lost -- mated, or lost by a tablebase -- stay out,
    // unless every one is: then the longest defence, the highest score,
    // decides.
    std::vector<int> pool;
    for (int index : voters)
        if (opinion_of(index).score > -SCORE_TB_WIN_MIN)
            pool.push_back(index);
    if (pool.empty()) {
        result.thread     = best_by_score(voters);
        result.supporters = supporters(result.thread);
        return result;
    }

    // The ballots: each thread gives its move (score - worst + offset) *
    // depth votes, in 64 bits (scores span a few thousand centipawns,
    // depths up to MAX_PLY). The moves keep the order of their first voter,
    // so a tie goes to the lowest thread's move.
    Score worst = opinion_of(pool.front()).score;
    for (int index : pool)
        worst = std::min(worst, opinion_of(index).score);

    struct Ballot {
        Move    move;
        int64_t votes;
    };
    std::vector<Ballot> ballots;
    for (int index : pool) {
        const SearchWorker::RootOpinion& opinion = opinion_of(index);
        const int64_t votes = int64_t(opinion.score - worst + VOTE_SCORE_OFFSET)
                            * int64_t(opinion.depth);
        auto it = std::find_if(ballots.begin(), ballots.end(),
                               [&](const Ballot& b) { return b.move == opinion.move; });
        if (it == ballots.end())
            ballots.push_back({opinion.move, votes});
        else
            it->votes += votes;
    }
    const Ballot* winner = &ballots.front();
    for (const Ballot& ballot : ballots)
        if (ballot.votes > winner->votes)
            winner = &ballot;

    // The thread that reports the winning move: of its voters, the deepest
    // search, then the highest score, then the lowest thread.
    int reporter = -1;
    for (int index : pool) {
        const SearchWorker::RootOpinion& opinion = opinion_of(index);
        if (opinion.move != winner->move)
            continue;
        if (reporter < 0) {
            reporter = index;
            continue;
        }
        const SearchWorker::RootOpinion& best = opinion_of(reporter);
        if (opinion.depth > best.depth
            || (opinion.depth == best.depth && opinion.score > best.score))
            reporter = index;
    }
    result.thread     = reporter;
    result.supporters = supporters(reporter);
    return result;
}

#ifdef FACON_DEBUG
// The totals over every worker.
SearchProfile Search::profile() const {
    SearchProfile total;
    for (const auto& thread : threads_)
        total.add(thread->worker->profile());
    return total;
}

void Search::reset_profile() {
    for (auto& thread : threads_)
        thread->worker->reset_profile();
}

// The log of the main thread's worker: a sample of one worker's decisions
// is already a sample of the search's.
PruneLog Search::prune_log() const { return threads_[0]->worker->prune_log(); }

void Search::reset_prune_log() {
    for (auto& thread : threads_)
        thread->worker->reset_prune_log();
}

Score Search::quiescence_value(Board& board) {
    return threads_[0]->worker->quiescence_value(board);
}
#endif

// LMR reduction table -- precomputed at startup by init_lmr_table().
// One byte per entry: ln(255) -- the largest depth and move index -- is
// below 5.55, so no entry exceeds LMR_BASE + 5.55 * 5.55 / LMR_DIVISOR, 14
// with the constants of search.h, and the assertion keeps that bound inside
// an int8_t if they change. A quarter of the memory an int table takes, and
// of the cache lines the rows the search reads occupy. In the tune build,
// where the two are not constants, the ranges of their options keep the
// bound (tune_params(), below), and tune_apply() works the table out again
// when they change.
#ifndef FACON_TUNE
static_assert(MAX_PLY <= 256 && MAX_MOVES <= 256
              && SearchWorker::LMR_BASE
                 + 5.55 * 5.55 / SearchWorker::LMR_DIVISOR < 127.0,
              "every LMR_table entry must fit in an int8_t");
#endif
int8_t LMR_table[MAX_PLY][MAX_MOVES];

void init_lmr_table() {
    // The base reduction (LMR_BASE and LMR_DIVISOR, search.h): the offset
    // all but rounds the log-log term to the nearest ply. Depth 0 and move
    // 0 never reach LMR; their entries stay 0.
    for (int depth = 0; depth < MAX_PLY; depth++) {
        for (int move = 0; move < MAX_MOVES; move++) {
            if (depth < 1 || move < 1)
                LMR_table[depth][move] = 0;
            else
                LMR_table[depth][move] = int8_t(SearchWorker::LMR_BASE
                                              + std::log(double(depth))
                                              * std::log(double(move))
                                              / SearchWorker::LMR_DIVISOR);
        }
    }
}

// LMP move-count threshold per depth. Once this many legal moves of any kind
// have been searched at a non-PV node of the given depth -- two thirds as
// many when the node is not improving (the test in negamax()) --, the quiet
// moves still to come are pruned. A threshold per depth that grows with it
// is the convention of Ethereal and similar HCE engines; here it grows by
// about a half with each ply, a third at the last, so deeper searches see
// more candidates before pruning.
//
// Index 0 unused (depth 0 is quiescence, no LMP). Indices 1..LMP_MAX_DEPTH
// give the threshold. Beyond LMP_MAX_DEPTH (6), LMP does not apply. The
// entries are parameters of the tune build (tune.h), LMP_TABLE_1 to
// LMP_TABLE_6.
static FACON_TUNABLE int LMP_TABLE[SearchWorker::LMP_MAX_DEPTH + 1] = {
    0,   // depth 0 (unused -- LMP only applies for depth >= 1)
    7,   // depth 1
    11,  // depth 2
    16,  // depth 3
    25,  // depth 4
    37,  // depth 5
    48   // depth 6
};

// LMP may prune only after at least one move has been searched: a node left
// without a single searched move would read as a mate or a stalemate. The
// thresholds guarantee it -- the smallest one the test uses is two thirds of
// an entry, and that must be at least 1 --, so the test in negamax() needs
// no condition of its own for it. Checked here, for every depth, so that an
// edit of the table cannot break it unnoticed. In the tune build, where the
// entries are not constants, the ranges of their options keep every one at
// 2 or more (tune_params(), below).
#ifndef FACON_TUNE
constexpr bool lmp_thresholds_keep_a_move() {
    for (int depth = 1; depth <= SearchWorker::LMP_MAX_DEPTH; depth++)
        if ((2 * LMP_TABLE[depth]) / 3 < 1)
            return false;
    return true;
}
static_assert(lmp_thresholds_keep_a_move(),
              "every LMP threshold, and two thirds of it, must be at least 1:"
              " LMP must not prune before a move has been searched");
#endif

#ifdef FACON_TUNE
// =============================================================================
// THE TUNE BUILD'S PARAMETERS
// =============================================================================
// The parameters of the search that the tune build sets from its options
// (tune.h): each one's name, the variable it sets, the range of its option
// and its SPSA step -- the perturbation of its value at the end of a tune,
// meant to make a difference of a few Elo, as an SPSA tuner takes it. A
// parameter that is a real number is an option in hundredths.
//
// The ranges keep what the static_asserts of a normal build check: every
// LMR_table entry fits in an int8_t (LMR_BASE at most 1.5, LMR_DIVISOR at
// least 1.25), every LMP threshold is 2 or more, so that two thirds of it
// is at least 1, and SE_MIN_DEPTH is at least 4, so that the verification
// keeps a ply. They keep the rest safe too: IIR leaves a node at least one
// ply (IIR_MIN_DEPTH at least 2); the first move of a node is never reduced
// (LMR_MIN_MOVES at least 1); every divisor is 1 or more; the history's
// step stays below HISTORY_MAX and the correction's within
// CORRECTION_LIMIT, as their gravity updates need. ProbCut's two depths
// are kept apart by tune_apply().

// A parameter that is an integer: its option is the same number.
static TuneParam tunable(const char* name, int& target, int min, int max,
                         double step) {
    return TuneParam{name, &target, nullptr, target, target, min, max, step};
}

// A parameter that is a real number: its option is the number in
// hundredths, rounded.
static TuneParam tunable_x100(const char* name, double& target, int min,
                              int max, double step) {
    const int value = int(std::lround(target * 100));
    return TuneParam{name, nullptr, &target, value, value, min, max, step};
}

TuneParam* SearchWorker::tune_params(int& count) {
// An integer parameter whose option has the name of its variable.
#define TUNE_INT(name, min, max, step) tunable(#name, name, min, max, step)
    static TuneParam params[] = {
        // Reverse futility pruning and razoring.
        TUNE_INT(RFP_MAX_DEPTH,                1,    12, 0.5),
        TUNE_INT(RFP_MARGIN,                  50,   200, 8),
        TUNE_INT(RFP_IMPROVING_BONUS,          0,   120, 8),
        TUNE_INT(RAZOR_MAX_DEPTH,              1,     6, 0.5),
        TUNE_INT(RAZOR_MARGIN,               100,   500, 20),
        // The null move.
        TUNE_INT(NMP_MIN_DEPTH,                1,     6, 0.5),
        TUNE_INT(NMP_REDUCTION,                1,     6, 0.5),
        TUNE_INT(NMP_DEPTH_DIVISOR,            2,     8, 0.5),
        TUNE_INT(NMP_EVAL_DIVISOR,            80,   400, 15),
        TUNE_INT(NMP_EVAL_REDUCTION_MAX,       0,     6, 0.5),
        // ProbCut.
        TUNE_INT(PC_MIN_DEPTH,                 3,    12, 0.5),
        TUNE_INT(PC_REDUCTION,                 2,     6, 0.5),
        TUNE_INT(PC_MARGIN,                   60,   360, 15),
        TUNE_INT(PC_EVAL_GATE,                 0,   300, 15),
        // Internal iterative reductions and singular extensions.
        TUNE_INT(IIR_MIN_DEPTH,                2,    10, 0.5),
        TUNE_INT(SE_MIN_DEPTH,                 4,    14, 0.5),
        TUNE_INT(SE_MARGIN,                    1,     6, 0.5),
        // Move-level futility pruning.
        TUNE_INT(FUTILITY_MAX_DEPTH,           1,    14, 1),
        TUNE_INT(FUTILITY_MARGIN_BASE,         0,   150, 8),
        TUNE_INT(FUTILITY_MARGIN,             20,   150, 6),
        TUNE_INT(FUT_IMPROVING_BONUS,          0,   150, 8),
        // Late move pruning: the threshold of each depth.
        tunable("LMP_TABLE_1", LMP_TABLE[1],   2,    16, 1),
        tunable("LMP_TABLE_2", LMP_TABLE[2],   3,    24, 1),
        tunable("LMP_TABLE_3", LMP_TABLE[3],   4,    32, 1.5),
        tunable("LMP_TABLE_4", LMP_TABLE[4],   6,    48, 2),
        tunable("LMP_TABLE_5", LMP_TABLE[5],   9,    72, 3),
        tunable("LMP_TABLE_6", LMP_TABLE[6],  12,    96, 4),
        TUNE_INT(LMP_SPARE_CHECKS_MAX_DEPTH,   0,     6, 0.5),
        // Late move reductions.
        tunable_x100("LMR_BASE_X100", LMR_BASE,          0, 150, 6),
        tunable_x100("LMR_DIVISOR_X100", LMR_DIVISOR,  125, 400, 12),
        TUNE_INT(LMR_MIN_DEPTH,                2,     6, 0.5),
        TUNE_INT(LMR_MIN_MOVES,                1,     4, 0.5),
        TUNE_INT(LMR_MIN_MOVES_PV,             1,     6, 0.5),
        TUNE_INT(LMR_PV_ADJ,                   0,     3, 0.5),
        TUNE_INT(LMR_CUT_NODE_ADJ,             0,     3, 0.5),
        TUNE_INT(LMR_NOT_IMPROVING_ADJ,        0,     3, 0.5),
        TUNE_INT(LMR_KILLER_ADJ,               0,     3, 0.5),
        TUNE_INT(LMR_CHECK_ADJ,                0,     3, 0.5),
        TUNE_INT(LMR_HISTORY_DIVISOR,        250,  4000, 100),
        TUNE_INT(LMR_HISTORY_MAX_ADJ,          0,     4, 0.5),
        TUNE_INT(LMR_DEEPER_MARGIN,            0,   120, 6),
        TUNE_INT(LMR_DEEPER_MARGIN_PER_PLY,    0,     8, 0.5),
        TUNE_INT(LMR_SHALLOWER_MARGIN_PER_PLY, 0,     6, 0.5),
        // The aspiration window.
        TUNE_INT(ASP_WINDOW,                  10,   120, 5),
        // The history's and the correction history's steps.
        TUNE_INT(HISTORY_BONUS_SCALE,          4,    48, 2),
        TUNE_INT(HISTORY_BONUS_MAX,         2500, 25000, 1000),
        TUNE_INT(CORRECTION_SCALE,             6,    40, 1.5),
        TUNE_INT(CORRECTION_RESIDUAL_MAX,     64,   640, 24),
        TUNE_INT(CORRECTION_DEPTH_DIVISOR,     2,    20, 1),
        TUNE_INT(CORRECTION_STEP_MAX,         32,  1024, 24),
    };
#undef TUNE_INT
    count = int(sizeof(params) / sizeof(params[0]));
    return params;
}

void SearchWorker::tune_apply() {
    int count = 0;
    const TuneParam* params = tune_params(count);
    for (int i = 0; i < count; i++) {
        if (params[i].target != nullptr)
            *params[i].target = params[i].value;
        else
            *params[i].real = params[i].value / 100.0;
    }
    // ProbCut's reduced search keeps at least one ply (search.h).
    PC_MIN_DEPTH = std::max(PC_MIN_DEPTH, PC_REDUCTION + 1);
    init_lmr_table();
}
#endif

// =============================================================================
// MOVE ORDERING
// =============================================================================
// Alpha-beta efficiency depends heavily on searching good moves first. The
// order itself is the move pickers' business (movepick.h): negamax() and
// quiescence() take their moves from them one at a time, best first. What
// stays here is the search's side of it: the killers stored below, and the
// history, countermove and continuation-history updates at every beta
// cutoff in negamax().

// How many searched-but-failed quiets negamax remembers per node for the
// history malus. Past the first 64 the ordering signal no longer
// distinguishes anything, and the cap bounds the per-frame stack cost
// (256 bytes here; ~64 KB across a maximum-length line).
constexpr int QUIETS_TRIED_CAP = 64;

// Score drop threshold for dynamic time extension.
// If the best score drops by this many centipawns between iterations, the
// engine extends the soft time limit to search for a better response.
constexpr int SCORE_DROP_THRESHOLD = 30;

void SearchWorker::store_killer(Move m, int ply) {
    // Don't store the same move twice -- it's already in slot 0
    if (m == killers_[ply][0]) return;
    // Shift the current best killer to slot 1, store the new one in slot 0
    killers_[ply][1] = killers_[ply][0];
    killers_[ply][0] = m;
}

// =============================================================================
// TT STORE
// =============================================================================
// See search.h. The outcome is counted at SearchProfile::TT_STORE_EMPTY plus
// its rank in TTStore: the two lists are in the same order (static_assert at
// the profile report, below). In a release build the counter line is gone
// and nothing reads the outcome, hence [[maybe_unused]].

void SearchWorker::tt_store(uint64_t key, Move move, Score score, Score eval,
                            int depth, BoundType bound, int ply) {
    [[maybe_unused]] const TTStore outcome =
        TT.store(key, move, score, eval, depth, bound, ply);
    PROFILE_COUNT_AT(SearchProfile::TT_STORE_EMPTY + int(outcome));
}

// =============================================================================
// THE EVALUATION IN USE
// =============================================================================
// See search.h: the raw evaluation plus its correction, clamped below the
// tablebase scores and the mates.

inline Score SearchWorker::eval_in_use(Score raw) const {
    return std::clamp(raw, -EVAL_LIMIT, EVAL_LIMIT);
}

// =============================================================================
// CORRECTION HISTORY
// =============================================================================
// See search.h (CorrectionTables and corr_move_).

// A position table's entry for a key is found by the side to move and the
// key's top CORRECTION_INDEX_BITS bits. Zobrist keys are uniform in every
// bit; the top ones keep the pawn table's collisions apart from those of
// the pawn-structure cache, which indexes pawn_hash by its low bits
// (eval.cpp).
inline int SearchWorker::correction_index(uint64_t key) {
    return int(key >> (64 - CORRECTION_INDEX_BITS));
}

// A shared entry, read as a relaxed atomic (see CorrectionTables in
// search.h).
static inline int load_correction(const int16_t& entry) {
    return __atomic_load_n(&entry, __ATOMIC_RELAXED);
}

inline int SearchWorker::correction(const Board& board, int ply,
                                    bool with_moves) const {
    const Color us = board.side_to_move;
    int sum = load_correction(corr_.pawn[us][correction_index(board.pawn_hash)])
            + load_correction(corr_.minor[us][correction_index(board.minor_hash)])
            + load_correction(corr_.major[us][correction_index(board.major_hash)]);
    for (int c = 0; c < 2; c++)
        sum += load_correction(corr_.nonpawn[c][us]
                                            [correction_index(board.nonpawn_hash[c])]);
    if (with_moves) {
        // The move just played and, from the second ply on, the one before
        // it -- each when there was one (not at the root, not a null move).
        if (corr_prev_to_[ply] >= 0)
            sum += corr_move_[0][corr_prev_piece_[ply]][corr_prev_to_[ply]];
        if (ply >= 1 && corr_prev_to_[ply - 1] >= 0)
            sum += corr_move_[1][corr_prev_piece_[ply - 1]]
                                [corr_prev_to_[ply - 1]];
    }
    // Integer division, rounding toward zero: a correction smaller than a
    // centipawn is none.
    return sum / CORRECTION_SCALE;
}

// The gravity update of one entry (see update_correction() in search.h):
// step pushes it, and the entry's own size, in proportion to the step,
// pulls it back toward zero, which keeps it within +/-CORRECTION_LIMIT.
// The entry is read and written as a relaxed atomic -- a shared one may be
// updated by another thread at the same time, and one of the two updates
// is then lost -- and each worker's own move tables go through the same
// path, which costs them nothing (plain moves on x86-64).
inline void SearchWorker::correction_gravity(int16_t& entry, int step) {
    const int old = __atomic_load_n(&entry, __ATOMIC_RELAXED);
    __atomic_store_n(&entry,
                     int16_t(old + step - old * std::abs(step) / CORRECTION_LIMIT),
                     __ATOMIC_RELAXED);
}

void SearchWorker::update_correction(const Board& board, int ply,
                                     int residual, int depth) {
    // The step grows with the depth: a deeper search's result says more
    // about the position. A miss counts up to CORRECTION_RESIDUAL_MAX -- a
    // larger one is more likely tactics than a misjudged arrangement -- and
    // a step up to CORRECTION_STEP_MAX, about a quarter of an entry's range,
    // so that no single result swings a table.
    const int step = std::clamp(std::clamp(residual, -CORRECTION_RESIDUAL_MAX,
                                           CORRECTION_RESIDUAL_MAX)
                                    * depth / CORRECTION_DEPTH_DIVISOR,
                                -CORRECTION_STEP_MAX, CORRECTION_STEP_MAX);
    // The same entries correction(..., true) reads.
    const Color us = board.side_to_move;
    correction_gravity(corr_.pawn[us][correction_index(board.pawn_hash)], step);
    correction_gravity(corr_.minor[us][correction_index(board.minor_hash)], step);
    correction_gravity(corr_.major[us][correction_index(board.major_hash)], step);
    for (int c = 0; c < 2; c++) {
        const int index = correction_index(board.nonpawn_hash[c]);
        correction_gravity(corr_.nonpawn[c][us][index], step);
    }
    if (corr_prev_to_[ply] >= 0)
        correction_gravity(corr_move_[0][corr_prev_piece_[ply]]
                                        [corr_prev_to_[ply]], step);
    if (ply >= 1 && corr_prev_to_[ply - 1] >= 0)
        correction_gravity(corr_move_[1][corr_prev_piece_[ply - 1]]
                                        [corr_prev_to_[ply - 1]], step);
}

// =============================================================================
// QUIESCENCE SEARCH
// =============================================================================
// Called at depth=0 instead of returning evaluate() directly.
// Searches captures until a "quiet" position is reached, preventing the
// horizon effect: the engine thinking it gained material without seeing the
// immediate recapture.
//
// Uses "stand pat": if the static eval already exceeds beta, we assume the
// side to move can maintain this score and prune immediately. That
// assumption -- the side could stop capturing and keep the evaluation --
// needs a quiet move that keeps it, and a side in check has none to spare:
// every move it makes must answer the check, and it may have none. Such a
// node goes to quiescence_evasions() below, which searches the evasions
// instead of standing pat.
//
// The transposition table serves quiescence as it serves negamax(): a
// stored result for this position ends the node when its bound settles the
// window, and a node that searched its moves stores what it found. Any
// stored result is deep enough for that cutoff, since quiescence searches
// at depth 0. Its own results are stored at depth 0 -- below every result
// of the main search, which stores depth 1 and up -- and never at depth -1,
// as some engines mark them: the TT's depth field is unsigned (tt.h), and
// -1 would read as 255, an entry deep enough to cut off anywhere.
//
// Fail-soft: every return is the best score the node found -- the stand pat
// or a move's score -- even outside the window, never alpha or beta in its
// place. A score above beta is a tighter lower bound than beta itself, and
// one below alpha a tighter upper bound: better for the caller, which
// stores what it gets back, and for this node's own TT entry.
//
// Whether the side to move is in check comes from the caller (in_check),
// which knows it or tests it once for the call: negamax() hands over only
// positions not in check, and the move loops below test each child they
// make, right after its legality test.

Score SearchWorker::quiescence(Board& board, Score alpha, Score beta, int ply,
                               bool in_check) {
    // If the search was aborted (time expired), return immediately so the
    // entire call stack unwinds cleanly without corrupting the board state.
    if (abort_search_) return 0;

    stats_.qnodes++;
    PROFILE_COUNT(QNODES);

    // Track the maximum depth reached including quiescence for seldepth reporting
    if (ply > stats_.seldepth) stats_.seldepth = ply;

    // Stop check: every 2048 quiescence nodes to minimize overhead, the
    // same poll_stop() as negamax()'s.
    // Uses stats_.qnodes (not stats_.nodes) because stats_.nodes is only
    // incremented in negamax(). During long tactical sequences, negamax()
    // is never re-entered, so stats_.nodes stays fixed and a nodes-based
    // check here would never fire. Using qnodes ensures the check triggers
    // regularly regardless of how deep the capture search goes.
    if ((stats_.qnodes & 2047) == 0 && poll_stop()) {
        abort_search_ = true;
        return 0;
    }

    // Node limit ("go nodes N"): same per-node check as in negamax().
    if (node_limit_ && stats_.nodes + stats_.qnodes >= node_limit_) {
        abort_search_ = true;
        return 0;
    }

    // In check: no stand pat (see above). The caller's attack test told
    // (in_check); the check usually comes from the capture that led here.
    if (in_check) {
        PROFILE_COUNT(Q_IN_CHECK);
        return quiescence_evasions(board, alpha, beta, ply);
    }

    // The static evaluation (the evaluation in use, see eval_in_use())
    // first, the TT probe after it. The probe reads the bucket the parent
    // asked for right after its make_move() (TT.prefetch(), tt.h), and the
    // evaluation gives that memory access the time to arrive, so the probe
    // seldom waits for it. Probing first would let a hit reuse the stored
    // evaluation, but hits are few at quiescence nodes and the wait comes at
    // every one: measured slower overall. The raw evaluation is what a
    // store below keeps, as negamax() keeps it. The stand pat is corrected
    // (correction(), search.h) by the five position tables: quiescence does
    // not keep the moves that led to its nodes, which the two move tables
    // need.
    const Score raw_eval  = evaluate(board, eval_ctx_);
    Score       stand_pat = eval_in_use(raw_eval + correction(board, ply, false));

    TTData tt_data;
    if (TT.probe(board.hash, tt_data)) {
        PROFILE_COUNT(Q_TT_HITS);
        const Score tt_score = score_from_tt(tt_data.score, ply);

        // A stored result whose bound settles the window ends the node, as
        // in negamax(), at any depth (see above). Quiescence never runs at
        // the root, which negamax() keeps from cutting off, nor at the ply
        // of a singular verification, whose depth is never 0.
        if (   tt_data.bound == BOUND_EXACT
            || (tt_data.bound == BOUND_LOWER && tt_score >= beta)
            || (tt_data.bound == BOUND_UPPER && tt_score <= alpha))
        {
            PROFILE_COUNT(Q_TT_CUTOFFS);
            return tt_score;
        }

        // Otherwise the stored score still refines the stand pat, as it
        // refines negamax()'s static evaluation: a lower bound above it
        // raises it, an upper bound below it lowers it. A search of this
        // position knew better than the bare evaluation.
        if (   (tt_data.bound == BOUND_LOWER && tt_score > stand_pat)
            || (tt_data.bound == BOUND_UPPER && tt_score < stand_pat))
            stand_pat = tt_score;
    }

    // Stand pat: assume we can always do at least as well as the static
    // eval -- refined by the TT above, when the table knew better. A stand
    // pat cutoff is not stored: nothing was searched, and storing those --
    // about half of the quiescence nodes -- crowded the table enough to
    // cost more nodes than they saved (measured).
    if (stand_pat >= beta) {
        PROFILE_COUNT(Q_STAND_PAT_CUTS);
        return stand_pat;
    }

    // The window's lower end as the node received it: the bound of the
    // result stored below is measured against it.
    const Score orig_alpha = alpha;
    if (stand_pat > alpha) alpha = stand_pat;

    // Hard limit to prevent stack overflow in extreme positions
    if (ply >= MAX_PLY - 1) return stand_pat;

    // The moves: captures and queen promotions, best first (MVV-LVA), from
    // a CapturePicker (movepick.h). It hands out only the moves that do not
    // lose material and drops the rest by static exchange evaluation: a
    // losing capture (e.g. QxP where the pawn is defended) would waste time
    // on a line that fails low. Quiet queen promotions are always handed
    // out; underpromotions are never generated here.
    CapturePicker picker(board);
    Score best      = stand_pat;  // the best score so far (fail-soft)
    Move  best_move = MOVE_NONE;  // the move that raised alpha, if any did
    Move  m;
    while ((m = picker.next()) != MOVE_NONE) {
        board.make_move(m);

        // The child's TT bucket, asked for as soon as its key is known: the
        // legality test and the child's evaluation run while it comes from
        // memory, and the child's probe finds it in cache (prefetch(),
        // tt.h). An illegal move wastes one prefetch.
        TT.prefetch(board.hash);

        // Legality check: does the move leave our king in check?
        // Same make/unmake approach as negamax -- avoids the ~33 KB Board
        // copy that is_legal() would perform (Board embeds a 1024-entry
        // history array of 32-byte StateInfo entries).
        if (board.is_attacked(board.king_square(~board.side_to_move),
                              board.side_to_move)) {
            board.unmake_move(m);
            continue;
        }

        PROFILE_COUNT(Q_MOVES);
        // Whether the child is in check: tested once, here (see above).
        Score score = -quiescence(board, -beta, -alpha, ply + 1,
                                  board.in_check());
        board.unmake_move(m);

        // Propagate abort up the call stack
        if (abort_search_) return 0;

        if (score > best) {
            best = score;
            if (score > alpha) {
                best_move = m;
                if (score >= beta) {
                    // A cutoff: the score is a lower bound, stored with the
                    // move that produced it.
                    PROFILE_COUNT(Q_CUTOFFS);
                    PROFILE_COUNT(Q_TT_STORES);
                    tt_store(board.hash, m, score, raw_eval, 0, BOUND_LOWER, ply);
                    return score;
                }
                alpha = score;
            }
        }
    }

    // Every move searched. The score is exact when it lies above the
    // window's lower end -- the stand pat counts, when it raised alpha and
    // no capture did better: this node's captures are then all searched --
    // and an upper bound otherwise. With no move that raised alpha, the
    // store keeps the move already stored for this position (TT.store()).
    PROFILE_COUNT(Q_TT_STORES);
    tt_store(board.hash, best_move, best, raw_eval, 0,
             best > orig_alpha ? BOUND_EXACT : BOUND_UPPER, ply);
    return best;
}

// =============================================================================
// QUIESCENCE SEARCH IN CHECK
// =============================================================================
// The side to move is in check: no stand pat, every legal evasion is
// searched -- captures of the checking piece, blocks and king moves alike,
// best first from a MovePicker in evasion mode (movepick.h), the TT move
// first when the table has one, without killers, which quiescence does not
// keep -- and a side with no legal move is mated. The TT is probed and
// stored as in quiescence(), fail-soft the same way, at depth 0; a node in
// check has no evaluation, and its entry records EVAL_NONE, as negamax()
// records for its nodes in check. Evasions are not pruned: the point is to
// find mates and forced replies, and a node in check rarely has more than a
// few legal moves.
//
// Kept out of line ([[gnu::noinline]]): the picker holds a full move list
// and its scores, about 2 KB, which only the plies in check need. Inlined
// into quiescence(), its only caller, it would grow the stack frame of
// every quiescence ply.

[[gnu::noinline]] Score SearchWorker::quiescence_evasions(Board& board, Score alpha,
                                                          Score beta, int ply) {
    // A position already reached in this line is a draw, as in negamax().
    // Evasions can be quiet, and a quiet evasion can give check in turn, so
    // a line of checks answered with checks could otherwise cycle until the
    // ply limit; testing here, at the positions in check, is enough to end
    // any such cycle. The 50-move rule is not tested: the clock restarts at
    // the capture or promotion that brings quiescence into check, and
    // reaching 100 would take a line of 100 quiet evasions, each one giving
    // check. Tested before the TT, which knows nothing of the line.
    if (board.is_repetition())
        return SCORE_DRAW;

    // Hard limit to prevent stack overflow: no room for the evasions, so
    // the static evaluation is the best estimate left, as in negamax().
    if (ply >= MAX_PLY - 1)
        return eval_in_use(evaluate(board, eval_ctx_));

    // The TT, as in quiescence(): a stored result whose bound settles the
    // window ends the node. Otherwise its move is searched first -- if the
    // generator could produce it here: the picker plays the TT move without
    // generating it, so it must pass is_pseudo_legal() (movegen.h), as in
    // negamax().
    Move   tt_move = MOVE_NONE;
    TTData tt_data;
    if (TT.probe(board.hash, tt_data)) {
        PROFILE_COUNT(Q_TT_HITS);
        const Score tt_score = score_from_tt(tt_data.score, ply);
        if (   tt_data.bound == BOUND_EXACT
            || (tt_data.bound == BOUND_LOWER && tt_score >= beta)
            || (tt_data.bound == BOUND_UPPER && tt_score <= alpha))
        {
            PROFILE_COUNT(Q_TT_CUTOFFS);
            return tt_score;
        }
        tt_move = tt_data.move;
        if (tt_move != MOVE_NONE && !is_pseudo_legal(board, tt_move))
            tt_move = MOVE_NONE;
    }

    MovePicker picker(board, true, tt_move, MOVE_NONE, MOVE_NONE, MOVE_NONE,
                      history_[board.side_to_move], nullptr);
    const Score orig_alpha  = alpha;            // see quiescence()
    int         legal_count = 0;
    Score       best        = -SCORE_INFINITE;  // raised by the first legal move
    Move        best_move   = MOVE_NONE;
    Move        m;
    while ((m = picker.next()) != MOVE_NONE) {
        board.make_move(m);

        // The child's TT bucket, asked for at once (prefetch(), tt.h).
        TT.prefetch(board.hash);

        // Legality check, as in quiescence(): an evasion can still leave
        // the king attacked -- a king move to an attacked square, a capture
        // or a block by a pinned piece.
        if (board.is_attacked(board.king_square(~board.side_to_move),
                              board.side_to_move)) {
            board.unmake_move(m);
            continue;
        }

        legal_count++;
        PROFILE_COUNT(Q_MOVES);
        // Whether the child is in check: tested once, here (see
        // quiescence()).
        Score score = -quiescence(board, -beta, -alpha, ply + 1,
                                  board.in_check());
        board.unmake_move(m);

        // Propagate abort up the call stack
        if (abort_search_) return 0;

        if (score > best) {
            best = score;
            if (score > alpha) {
                best_move = m;
                if (score >= beta) {
                    PROFILE_COUNT(Q_CUTOFFS);
                    PROFILE_COUNT(Q_TT_STORES);
                    tt_store(board.hash, m, score, Score(EVAL_NONE), 0,
                             BOUND_LOWER, ply);
                    return score;
                }
                alpha = score;
            }
        }
    }

    // No legal move in check: mated here, scored as negamax() scores it --
    // and, as there, returned without a store.
    if (legal_count == 0)
        return -SCORE_MATE + ply;

    // Every evasion searched: the bound as in quiescence().
    PROFILE_COUNT(Q_TT_STORES);
    tt_store(board.hash, best_move, best, Score(EVAL_NONE), 0,
             best > orig_alpha ? BOUND_EXACT : BOUND_UPPER, ply);
    return best;
}

// =============================================================================
// LEGAL MOVE TEST (for the 50-move rule)
// =============================================================================
// True if the side to move has at least one legal move. It tries the
// pseudo-legal moves with the search's own legality test -- make the move,
// see whether the mover's king is attacked, unmake -- and stops at the first
// that passes. negamax() calls it only at the 50-move limit, for a side in
// check: there the answer separates a draw from a mate. That node is rare
// (none in a bench search), so a full generation is fine.
//
// Kept out of line ([[gnu::noinline]]) because its move list is 1 KB: inlined
// into negamax(), its only caller, it could enlarge the stack frame of every
// negamax() call, one frame per ply of the search.
[[gnu::noinline]] static bool has_legal_move(Board& board) {
    MoveList moves;
    generate_all_moves(board, moves);
    for (int i = 0; i < moves.count; i++) {
        const Move m = moves.moves[i];
        board.make_move(m);
        const bool legal = !board.is_attacked(board.king_square(~board.side_to_move),
                                              board.side_to_move);
        board.unmake_move(m);
        if (legal)
            return true;
    }
    return false;
}

// =============================================================================
// NEGAMAX ALPHA-BETA
// =============================================================================
// Negamax with alpha-beta pruning. Returns the score from the perspective
// of the side to move (positive = good for the mover).
//
// Alpha = best score the current player is guaranteed so far
// Beta  = best score the opponent is guaranteed so far
// If score >= beta, the opponent won't allow this position -- prune.
//
// in_check comes from the caller (see search.h), which knows it or tests it
// once for the call. Here it serves the 50-move test, the check extension,
// the static evaluation (none in check), the guards of IIR and of the
// prunings, the improving flag, the move picker, the correction history's
// training and checkmate detection.

Score SearchWorker::negamax(Board& board, Score alpha, Score beta,
                            int depth, int ply, bool in_check, bool do_null,
                            Move prev_move, bool cut_node) {
    // If the search was aborted (time expired), return immediately so the
    // entire call stack unwinds cleanly without corrupting the board state.
    if (abort_search_) return 0;

    stats_.nodes++;
    PROFILE_COUNT(NODES);

    // Initialize PV length for this ply. Must be done before any early return
    // that could leave pv_length_[ply] stale from a previous search iteration.
    pv_length_[ply] = 0;

    // The move that led here, for the correction history's move tables
    // (search.h): the piece now on its destination, and the destination;
    // -1 when there is none (the root, a null move). This node reads it,
    // and its children read it as the move before theirs.
    corr_prev_to_[ply]    = prev_move != MOVE_NONE ? int(to_sq(prev_move)) : -1;
    corr_prev_piece_[ply] = prev_move != MOVE_NONE
                          ? int(board.piece_at(to_sq(prev_move))) : 0;

    // Stop check: every 2048 nodes of stats_.nodes, to minimize overhead.
    // poll_stop() asks the main thread's question -- the time manager's hard
    // limit, "stop", the node limit shared with the helpers -- or a helper's
    // -- the main thread's signal -- and publishes the node count on the way.
    // A node at depth 0 is in stats_.nodes here and leaves it at the
    // hand-over to quiescence() below. The nodes after it can then bring the
    // count to the same multiple of 2048 again, and each one that does runs
    // the check again: a few more polls at that point, and nothing else.
    // Note: quiescence() has its own identical check using stats_.qnodes,
    // because stats_.nodes is never incremented there -- during deep tactical
    // sequences the negamax counter is frozen and this check would never fire.
    // Set the abort flag instead of returning directly -- this ensures every
    // level of the call stack sees the flag and returns, so all make_move()
    // calls are matched by unmake_move() calls and the board stays consistent.
    if ((stats_.nodes & 2047) == 0 && poll_stop()) {
        abort_search_ = true;
        return 0;
    }

    // Node limit ("go nodes N"): checked at every node, not every 2048, so
    // the search stops when the total count (main search plus quiescence)
    // reaches the limit. Same abort path as the clock: the flag unwinds the
    // stack, and every later node returns at its first line without being
    // counted.
    if (node_limit_ && stats_.nodes + stats_.qnodes >= node_limit_) {
        abort_search_ = true;
        return 0;
    }

    // Heartbeat: if no SUBSTANTIVE output has been emitted for
    // HEARTBEAT_INTERVAL_MS, print a status line. The timer is
    // last_heartbeat_ms_, which currmove lines do not reset: they carry no
    // status info and would otherwise suppress the heartbeat during long
    // iterations with many root moves. The main thread's alone, with the
    // nodes of every thread: the helpers print nothing.
    if ((stats_.nodes & 2047) == 0 && index_ == 0) {
        int64_t now = TM.elapsed_ms();
        if (now - last_heartbeat_ms_ >= HEARTBEAT_INTERVAL_MS) {
            uint64_t total_nodes = search_nodes();
            uint64_t nps = (now > 0) ? total_nodes * 1000 / uint64_t(now) : 0;
            std::cout << "info depth "  << current_depth_
                      << " nodes "      << total_nodes
                      << " nps "        << nps;
            if (pool_.tb_in_use())
                std::cout << " tbhits " << search_tbhits();
            std::cout << " time "       << now
                      << " hashfull "   << TT.hashfull() << "\n"
                      << "info string still searching"
                      << " -- last completed depth " << (current_depth_ - 1)
                      << ", " << (now - last_heartbeat_ms_) / 60000
                      << " min since last output"
                      << " -- " << (total_nodes / 1000000) << "M nodes"
                      << ", " << nps << " nps\n" << std::flush;
            last_heartbeat_ms_ = now;
        }
    }

    // Draw detection: the 50-move rule and repetition. Skipped at ply 0 so
    // the root always returns a real move.
    //
    // 50-move rule: with the half-move clock at 100 -- fifty moves by each
    // side without a capture or a pawn move -- the game is drawn, unless
    // the move that reached 100 gave mate: a checkmate ends the game on the
    // spot, before any draw can be claimed. Only a side in check can be
    // mated, so in_check comes first and the move test runs only at the
    // few nodes where it is true; the mated score is the one the move loop
    // below returns for a checkmate. Checked before repetition, so the
    // repetition scan never runs at the limit.
    //
    // Repetition: a position already reached in this line (see
    // is_repetition()) scores as a draw.
    if (ply > 0) {
        if (board.half_move_clock >= 100) {
            if (in_check && !has_legal_move(board))
                return -SCORE_MATE + ply;
            PROFILE_COUNT(DRAWS);
            return SCORE_DRAW;
        }
        if (board.is_repetition()) {
            PROFILE_COUNT(DRAWS);
            return SCORE_DRAW;
        }
    }

    // Hard depth limit to prevent stack overflow
    if (ply >= MAX_PLY - 1)
        return eval_in_use(evaluate(board, eval_ctx_));

    // -------------------------------------------------------------------------
    // CHECK EXTENSION
    // -------------------------------------------------------------------------
    // When the side to move is in check, extend the search by one ply.
    // Being in check is a forcing situation -- the side to move has very few
    // legal responses (often just 1-3) -- so following the line one ply
    // further costs little, and check sequences are resolved at full depth
    // before evaluation.
    // Applied BEFORE the depth==0 quiescence entry, so a node arriving at
    // depth 0 in check is searched at depth 1: negamax() never hands
    // quiescence() a position in check.
    if (in_check) {
        depth++;
        PROFILE_COUNT(IN_CHECK);
    }

    // At depth 0, drop into quiescence to resolve captures before evaluating.
    // Must be == 0, not <= 0: with LMR a node can be called with a reduced
    // depth of exactly 0, and we want to enter quiescence at that point.
    // Using <= 0 would silently absorb negative depths from buggy reductions,
    // masking the error. With == 0, a negative depth falls through to full
    // search and causes an immediate, detectable hang. All reduction call
    // sites use std::max(0, reduced_depth) to prevent negative depths.
    if (depth == 0) {
        // The node is quiescence()'s from here on: it searches it, and it
        // counts it (stats_.qnodes). This function counted it on entry, so
        // it takes it out of its own count: the total the engine reports,
        // nodes + qnodes, then has the node once.
        stats_.nodes--;
        PROFILE_COUNT(TO_QUIESCENCE);
        // Not in check: a node in check was extended to depth 1 above.
        return quiescence(board, alpha, beta, ply, false);
    }

    // -------------------------------------------------------------------------
    // TRANSPOSITION TABLE PROBE
    // -------------------------------------------------------------------------
    // Nothing has been generated yet, and a TT cutoff returns before anything
    // is: this node's moves are generated stage by stage by the move picker
    // (see MOVE SEARCH below), only when the search gets that far.
    Move   tt_move = MOVE_NONE;
    TTData tt_data;
    bool   tt_hit  = TT.probe(board.hash, tt_data);

    if (tt_hit) {
        PROFILE_COUNT(TT_HITS);
        tt_move = tt_data.move;

        // Use the stored score if it was searched at least as deep and
        // the bound type is compatible with our current search window.
        // At ply 0 (root) we never return early -- we always search all moves
        // so that root_best_move_ is set from the actual move loop, never from
        // a potentially stale or hash-collided TT entry. The TT move is still
        // used for move ordering (the move picker hands it out first).
        if (tt_data.depth >= depth && ply > 0
            && excluded_[ply] == MOVE_NONE) {
            Score     tt_score = score_from_tt(tt_data.score, ply);
            BoundType tt_bound = tt_data.bound;

            if (tt_bound == BOUND_EXACT
                || (tt_bound == BOUND_LOWER && tt_score >= beta)
                || (tt_bound == BOUND_UPPER && tt_score <= alpha))
            {
                PROFILE_COUNT(TT_CUTOFFS);
                return tt_score;
            }
        }

        // Guard against hash collisions producing garbage moves.
        // A collided entry can hold a move that is invalid in this position
        // (wrong piece, wrong color, a blocked path). The move picker hands
        // the TT move out first and the move loop makes it on the board, so
        // it must be one this position's generator produces:
        // is_pseudo_legal() (movegen.h) checks exactly that, without
        // generating. Checked after the cutoff above, which does not use the
        // move.
        if (tt_move != MOVE_NONE && !is_pseudo_legal(board, tt_move))
            tt_move = MOVE_NONE;
    }

    // MultiPV (go()): at the root of a line after the first, the move the
    // same line had in the last completed iteration (root_hint_) goes
    // first, as the TT's move does for the first line -- the root's entry
    // holds the move of a search of the whole root, normally the first
    // line's, which this search leaves out. root_hint_ is MOVE_NONE
    // everywhere else, and the TT's move stands.
    if (ply == 0 && root_hint_ != MOVE_NONE)
        tt_move = root_hint_;

    // -------------------------------------------------------------------------
    // MATE DISTANCE PRUNING
    // -------------------------------------------------------------------------
    // No line through this node scores better than mating at the next ply,
    // SCORE_MATE - (ply + 1), nor worse than being mated here, -SCORE_MATE +
    // ply: the window is narrowed to those limits. When nothing is left of it,
    // the node cannot change its parent's result -- one side already has,
    // elsewhere in the tree, a mate at least as short as any this node could
    // give -- and it returns alpha without searching. Without a mate score in
    // the window this changes no decision: the limits lie beyond every other
    // score. With one, it cuts the lines that would be followed past the mate
    // already found, which is most of a mating search.
    //
    // It comes after the TT probe, which reads the window as the node
    // received it. Before it, the narrowed beta would lie exactly on the mate
    // at the next ply, and a TT entry holding that mate as a lower bound would
    // cut the node before the mate: the score would be right, but the PV shown
    // would stop short of the mating move. A node at depth 0 has already gone
    // to quiescence above, its window untouched. A window this leaves one
    // point wide (beta == alpha + 1) is a zero window, and the classification
    // below reads the window: such a node is searched as non-PV.
    if (ply > 0) {
        alpha = std::max(alpha, Score(-SCORE_MATE + ply));
        beta  = std::min(beta,  Score( SCORE_MATE - ply - 1));
        if (alpha >= beta)
            return alpha;
    }

    // -------------------------------------------------------------------------
    // PV / NON-PV CLASSIFICATION
    // -------------------------------------------------------------------------
    // PV nodes have a real (open) search window; non-PV nodes use a zero
    // window (beta == alpha + 1) and only need to detect fail-high. The
    // distinction is detected dynamically without an explicit parameter --
    // the window width tells us which kind of node we are in.
    //
    // With principal variation search (MOVE SEARCH below), the open window
    // reaches only the first move of a PV node and the moves whose
    // zero-window search beat alpha: the PV nodes are the principal
    // variation and the lines that challenge it. Every other node is non-PV,
    // and cut_node says what the search expects of it (search.h).
    //
    // PV nodes are where ordering quality matters most (we may take any move
    // up to the best, not just one that beats alpha). Non-PV nodes can be
    // pruned more aggressively because we only care about a yes/no fail-high.
    bool is_pv = (beta - alpha > 1);
    PROFILE_COUNT_IF(is_pv, PV_NODES);
    PROFILE_COUNT_IF(!is_pv, NONPV_NODES);

    // The window's alpha before the tablebases below, the mate distance bound
    // above applied: the tables may raise alpha, but the node's result is
    // exact only above this one (STORE IN TRANSPOSITION TABLE, at the end).
    const Score orig_alpha = alpha;

    // MultiPV (go()): the root of a line after the first, whose search
    // leaves out the moves the lines before it took. Its result is the best
    // of the moves left, not the position's value: it is not stored in the
    // TT, nor does it train the correction history.
    const bool partial_root = (ply == 0 && multipv_line_ > 0);

    // -------------------------------------------------------------------------
    // TABLEBASES
    // -------------------------------------------------------------------------
    // With few pieces left, the Syzygy tables (syzygy.h) know how the
    // position ends with best play: won, drawn or lost for the side to move.
    // The pool's settings for this search (search.h) say how many pieces
    // at most -- tb_cardinality_, 0 for no probes -- and at what depth a
    // position with exactly that many is probed: tb_probe_depth_ or deeper
    // (SyzygyProbeDepth); with fewer, at any depth. Never at the root -- an
    // answer there would end the search without a move; the tables rank
    // its moves instead (TABLEBASES AT THE ROOT, go()) --, nor at a
    // singular verification, whose result leaves a move out. Only with the
    // half-move clock at 0, where the tables' answer is exact: just after a
    // capture or a pawn move -- and a capture is what brings the search
    // into each new material --; and without castling rights, which the
    // tables know nothing of.
    //
    // A win scores SCORE_TB_WIN less the distance from the root in plies,
    // a loss the opposite (types.h), so the search prefers the nearest win
    // and the farthest loss; the tables say nothing of the distance to the
    // mate, so a win is worth at least its score -- a lower bound -- and a
    // loss at most -- an upper one. A draw is exact, and so are a win and a
    // loss the 50-move rule draws (CURSED_WIN, BLESSED_LOSS): 0.
    //
    // An answer that settles the node -- a draw, a win at or above beta, a
    // loss at or below alpha -- is stored in the TT, at this node's depth,
    // and returned. Otherwise the node is searched, and at a PV node the
    // answer bounds what it reports: a win raises alpha to its score and
    // the result to at least that (tb_floor), and a loss caps every move's
    // score at its own (tb_ceiling). A quiet move the tables cannot follow
    // -- its child's clock is not 0 -- could score past what they proved.
    Score tb_floor   = -SCORE_INFINITE;
    Score tb_ceiling =  SCORE_INFINITE;
    if (   pool_.tb_cardinality_ > 0 && ply > 0
        && excluded_[ply] == MOVE_NONE
        && board.half_move_clock == 0 && board.castling_rights == 0)
    {
        const int pieces = popcount(board.by_color[WHITE] | board.by_color[BLACK]);
        if (   pieces < pool_.tb_cardinality_
            || (pieces == pool_.tb_cardinality_ && depth >= pool_.tb_probe_depth_))
        {
            const Syzygy::Wdl wdl = Syzygy::probe_wdl(board);
            if (wdl != Syzygy::Wdl::FAILED) {
                stats_.tbhits++;

                const Score tb_score = wdl == Syzygy::Wdl::WIN  ?  SCORE_TB_WIN - ply
                                     : wdl == Syzygy::Wdl::LOSS ? -SCORE_TB_WIN + ply
                                     :                             SCORE_DRAW;
                const BoundType tb_bound = wdl == Syzygy::Wdl::WIN  ? BOUND_LOWER
                                         : wdl == Syzygy::Wdl::LOSS ? BOUND_UPPER
                                         :                            BOUND_EXACT;

                // Stored with no move -- the TT keeps the one it has for
                // this position -- and no evaluation, which was never made.
                if (   tb_bound == BOUND_EXACT
                    || (tb_bound == BOUND_LOWER && tb_score >= beta)
                    || (tb_bound == BOUND_UPPER && tb_score <= alpha))
                {
                    tt_store(board.hash, MOVE_NONE, tb_score, Score(EVAL_NONE),
                             depth, tb_bound, ply);
                    return tb_score;
                }

                if (is_pv && tb_bound == BOUND_LOWER) {
                    tb_floor = tb_score;
                    alpha    = std::max(alpha, tb_score);
                } else if (is_pv) {
                    tb_ceiling = tb_score;
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // INTERNAL ITERATIVE REDUCTIONS (IIR)
    // -------------------------------------------------------------------------
    // When we reach a PV node or an expected cut node at a reasonable depth
    // without a TT move, the first move of the move ordering is essentially
    // a guess (no TT hint) -- and at those nodes the first move is the one
    // that counts: a PV node gives it the open window, a cut node expects it
    // to fail high. Searching it at full depth wastes nodes -- the resulting
    // score and PV are likely poor anyway. Reduce the depth by 1 so the
    // subsequent search produces a better TT move that future iterations can
    // exploit.
    //
    // Not at expected all nodes (non-PV, cut_node false): every move is
    // searched there anyway, so the order matters less. The cut nodes carry
    // most of the reductions: with principal variation search few nodes are
    // PV nodes, and the zero-window searches start at expected cut nodes.
    //
    // Guards: not in check (in_check forces full search anyway), depth >=
    // IIR_MIN_DEPTH, 3 (below that the savings are minimal), no TT move
    // (with one, ordering is fine), a PV node or an expected cut node. No
    // TT move covers no entry at all, an entry without a move -- a
    // fail-low, a quiescence result or a tablebase answer for which the TT
    // kept no move -- and one whose move cannot be played here (a
    // collision, set aside above): none gives the ordering a hint.
    //
    // Never at the root of a MultiPV line after the first (partial_root):
    // its depth is the iteration's, which its info line gives.
    if ((is_pv || cut_node) && !in_check && depth >= IIR_MIN_DEPTH
        && tt_move == MOVE_NONE && !partial_root) {
        depth--;
        PROFILE_COUNT(IIR);
    }

    // -------------------------------------------------------------------------
    // STATIC EVALUATION (always, with the TT as cache and refiner)
    // -------------------------------------------------------------------------
    // Every non-check node has a static evaluation now -- not just the
    // shallow ones where pruning fires. Built in three steps:
    //
    //   1. The raw evaluation: the TT entry's eval field, when this
    //      position was stored before (a plain cache, one evaluate() saved
    //      on every such hit), or evaluate(board, eval_ctx_) otherwise.
    //   2. The evaluation in use: the raw value plus its correction
    //      (correction(), all seven tables; see search.h), which
    //      eval_in_use() clamps below the decisive scores. Kept as
    //      corrected_eval: the correction tables learn against it.
    //   3. Refinement: a usable TT *score* bound tightens the eval -- a
    //      LOWER bound above it raises it, an UPPER bound below it lowers
    //      it. The search knew better than the bare eval; use that.
    //
    // The result feeds RFP, razoring, the null move (its gate and its
    // reduction), ProbCut's gate and futility, and goes to
    // eval_stack_[ply] for the improving flag. The raw evaluation of step 1
    // is stored back with this node's TT entry, so future visits skip the
    // evaluate() call. In check there is no meaningful static eval:
    // EVAL_NONE is recorded.
    Score static_eval    = 0;
    Score raw_eval       = Score(EVAL_NONE);
    Score corrected_eval = 0;
    bool  can_prune      = !in_check && ply > 0;
    if (!in_check) {
        raw_eval       = (tt_hit && tt_data.eval != EVAL_NONE)
                       ? tt_data.eval
                       : evaluate(board, eval_ctx_);
        corrected_eval = eval_in_use(raw_eval + correction(board, ply, true));
        static_eval    = corrected_eval;

        if (tt_hit) {
            BoundType tb = tt_data.bound;
            Score     ts = score_from_tt(tt_data.score, ply);
            if (   (tb == BOUND_LOWER && ts > static_eval)
                || (tb == BOUND_UPPER && ts < static_eval))
                static_eval = ts;
        }
        eval_stack_[ply] = static_eval;
    } else {
        eval_stack_[ply] = Score(EVAL_NONE);
    }

    // What this node's TT entry will carry as its eval: the raw evaluation
    // (EVAL_NONE in check) -- never the evaluation in use, which is derived
    // from it on every visit with the correction of the moment, nor the
    // refined-or-searched score, which has its own field.
    const Score stored_eval = raw_eval;

    // Improving: our position has been getting better since our previous
    // move (two plies up). Conservative default when either node was in
    // check. Modulates RFP, move-level futility, LMP and LMR below.
    bool improving = !in_check
                  && ply >= 2
                  && eval_stack_[ply - 2] != Score(EVAL_NONE)
                  && static_eval > eval_stack_[ply - 2];

    // -------------------------------------------------------------------------
    // REVERSE FUTILITY PRUNING (RFP) / Static Null Move Pruning
    // -------------------------------------------------------------------------
    // At shallow depths, if the static evaluation is so far above beta that
    // even a significant score drop would not bring it below beta, return
    // immediately. This is like a cheaper version of NMP that does not require
    // a null move search -- just a static eval comparison.
    //
    // Guards: not in check, not at root, not at a PV node, shallow depth
    // (1 to RFP_MAX_DEPTH, 4). A PV node's score is the principal
    // variation's own, which a static evaluation does not stand in for;
    // with principal variation search PV nodes are few, so leaving them out
    // costs little.
    // Margin: RFP_MARGIN, 83 cp per depth level (332 at depth 4), less
    // RFP_IMPROVING_BONUS when improving.
    if (can_prune && !is_pv && depth <= RFP_MAX_DEPTH
        && static_eval - (RFP_MARGIN * depth
                          - (improving ? RFP_IMPROVING_BONUS : 0)) >= beta)
    {
        PROFILE_COUNT(RFP_CUTS);
        LOG_PRUNING(REVERSE_FUTILITY);
        return static_eval;
    }

    // -------------------------------------------------------------------------
    // RAZORING
    // -------------------------------------------------------------------------
    // The dual of RFP. At very shallow depths, if static_eval is so far below
    // alpha that even a generous margin doesn't bring it close, drop directly
    // into quiescence to verify. If the quiescence score also fails to reach
    // alpha, the position is genuinely losing and we can return that score
    // without doing the full search. Saves the cost of expanding all moves
    // when no quiet move is likely to recover.
    //
    // Restricted to non-PV nodes: at PV nodes we cannot afford to mistakenly
    // skip the full search, since those nodes determine the principal
    // variation. The is_pv check uses the dynamically-detected window width
    // (beta - alpha > 1 means PV).
    //
    // Guards: not in check, not at root, depth in [1, RAZOR_MAX_DEPTH=2],
    // non-PV, and the can_prune precondition (which requires static_eval to
    // be valid -- it was computed only when can_prune is true).
    if (can_prune && !is_pv && depth <= RAZOR_MAX_DEPTH) {
        Score margin = RAZOR_MARGIN * depth;
        if (static_eval + margin < alpha) {
            // Verify with a zero-window quiescence check. If qsearch also
            // confirms the eval is below alpha by the margin, the position
            // is unlikely to recover -- return the qsearch score.
            // The verification window is [alpha - margin, alpha - margin + 1]:
            // a zero window centered on the threshold. The node is not in
            // check (can_prune).
            PROFILE_COUNT(RAZOR_TRIES);
            Score q = quiescence(board,
                                 alpha - margin, alpha - margin + 1, ply,
                                 false);
            if (q + margin <= alpha) {
                PROFILE_COUNT(RAZOR_CUTS);
                LOG_PRUNING(RAZORING);
                return q;
            }
        }
    }

    // -------------------------------------------------------------------------
    // NULL MOVE PRUNING (NMP)
    // -------------------------------------------------------------------------
    // Idea: if we pass the turn entirely (make a "null move") and the resulting
    // position still scores >= beta at a shallower depth, the position is so
    // strong that beta is almost certainly exceeded in the real search too.
    // We prune immediately and return beta (a lower bound on the true score),
    // unless the null search's score is a mate or a tablebase result (below).
    //
    // The null move search uses a zero window (-beta, -beta+1): we only need
    // to detect a beta cutoff, not measure the exact score.
    //
    // Guards -- NMP is disabled when:
    //   1. do_null == false: the previous move was already a null move.
    //      Two consecutive null moves (passes) is unsound and causes the
    //      search to loop. do_null is set to false for the recursive call.
    //   2. in_check: passing while in check is illegal and the zugzwang
    //      argument breaks down -- any move might be forced.
    //   3. ply == 0: we never prune at the root; root_best_move_ must be
    //      set from the actual move loop.
    //   4. depth < NMP_MIN_DEPTH: at shallow depths the cost of the reduced
    //      search is not worth the potential pruning benefit.
    //   5. No non-pawn material: in positions with only pawns and kings,
    //      zugzwang is common -- passing the move can be genuinely terrible.
    //      We check that the side to move has at least one piece beyond pawns
    //      and king before allowing NMP.
    //   6. A PV node: as for reverse futility above, its score is the
    //      principal variation's own, which a reduced search after a pass
    //      does not stand in for.
    //   7. The static evaluation is below beta: a pass that still fails
    //      high is then rare, and every try pays for a reduced search. The
    //      evaluation is the refined one (above), so a TT bound that puts
    //      the node below beta stops the try too.
    if (   do_null
        && !in_check
        && !is_pv
        && ply > 0
        && depth >= NMP_MIN_DEPTH
        && static_eval >= beta
        && (board.by_color[board.side_to_move]
            & ~board.pieces[PAWN]
            & ~board.pieces[KING]))
    {
        // static_eval is this node's: not in check, so it was computed.
        // The reduction beyond the move itself grows with the depth and
        // with the evaluation's margin over beta (search.h); guard 7 keeps
        // the margin's term at 0 or above.
        const int null_reduction =
            NMP_REDUCTION + depth / NMP_DEPTH_DIVISOR
            + std::min(NMP_EVAL_REDUCTION_MAX,
                       (static_eval - beta) / NMP_EVAL_DIVISOR);
        // The null search's depth: the -1 accounts for the move itself (like
        // any other recursive call) and -null_reduction is what makes NMP
        // efficient; a shallow node's null search goes to quiescence.
        const int null_depth = std::max(0, depth - 1 - null_reduction);
        PROFILE_COUNT(NMP_TRIES);
        PROFILE_ADD(NMP_PLIES, depth - 1 - null_depth);
        board.make_null_move();
        // The child's TT bucket, asked for now so that the child finds it
        // in cache when it probes (prefetch(), tt.h).
        TT.prefetch(board.hash);
        // do_null=false prevents the child node from making another null move.
        // The child is expected to be of the type opposite to this node's
        // (!cut_node), as for any zero-window search of a move. It is not
        // in check (in_check false): its side to move is the opponent, whose
        // king the move that led to this node left unattacked -- the
        // legality test saw to it, and the pass changes no piece.
        Score null_score = -negamax(board, -beta, -beta + 1, null_depth,
                                    ply + 1, false, false, MOVE_NONE,
                                    !cut_node);
        board.unmake_null_move();

        if (abort_search_) return 0;

        // If even with a free move the opponent cannot beat beta, we prune.
        // We do not update the TT here: the null move score is not a reliable
        // bound on the true score of this position (it was searched with a
        // reduced depth and a free move for the opponent).
        //
        // A decisive null score -- a mate or a tablebase result -- does not
        // cut: the node goes on with its search, as when the null search
        // fails low. That score belongs to the position after a pass, and it
        // may exist only because the pass hands the opponent the move -- a
        // zugzwang, the case the argument at the top of this section does
        // not cover. The test also keeps the cut from returning a mate or a
        // tablebase win for this side: when beta is one, any null score that
        // reaches it is decisive too. Such a beta -- the edge of an
        // aspiration window can sit in that range -- would reach the root as
        // a mate or a tablebase result that no line has.
        if (null_score >= beta && !is_decisive_score(null_score)) {
            PROFILE_COUNT(NMP_CUTS);
            LOG_PRUNING(NULL_MOVE);
            return beta;
        }
    }

    // -------------------------------------------------------------------------
    // PROBCUT
    // -------------------------------------------------------------------------
    // The capture-side mirror of null-move pruning: if a SHALLOW search of
    // a sound capture already beats beta by a solid margin (pcbeta), the
    // full-depth search will almost surely fail high too -- cut now and
    // return the bound. Unblocked by the static-eval channel: the eval
    // gate costs nothing and keeps the attempt to nodes plausibly failing
    // high; the TT veto skips it when a deep-enough entry already answered
    // that we sit below the target. Candidates are the captures and queen
    // promotions that do not lose material, from the same CapturePicker
    // quiescence uses (movepick.h), best first by MVV-LVA; the first one
    // whose reduced search reaches pcbeta returns immediately. The cutoff
    // is stored one ply deeper than the reduced search went (pc_depth + 1:
    // worth more than the reduced search, less than the full one) under
    // the exclusion guard, like every store in this function; the excluded
    // move itself is invisible here too. The TT veto asks for that same
    // depth.
    if (   can_prune
        && !is_pv
        && depth >= PC_MIN_DEPTH
        && !is_decisive_score(beta))
    {
        const Score pcbeta   = beta + PC_MARGIN;
        // The depth of the reduced searches, 1 at least (search.h).
        const int   pc_depth = depth - PC_REDUCTION;
        if (   static_eval + PC_EVAL_GATE >= beta
            && !(tt_hit
                 && tt_data.depth >= pc_depth + 1
                 && score_from_tt(tt_data.score, ply) < pcbeta))
        {
            PROFILE_COUNT(PROBCUT_TRIES);

            // The picker already leaves out the captures that lose material
            // (static exchange evaluation); only the excluded move of a
            // singular verification is skipped here.
            CapturePicker pc_picker(board);
            Move pm;
            while ((pm = pc_picker.next()) != MOVE_NONE) {
                if (pm == excluded_[ply])
                    continue;

                board.make_move(pm);
                // The child's TT bucket, asked for at once (prefetch(), tt.h).
                TT.prefetch(board.hash);
                if (board.is_attacked(board.king_square(~board.side_to_move),
                                      board.side_to_move)) {
                    board.unmake_move(pm);
                    continue;
                }
                // A zero-window search of a move: the child is expected to be
                // of the type opposite to this node's (!cut_node). Whether it
                // is in check is tested once, for the call.
                Score s = -negamax(board, -pcbeta, -pcbeta + 1, pc_depth,
                                   ply + 1, board.in_check(), true, pm,
                                   !cut_node);
                board.unmake_move(pm);

                // An aborted search's score means nothing: leave before it
                // is compared, stored or returned.
                if (abort_search_) return 0;

                if (s >= pcbeta) {
                    PROFILE_COUNT(PROBCUT_CUTS);
                    LOG_PRUNING(PROBCUT);
                    if (excluded_[ply] == MOVE_NONE)
                        tt_store(board.hash, pm, s, stored_eval,
                                 pc_depth + 1, BOUND_LOWER, ply);
                    return s;
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // SINGULAR EXTENSIONS
    // -------------------------------------------------------------------------
    // When the TT already knows this node's best move to serious depth with
    // a usable bound, ask the singular question: is it the ONLY good move?
    // Verify by re-searching THIS node with that move excluded, at reduced
    // depth, against a null window just below the TT score. If everything
    // else fails low, the TT move is singular and earns one extra ply --
    // depth concentrated exactly where the tree is actually decided.
    //
    // The verification is a re-search of this same node (same ply, same
    // board, same side to move -- note the call is NOT negated), running
    // under excluded_[ply]: the TT cutoff is skipped (it would answer with
    // the very entry being questioned), nothing is stored (a world without
    // the best move must not pollute the real entry), and the move loop
    // hides the excluded move before counting legals -- so a node whose
    // only legal move is the excluded one finds none and scores as a node
    // without legal moves (CHECKMATE AND STALEMATE below). In check that is
    // a mate score, which fails the verification low: the only move is
    // singular. Out of check it is a stalemate, 0, which fails low only
    // when the verification's bound (sbeta below) is above 0; at 0 or below
    // it fails high and the only move is judged not singular -- a known
    // flaw, left as it is until a fix is measured on its own. The
    // verification otherwise runs under the node's normal machinery,
    // including the TT-cached eval, which is a property of the position
    // and remains valid here. Placed after all early-return pruning so a
    // node that RFP/razoring/NMP resolves never pays for a verification.
    int singular_ext = 0;
    if (   ply > 0
        && depth >= SE_MIN_DEPTH
        && excluded_[ply] == MOVE_NONE
        && tt_hit
        && tt_move != MOVE_NONE
        && tt_data.depth >= depth - 3
        && tt_data.bound != BOUND_UPPER)
    {
        Score se_tt_score = score_from_tt(tt_data.score, ply);
        if (!is_decisive_score(se_tt_score)) {
            Score sbeta  = se_tt_score - SE_MARGIN * depth;
            int   sdepth = (depth - 1) / 2;

            PROFILE_COUNT(SINGULAR_TRIES);
            excluded_[ply] = tt_move;
            // The same node searched again: the same expected type, and the
            // same position, in check or not.
            Score s = negamax(board, sbeta - 1, sbeta, sdepth,
                              ply, in_check, do_null, prev_move, cut_node);
            excluded_[ply] = MOVE_NONE;

            // An aborted search's score means nothing: leave before it
            // decides the extension, as the null move and ProbCut do.
            if (abort_search_) return 0;

            // The verification searched this same node, at this same ply,
            // and built its line there: when it fails high -- the TT move is
            // not singular --, pv_length_[ply] is left at the length of the
            // refutation it found with that move excluded. That line is not
            // this node's. The node's own search starts below, and if no
            // move of it raises alpha nothing writes pv_length_[ply] again:
            // the parent, for which this node's result is then a new best,
            // would append the leftover to its own line.
            pv_length_[ply] = 0;

            if (s < sbeta) {
                singular_ext = 1;
                PROFILE_COUNT(SINGULAR_EXTENSIONS);
            }
        }
    }

    // -------------------------------------------------------------------------
    // MOVE SEARCH
    // -------------------------------------------------------------------------
    // Look up the countermove for the opponent's previous move (prev_move),
    // i.e. the move that previously refuted the same prev_move at this slot
    // of the countermoves_ table, once per node, for the move picker.
    //
    // When prev_move is MOVE_NONE (root, or after a null move) there is no
    // refutation to look up; countermove stays MOVE_NONE and the picker's
    // countermove stage hands out nothing.
    Move countermove = MOVE_NONE;
    // Continuation-history row for this node: conthist_[prev_piece][prev_to],
    // computed once here (same pattern as the countermove lookup) and passed
    // to the move picker, which scores the quiet moves with it. Null at the
    // root and after a null move -- no previous move to condition on. The
    // same row is reused by the cutoff update below.
    int (*ch_row)[64] = nullptr;
    if (prev_move != MOVE_NONE) {
        Piece  prev_piece = board.piece_at(to_sq(prev_move));
        Square prev_to    = to_sq(prev_move);
        countermove       = countermoves_[prev_piece][prev_to];
        ch_row            = conthist_[prev_piece][prev_to];
    }

    // The move picker (movepick.h) hands out this node's moves one at a
    // time, best first: the TT move, the good captures, the two killers,
    // the countermove, the quiet moves by history, the bad captures, the
    // underpromotions. Each stage is generated only when the loop reaches
    // it, so a node that cuts off early never generates the rest. The
    // killers and the countermove come from tables shared across positions;
    // the picker checks that they are pseudo-legal quiet moves here. In
    // check, the generated stages hold only the evasions (movepick.h).
    MovePicker picker(board, in_check, tt_move, killers_[ply][0],
                      killers_[ply][1], countermove,
                      history_[board.side_to_move], ch_row);

    int   legal_count = 0;
    Move  best_move   = MOVE_NONE;
    Score best_score  = -SCORE_INFINITE;

    // The bound of move-level futility pruning (see the loop below): the
    // static eval plus the margin for this depth, what a quiet move pruned
    // there is taken to score at most. The same for every move of the node,
    // so it is computed once; nothing reads it in check, where the pruning
    // never applies.
    const Score futility_value = static_eval + FUTILITY_MARGIN_BASE
                               + FUTILITY_MARGIN * depth
                               + (improving ? FUT_IMPROVING_BONUS : 0);

    // Quiet moves searched at this node without producing a cutoff, recorded
    // so the history malus can be applied if a later quiet does cut. Pruned
    // and illegal moves never reach the recording point, so only genuinely
    // searched quiets are penalized.
    Move quiets_tried[QUIETS_TRIED_CAP];
    int  quiets_tried_n = 0;

    Move m;
    while ((m = picker.next()) != MOVE_NONE) {
        // Singular verification: the excluded move is invisible to this
        // loop -- skipped before legality and before legal_count, so an
        // only-move node sees zero legal moves and returns a mate or a
        // stalemate score (see the singular extension above: out of check
        // the stalemate's 0 can fail the verification high).
        if (m == excluded_[ply])
            continue;

        // A root the tablebases ranked (TABLEBASES AT THE ROOT, go()): only
        // the moves of the best rank are searched there, by every thread,
        // and the others are skipped the same way, uncounted. So are, for a
        // MultiPV line after the first, the root moves the lines before it
        // took (root_line_taken(); none for the first line).
        if (ply == 0
            && (!pool_.root_move_allowed(m) || root_line_taken(m)))
            continue;

        // LMR eligibility: checked BEFORE make_move so piece_at(to_sq(m))
        // correctly identifies captures (after make_move the captured piece
        // is gone and the square holds the moving piece instead).
        // Castling is no capture, though in Chess960 the square its king
        // lands on may hold the castling rook.
        bool is_capture = (   board.piece_at(to_sq(m)) != NO_PIECE
                           && move_type(m) != CASTLING)
                       || (move_type(m) == EN_PASSANT);
        bool is_killer  = (m == killers_[ply][0]) || (m == killers_[ply][1]);

        // The move's history, read here too, while the moving piece is still
        // on its from-square: butterfly plus this node's continuation entry,
        // the sum the move picker orders the quiet moves by. Late move
        // reductions adjust by it; captures and promotions, which they do
        // not reduce, keep 0.
        const bool is_quiet = !is_capture && move_type(m) != PROMOTION;
        int quiet_history = 0;
        if (is_quiet) {
            quiet_history = history_[board.side_to_move][from_sq(m)][to_sq(m)];
            if (ch_row != nullptr)
                quiet_history += ch_row[board.piece_at(from_sq(m))][to_sq(m)];
        }

        // -------------------------------------------------------------------
        // LATE MOVE PRUNING (LMP)
        // -------------------------------------------------------------------
        // After enough legal moves have been searched at shallow depth in
        // non-PV nodes, the quiet moves still to come are unlikely to
        // discover anything the earlier ones missed. Skip them entirely.
        //
        // Guards:
        //   - depth in [1, LMP_MAX_DEPTH]: deeper nodes need more thorough search.
        //   - !is_pv: PV nodes always search every move (we need exact scores).
        //   - !in_check: when in check, every legal move is potentially
        //     critical (escaping check is mandatory; cannot prune late ones).
        //   - !is_capture, no promotion, !is_killer: only quiet, non-killer
        //     moves are eligible. Captures and promotions can be tactical;
        //     killers already proved their worth and deserve a search.
        //   - legal_count >= LMP_TABLE[depth], or two thirds of that entry
        //     when the node is not improving: enough moves have been
        //     searched to make searching more quiet ones unproductive.
        //     legal_count counts every legal move searched, of any kind,
        //     not the quiet ones alone. No threshold is below 1 (the
        //     static_assert at LMP_TABLE), so at least one move has been
        //     searched and pruning the rest cannot be read as a checkmate.
        //   - best_score > -SCORE_TB_WIN_MIN: the moves searched so far have
        //     found a line that does not lose by force. While every one of
        //     them has been mated (or lost by the tablebases), the quiet moves
        //     still to come are the defenses: pruning them would return a mate
        //     against that no search proved, and the TT would keep it.
        //   - at depth LMP_SPARE_CHECKS_MAX_DEPTH or less (search.h), the
        //     move gives no check. Tested last, as the costliest: the picker
        //     computes the check information when it is first asked.
        //
        // Once a quiet move is pruned here, every later quiet move would be
        // too -- every later one that gives no check, where checks are
        // spared. The guards depend only on the node, except legal_count and
        // best_score, which only grow, is_killer -- and no later quiet move
        // is a killer: the picker hands out the killers before the
        // countermove and the other quiet moves -- and whether the move
        // gives check.
        // So the picker is told to stop producing the quiet moves that
        // would be pruned (skip_quiets()), every one or every one but the
        // checks, instead of handing them out only for them to be pruned.
        // The bad captures and the underpromotions still follow. The move
        // pruned here is the first: the pruning log (FACON_DEBUG builds)
        // records it, made and unmade for that alone.
        const bool spare_checks = depth <= LMP_SPARE_CHECKS_MAX_DEPTH;
        if (   !is_pv
            && !in_check
            && depth >= 1 && depth <= LMP_MAX_DEPTH
            && legal_count >= (improving ? LMP_TABLE[depth]
                                         : (2 * LMP_TABLE[depth]) / 3)
            && !is_capture
            && move_type(m) != PROMOTION
            && !is_killer
            && best_score > -SCORE_TB_WIN_MIN
            && !(spare_checks && picker.gives_check(m)))
        {
            // Once per node at most: no quiet move this test could prune is
            // handed out after skip_quiets().
            PROFILE_COUNT(LMP_NODES);
            LOG_SKIPPED_MOVE(LATE_MOVE_PRUNING, false);
            picker.skip_quiets(spare_checks);
            continue;  // skip move entirely; do not even make_move
        }

        board.make_move(m);

        // The child's TT bucket, asked for as soon as its key is known: the
        // legality test, the pruning below and the child's own first checks
        // run while it comes from memory, and the child's probe finds it in
        // cache (prefetch(), tt.h). A move pruned or illegal after all
        // wastes one prefetch.
        TT.prefetch(board.hash);

        // Legality check via make/unmake: instead of copying the entire Board
        // (~33 KB, dominated by its 1024-entry history array) in is_legal(),
        // we make the move on the real board and check if our king is left in
        // check. If illegal, unmake and skip.
        // After make_move, side_to_move has flipped -- our king (the side that
        // just moved) is ~side_to_move, and the attacker is side_to_move.
        if (board.is_attacked(board.king_square(~board.side_to_move),
                              board.side_to_move)) {
            board.unmake_move(m);
            continue;
        }

        // Whether the move gives check -- the opponent, now to move, in
        // check: tested once, here, for everything below that asks (the
        // futility pruning, the reduction, the pruning log) and for the
        // child, which every search of it receives (in_check) instead of
        // testing again.
        const bool gives_check = board.in_check();

        // Move-level futility pruning: up to depth FUTILITY_MAX_DEPTH, if the
        // static eval plus a margin -- FUTILITY_MARGIN_BASE plus
        // FUTILITY_MARGIN per ply, and FUT_IMPROVING_BONUS more when
        // improving (search.h): futility_value, above -- is still at or
        // below alpha, quiet moves are unlikely to raise alpha. Skip them to
        // save search time. Only applied to non-captures, non-promotions,
        // when not in check, after at least one legal move has been searched
        // (to detect checkmate/stalemate correctly), and never to a move that
        // gives check: a check can mate, or force a reply, and the static
        // eval sees neither. Nor while the best score so far is a decisive
        // loss: when every move searched has been mated (or lost by the
        // tablebases), the quiet moves left are the defenses, and pruning
        // them would return a mate against that no search proved, which the
        // TT would keep. The move is already made, so gives_check tells.
        //
        // legal_count counts the legal moves searched, so it is raised only
        // after this test: a move pruned here is not counted, like a move
        // LMP prunes.
        //
        // Once it prunes a quiet move it would prune every later one that
        // gives no check: the guards depend only on the node, legal_count,
        // alpha and best_score, and those three only grow. So the picker keeps
        // only the quiet moves that give check (skip_quiets(true)), sparing
        // the make/unmake of the others -- which changes no decision, since
        // they would not have been counted. The move pruned here is the
        // first: the pruning log (FACON_DEBUG builds) records it, made,
        // before it is unmade.
        //
        // The pruned moves are taken to score no more than futility_value,
        // so the node can claim no less: best_score rises to it. Fail-soft,
        // the node returns -- and stores, as an upper bound when it fails
        // low -- the best it found, and without this a fail-low could report
        // the lower score of the moves it did search, a bound the pruning
        // does not support. futility_value is at or below alpha, so the node
        // still fails low unless a later move raises alpha; and best_score
        // only grows, so the argument above for the later quiet moves holds.
        if (   can_prune
            && depth <= FUTILITY_MAX_DEPTH
            && legal_count >= 1
            && !is_capture
            && move_type(m) != PROMOTION
            && futility_value <= alpha
            && best_score > -SCORE_TB_WIN_MIN
            && !gives_check)
        {
            LOG_SKIPPED_MOVE(FUTILITY, true);
            best_score = std::max(best_score, futility_value);
            board.unmake_move(m);
            // Once per node at most, as LMP above: only quiet checks follow.
            PROFILE_COUNT(FUTILITY_NODES);
            PROFILE_COUNT_IF(is_pv, FUTILITY_NODES_PV);
            picker.skip_quiets(true);
            continue;
        }

        legal_count++;
        PROFILE_COUNT(MOVES_SEARCHED);

        // currmove: at the root, emit which move is being explored and its
        // position in the ordered list. Standard UCI fields -- GUIs display
        // this in a dedicated panel. Not emitted at depth 1 (too fast to
        // be meaningful), in inner nodes (ply > 0), or before 2 seconds of
        // search elapsed (suppressing the high-frequency currmove spam at
        // shallow depths reduces stdout pressure on the GUI's pipe reader
        // without losing useful information -- by 2s into the search the
        // depth is typically deep enough that each move takes long enough
        // to be worth reporting). The main thread's alone: the helpers print
        // nothing.
        if (ply == 0 && index_ == 0 && current_depth_ > 1) {
            int64_t now = TM.elapsed_ms();
            if (now >= 2000) {
                std::cout << "info depth "       << current_depth_
                          << " currmove "        << board.move_to_uci(m)
                          << " currmovenumber "  << legal_count
                          << "\n" << std::flush;
                // Note: last_heartbeat_ms_ is NOT updated here -- currmove
                // lines fire at high frequency and must not suppress the
                // heartbeat during long iterations.
            }
        }

        // -------------------------------------------------------------------
        // LATE MOVE REDUCTIONS (LMR)
        // -------------------------------------------------------------------
        // A quiet move searched late -- after LMR_MIN_MOVES legal moves,
        // LMR_MIN_MOVES_PV at a PV node -- at depth LMR_MIN_DEPTH or more is
        // searched first at a reduced depth (step 1 below), at a node in
        // check too: its quiet evasions are reduced like any other quiet
        // move, and such a node, with no static evaluation, counts as not
        // improving. The reduction: the table's entry for this depth and move
        // number, adjusted by what the node and the move say (search.h) --
        // less at a PV node, more at an expected cut node and when the
        // position is not improving, less for a killer or the countermove,
        // less for a move that gives check (gives_check, above), and less or
        // more by the move's history. A move whose reduction comes to 0 or
        // less is searched at full depth.
        //
        // The table's row is the depth up to MAX_PLY - 1, its last: the
        // iterations stop at that depth, but the extensions (check,
        // singular) can take a node past it -- at the last iterations, which
        // a position the tablebases settle reaches in milliseconds.
        int lmr_reduction = 0;
        if (   is_quiet
            && depth >= LMR_MIN_DEPTH
            && legal_count > (is_pv ? LMR_MIN_MOVES_PV : LMR_MIN_MOVES))
        {
            lmr_reduction = LMR_table[std::min(depth, MAX_PLY - 1)][legal_count];
            if (is_pv)
                lmr_reduction -= LMR_PV_ADJ;
            if (cut_node)
                lmr_reduction += LMR_CUT_NODE_ADJ;
            if (!improving)
                lmr_reduction += LMR_NOT_IMPROVING_ADJ;
            if (is_killer || m == countermove)
                lmr_reduction -= LMR_KILLER_ADJ;
            if (gives_check)
                lmr_reduction -= LMR_CHECK_ADJ;
            lmr_reduction -= std::clamp(quiet_history / LMR_HISTORY_DIVISOR,
                                        -LMR_HISTORY_MAX_ADJ,
                                         LMR_HISTORY_MAX_ADJ);
        }
        const bool do_lmr = lmr_reduction > 0;

        // -------------------------------------------------------------------
        // PRINCIPAL VARIATION SEARCH
        // -------------------------------------------------------------------
        // A PV node searches its first move with the open window: the move
        // is expected to be the best, and its score sets alpha. Every other
        // move -- and every move of a non-PV node, whose window is zero
        // anyway -- is searched with a zero window (alpha, alpha + 1), which
        // only asks whether it beats alpha: a cheaper search, since a zero
        // window cuts more and its nodes are non-PV nodes, which prune more.
        //
        // The steps, each one taken only if the one before beat alpha:
        //   1. a late quiet move (do_lmr) is searched at a reduced depth,
        //      any other move at full depth, both with the zero window;
        //   2. a reduced move again at full depth, with the zero window --
        //      or one ply deeper or shallower, or not at all, by how far its
        //      reduced score beat the best one so far (see below);
        //   3. at a PV node, the move again with the open window, for its
        //      exact score: the zero window gave only a bound.
        // A move stops at the first step it fails: it does not beat alpha.
        // Step 3 also takes a move whose zero-window score reached beta: the
        // zero-window search prunes more, and the open window confirms the
        // cutoff before it ends a PV node.
        //
        // The children's node types (cut_node, search.h): the open window
        // makes a PV node; a reduced search expects its move to fail low
        // here, so the child to fail high, a cut node; any other zero-window
        // search expects a cut node below a PV node or an expected all node,
        // and an all node below a cut node (!cut_node).
        //
        // Singular extension: a TT move that proved singular (see the
        // verification above) searches one ply deeper. m == tt_move can only
        // hold for the first legal move -- the picker hands the TT move out
        // first and every move once -- and do_lmr is impossible there
        // (legal_count == 1). The guard also covers a TT move that turned
        // out illegal on make: the first legal is then a different move and
        // gets no extension.
        //
        // prev_move is m in every call -- the move just played; the child
        // uses it to look up its countermove for ordering -- and in_check is
        // gives_check, tested once above.
        const int new_depth = depth - 1 + ((singular_ext && m == tt_move) ? 1 : 0);
        Score score;
        if (is_pv && legal_count == 1) {
            score = -negamax(board, -beta, -alpha, new_depth,
                             ply + 1, gives_check, true, m, false);
        } else {
            if (do_lmr) {
                // The reduced depth, at least 1: a reduced search never drops
                // into quiescence (depth == 0). From depth 3 it stays below
                // new_depth (depth - 1 here: only the TT move is extended,
                // and it is the first move, never reduced); at depth 2, the
                // shallowest LMR acts at, the floor keeps it at new_depth,
                // and no ply comes off (LMR_MIN_DEPTH, search.h).
                int reduced_depth = std::max(1, depth - 1 - lmr_reduction);

                // The plies actually taken off: the floor above can make
                // them fewer than the reduction.
                PROFILE_COUNT(LMR_REDUCED);
                PROFILE_ADD(LMR_PLIES, depth - 1 - reduced_depth);
                score = -negamax(board, -alpha - 1, -alpha, reduced_depth,
                                 ply + 1, gives_check, true, m, true);

                // A reduced move that failed low is judged no better than
                // alpha: the decision goes to the pruning log (FACON_DEBUG
                // builds), under a kind named for what adjusted its
                // reduction.
                LOG_REDUCTION(score <= alpha,
                              reduction_kind(is_pv,
                                             is_killer || m == countermove,
                                             gives_check, quiet_history,
                                             cut_node, improving));

                if (score > alpha) {
                    PROFILE_COUNT(LMR_RESEARCHES);
                    PROFILE_COUNT_IF(is_pv, LMR_RESEARCHES_PV);
                    // Step 2's depth: full, one ply more for a move whose
                    // reduced score beat the best one so far by a wide
                    // margin, one ply less for one that barely did
                    // (search.h). best_score holds the first move's score
                    // at least: no move is reduced before it.
                    int research_depth = new_depth;
                    if (score > best_score + LMR_DEEPER_MARGIN
                                + LMR_DEEPER_MARGIN_PER_PLY * new_depth) {
                        research_depth++;
                        PROFILE_COUNT(LMR_DEEPER);
                    } else if (score < best_score + LMR_SHALLOWER_MARGIN_PER_PLY
                                                  * new_depth) {
                        research_depth--;
                        PROFILE_COUNT(LMR_SHALLOWER);
                    }
                    // One ply shallower can be no deeper than the reduced
                    // search, whose score then stands.
                    PROFILE_COUNT_IF(research_depth <= reduced_depth,
                                     LMR_NOT_RESEARCHED);
                    if (research_depth > reduced_depth)
                        score = -negamax(board, -alpha - 1, -alpha,
                                         research_depth, ply + 1,
                                         gives_check, true, m, !cut_node);
                }
            } else {
                PROFILE_COUNT_IF(is_pv, PVS_SCOUTS);
                score = -negamax(board, -alpha - 1, -alpha, new_depth,
                                 ply + 1, gives_check, true, m, !cut_node);
            }

            // Not after an abort: the score is no answer, and the search
            // unwinds below.
            if (is_pv && score > alpha && !abort_search_) {
                PROFILE_COUNT(PVS_RESEARCHES);
                score = -negamax(board, -beta, -alpha, new_depth,
                                 ply + 1, gives_check, true, m, false);
                PROFILE_COUNT_IF(score <= alpha, PVS_RESEARCH_LOWS);
            }
        }
        board.unmake_move(m);

        // If aborted mid-child, unwind without storing anything.
        // Storing a score from an incomplete search would pollute the TT and
        // cause the next search to make decisions based on garbage results.
        if (abort_search_) return 0;

        // A loss the tables proved (TABLEBASES, above): no move is worth
        // more. SCORE_INFINITE, so never true, without one.
        if (score > tb_ceiling)
            score = tb_ceiling;

        // At the root: the move an interrupted iteration would play
        // (root_raised_, search.h) stands only while its latest search beat
        // alpha. A search of the iteration searches each root move once,
        // and a fail-low of the aspiration window clears root_raised_, so
        // the move comes up again only in the search that follows a
        // fail-high -- usually first, as the TT's move. Failing low there,
        // it is no longer shown better than the last completed iteration's
        // best, and an iteration interrupted now plays that one, unless
        // another move beats alpha below and takes its place.
        if (ply == 0 && m == root_raised_ && score <= alpha)
            root_raised_ = MOVE_NONE;

        if (score > best_score) {
            best_score = score;
            best_move  = m;

            // At the root (ply 0), record the best move directly.
            // We never do TT early returns at the root, so this is always set
            // from the actual move loop -- guaranteed to be legal in the current
            // position and independent of TT state (always-replace can overwrite
            // the root entry during the search before go() reads it back).
            if (ply == 0) {
                root_best_move_ = m;

                // What the iteration proves, should it be interrupted
                // (root_first_ and root_raised_, search.h): the first root
                // move it completed -- since it began or last failed low --
                // and the last one after it to beat alpha, with its score
                // (its line is copied below, where the root's line is built);
                // the test above strikes that one off when a later search of
                // the iteration finds it below alpha.
                if (root_first_ == MOVE_NONE)
                    root_first_ = m;
                else if (score > alpha) {
                    root_raised_       = m;
                    root_raised_score_ = score;
                }

                // new best: emit only when the move actually changes relative
                // to the previous completed iteration. Without this guard,
                // alpha resets to -INFINITY at the start of each depth, so
                // the first alpha-raise would fire every iteration even for
                // the same move. Also suppressed at depth 1 (no prior best),
                // and in the helpers, which print nothing.
                //
                // And only for a move that beat alpha. A best score at or
                // below alpha proves nothing about its move: it is an upper
                // bound, the fail-soft result of a search that failed low,
                // and while such a score is the best one the iteration
                // itself is failing low.
                // Not for a MultiPV line after the first, whose best is
                // not the root's best (multipv_line_, search.h).
                if (index_ == 0 && current_depth_ > 1 && m != prev_best_move_
                    && score > alpha && multipv_line_ == 0) {
                    int64_t now = TM.elapsed_ms();

                    // Format elapsed time as h:mm:ss,ms for readability at
                    // long time controls (format_time(), timeman.h).
                    char time_buf[32];
                    format_time(time_buf, sizeof(time_buf), now);

                    const std::string score_str = text_score(shown_score(score));
                    const uint64_t nodes = search_nodes();
                    uint64_t nps = (now > 0) ? nodes * 1000 / uint64_t(now) : 0;
                    std::cout << "info string new best: "
                              << board.move_to_san(m)
                              << " " << score_str
                              << " -- move " << legal_count
                              << "/" << root_move_count_
                              << " depth " << current_depth_
                              << " nodes " << nodes
                              << " nps " << nps
                              << " [" << time_buf << "]\n" << std::flush;
                    last_heartbeat_ms_ = now;
                    // new-best is substantive output (a genuinely new best
                    // move was found at the root) so it resets the heartbeat
                    // timer. currmove lines do NOT reset it -- they fire at
                    // high frequency and carry no status info.
                }
            }

            if (score > alpha) {
                alpha = score;

                // Update the triangular PV array.
                // We copy this move into pv_table_[ply][0], then append the
                // child's PV (pv_table_[ply+1]) to build the full line from
                // this ply onward. This only happens when alpha is raised --
                // a move that fails low (score <= alpha) does not belong in
                // the PV even if it is the best move seen so far.
                pv_table_[ply][0] = m;
                for (int j = 0; j < pv_length_[ply + 1]; j++)
                    pv_table_[ply][j + 1] = pv_table_[ply + 1][j];
                pv_length_[ply] = pv_length_[ply + 1] + 1;

                // The line of the move an interrupted iteration would play
                // (root_raised_pv_, search.h), kept apart: the aspiration
                // window's next search clears the root's line as it starts.
                if (ply == 0 && m == root_raised_) {
                    std::copy(pv_table_[0], pv_table_[0] + pv_length_[0],
                              root_raised_pv_);
                    root_raised_pv_length_ = pv_length_[0];
                }

                if (alpha >= beta) {
                    // Profile: the cutoff, the cutting move's place among the
                    // moves searched (legal_count, 1 for the first) and its
                    // kind, tested in the order the picker hands the kinds
                    // out -- so a TT move that captures counts as the TT
                    // move.
                    PROFILE_COUNT(CUTOFFS);
                    PROFILE_COUNT_IF(is_pv, CUTOFFS_PV);
                    PROFILE_ADD(CUTOFF_PLACE_SUM, legal_count);
                    PROFILE_COUNT_AT(
                        SearchProfile::CUTOFF_AT_1 - 1
                        + std::min(legal_count, SearchProfile::CUTOFF_BUCKETS));
                    PROFILE_COUNT_AT(
                          m == tt_move     ? SearchProfile::CUTOFF_BY_TT
                        : is_capture || move_type(m) == PROMOTION
                                           ? SearchProfile::CUTOFF_BY_CAPTURE
                        : is_killer        ? SearchProfile::CUTOFF_BY_KILLER
                        : m == countermove ? SearchProfile::CUTOFF_BY_COUNTER
                        :                    SearchProfile::CUTOFF_BY_QUIET);

                    // Beta cutoff: update move ordering heuristics for quiet moves.
                    // Captures are already well-ordered by MVV-LVA; killers and
                    // history only apply to quiet moves (no capture, no promotion,
                    // no en passant). is_capture was computed before make_move.
                    if (!is_capture && move_type(m) != PROMOTION)
                    {
                        store_killer(m, ply);

                        // History update, two-sided with gravity. The move
                        // that produced the cutoff gets a bonus; every quiet
                        // searched before it at this node (they had their
                        // chance and failed to cut) gets the symmetric malus.
                        // The gravity form pulls entries toward the
                        // +/-HISTORY_MAX asymptote in proportion to how far
                        // they already are, so values never saturate into
                        // indistinguishable clamps and stale entries decay as
                        // new evidence accumulates. delta, HISTORY_BONUS_SCALE
                        // times depth^2, is capped at HISTORY_BONUS_MAX, a
                        // little under a quarter of HISTORY_MAX (reached at
                        // depth 26); any step up to HISTORY_MAX keeps a
                        // single update from overshooting the asymptote. The
                        // multiply runs in 64-bit: entry * delta would not
                        // fit 32 bits with a cap near HISTORY_MAX.
                        int   delta = std::min(HISTORY_BONUS_SCALE * depth * depth,
                                               HISTORY_BONUS_MAX);
                        Color us    = board.side_to_move;

                        int& entry = history_[us][from_sq(m)][to_sq(m)];
                        entry += delta - int(int64_t(entry) * delta / HISTORY_MAX);

                        // Continuation history: same gravity, same delta,
                        // applied to this node's row (ch_row, computed at
                        // the top of the node; null at the root and after a
                        // null move). The board is back in this node's
                        // state here -- m was unmade before the cutoff
                        // bookkeeping -- so piece_at(from_sq()) yields the
                        // moving piece, same as the countermove update
                        // below relies on for prev_move.
                        if (ch_row != nullptr) {
                            int& ce = ch_row[board.piece_at(from_sq(m))][to_sq(m)];
                            ce += delta - int(int64_t(ce) * delta / HISTORY_MAX);
                        }

                        for (int qi = 0; qi < quiets_tried_n; qi++) {
                            Move q  = quiets_tried[qi];
                            int& qe = history_[us][from_sq(q)][to_sq(q)];
                            qe -= delta + int(int64_t(qe) * delta / HISTORY_MAX);
                            if (ch_row != nullptr) {
                                int& cq = ch_row[board.piece_at(from_sq(q))][to_sq(q)];
                                cq -= delta + int(int64_t(cq) * delta / HISTORY_MAX);
                            }
                        }

                        // Countermove update: record m as the refutation of the
                        // opponent's previous move (prev_move). Skip when there
                        // is no prev_move (root or after null move) -- nothing
                        // to refute. The piece-on-prev_move-destination is found
                        // via board.piece_at(to_sq(prev_move)), which gives the
                        // piece in its post-move location (not the piece type,
                        // because the destination square holds the moved piece
                        // after make_move was applied at the parent level).
                        if (prev_move != MOVE_NONE) {
                            Piece prev_piece = board.piece_at(to_sq(prev_move));
                            countermoves_[prev_piece][to_sq(prev_move)] = m;
                        }
                    }

                    // Correction history (search.h): a cutoff is a lower
                    // bound -- the node is worth at least best_score -- so
                    // it says the evaluation was too low only when
                    // best_score is above it, and only then trains. A
                    // capture or a promotion that cuts off wins material
                    // the evaluation was never meant to see, which is not
                    // a miss of the position. Not in check (no static
                    // evaluation), not at a singular verification nor at
                    // the root of a later MultiPV line (partial_root) --
                    // their results leave moves out --, not with a mate or
                    // a tablebase score (no evaluation's business), not
                    // once aborted.
                    if (   !in_check && excluded_[ply] == MOVE_NONE
                        && !partial_root
                        && !is_capture && move_type(m) != PROMOTION
                        && !is_decisive_score(best_score) && !abort_search_
                        && best_score > corrected_eval)
                        update_correction(board, ply,
                                          best_score - corrected_eval, depth);

                    // Store as lower bound: the real score may be even
                    // higher. Not for a result that leaves moves out: a
                    // singular verification's, a later MultiPV line's.
                    if (excluded_[ply] == MOVE_NONE && !partial_root)
                        tt_store(board.hash, best_move, best_score,
                                 stored_eval, depth, BOUND_LOWER, ply);
                    return alpha;
                }
            }
        }

        // Record searched quiets that did not produce a cutoff (the cutoff
        // path returns above and is never recorded). is_capture was computed
        // before make_move; pruned and illegal moves continue before this
        // point and are correctly excluded.
        if (!is_capture && move_type(m) != PROMOTION
            && quiets_tried_n < QUIETS_TRIED_CAP)
            quiets_tried[quiets_tried_n++] = m;
    }

    // -------------------------------------------------------------------------
    // CHECKMATE AND STALEMATE
    // -------------------------------------------------------------------------
    if (legal_count == 0) {
        PROFILE_COUNT(NO_LEGAL_MOVE);
        // in_check, the caller's (see above), tells mate from stalemate.
        return in_check
            ? -SCORE_MATE + ply  // Checkmate: prefer faster mates (lower ply)
            : SCORE_DRAW;        // Stalemate
    }

    // A win the tables proved (TABLEBASES, above): the node is worth at least
    // that, whatever the moves searched reached. -SCORE_INFINITE, so never
    // true, without one.
    if (best_score < tb_floor)
        best_score = tb_floor;

    // -------------------------------------------------------------------------
    // STORE IN TRANSPOSITION TABLE
    // -------------------------------------------------------------------------
    // EXACT if we improved alpha; UPPER if no move improved alpha (all failed
    // low). Against alpha before the tables (orig_alpha): a win the tables
    // raised it to and no move beat is still an exact result.
    // Not for a result that leaves moves out: a singular verification's
    // (excluded_), a later MultiPV line's at the root (partial_root).
    BoundType bound = (best_score <= orig_alpha) ? BOUND_UPPER : BOUND_EXACT;
    if (excluded_[ply] == MOVE_NONE && !partial_root)
        tt_store(board.hash, best_move, best_score, stored_eval,
                 depth, bound, ply);

    // Correction history (search.h): train on the node's result, with the
    // same guards as at the cutoff above. An exact result trains either way,
    // unless its best move captures or promotes -- material won, not a
    // misjudged position. A fail-low is an upper bound -- the node is worth
    // at most best_score -- so it trains only when best_score is below the
    // corrected evaluation, the one direction it can tell.
    if (   !in_check && excluded_[ply] == MOVE_NONE && !partial_root
        && !is_decisive_score(best_score) && !abort_search_)
    {
        // A capture, as in the move loop: castling is none, even when its
        // destination holds the castling rook (Chess960).
        const bool tactical = bound == BOUND_EXACT && best_move != MOVE_NONE
                           && (   (   board.piece_at(to_sq(best_move))
                                        != NO_PIECE
                                   && move_type(best_move) != CASTLING)
                               || move_type(best_move) == EN_PASSANT
                               || move_type(best_move) == PROMOTION);
        const int residual = best_score - corrected_eval;
        if (!tactical && (bound == BOUND_EXACT || residual < 0))
            update_correction(board, ply, residual, depth);
    }

    // Profile: how the node ended, and for a fail-low how many moves it
    // searched before giving up.
    PROFILE_COUNT_IF(bound == BOUND_UPPER, FAIL_LOWS);
    PROFILE_COUNT_IF(bound == BOUND_UPPER && is_pv, FAIL_LOWS_PV);
    PROFILE_ADD(FAIL_LOW_MOVES, bound == BOUND_UPPER ? legal_count : 0);
    PROFILE_COUNT_IF(bound == BOUND_EXACT, EXACTS);

    return best_score;
}

// =============================================================================
// PER-GAME RESET
// =============================================================================
// Called from ucinewgame and bench (through Search::new_game(), each worker
// on its own thread), with every search thread idle. Clears the tables
// whose signal deliberately persists across searches within a game -- the
// continuation history (clearing its 3.5 MB on every "go" would cost ~0.5 ms
// per move for nothing; the signal learned earlier in the game is exactly
// what later moves want), the correction history, for the same reason: how
// the evaluation misjudges this game's positions is learned over the game,
// and the butterfly history, which each search only halves. Per-search resets
// (killers, countermoves) and the butterfly's halving live in
// reset_search_state(), at the start of every search. The correction
// history's position tables are the pool's: Search::new_game() clears them.
void SearchWorker::new_game() {
    std::memset(conthist_, 0, sizeof(conthist_));
    std::memset(history_, 0, sizeof(history_));
    std::memset(corr_move_, 0, sizeof(corr_move_));
}

// =============================================================================
// PV OUTPUT
// =============================================================================
// Prints " pv" and the moves of a line, in UCI notation as the position
// writes it (Board::move_to_uci()), for an info line: the last completed
// iteration's line (pv_table_[0]), each line of a MultiPV iteration
// (print_lines()), the line of the move an interrupted iteration proved
// better when go() plays it (root_raised_pv_), and the line of the thread
// the vote chose (go()). We walk a copy of the board and verify each move
// with is_legal() in the correct intermediate position (moves at ply > 0
// are only legal in their own positions, not at the root). A seen[] array
// seeded with the full game history and root hash detects repetitions: if
// any resulting position was seen before, the move is not printed and the
// walk stops -- unless it is the line's first move, which is printed all
// the same, and the walk stops after it: the first move is the line's
// own, the move played or the one a MultiPV line stands for, and a line
// without it says nothing.
static void print_pv_line(const Board& board, const Move* line, int length) {
    std::cout << " pv";
    Board pv_board = board;

    // Seed seen[] with the full game history plus the root position.
    // history[i].hash is the hash BEFORE move i was made, covering
    // all positions the opponent can claim threefold repetition on.
    // We then check after each make_move() whether the resulting hash
    // appears in seen[]. If so, the move leads to a repeated position
    // and we stop WITHOUT printing it -- the engine will not play past
    // that point in a real game --, unless it is the first move, which
    // is printed before we stop.
    uint64_t seen[MAX_GAME_HISTORY + MAX_PLY + 2];
    int      seen_count = 0;
    for (int i = 0; i < pv_board.history_ply; i++)
        seen[seen_count++] = pv_board.history[i].hash;
    seen[seen_count++] = pv_board.hash;  // root position itself

    for (int i = 0; i < length; i++) {
        Move pv_move = line[i];
        if (!pv_board.is_legal(pv_move)) break;
        // Its text in the position it is played from.
        const std::string text = pv_board.move_to_uci(pv_move);

        // Make the move first, then check for repetition.
        // Checking before make_move() would test the position we're
        // leaving, not the one we're entering -- wrong in both directions.
        pv_board.make_move(pv_move);

        bool repeated = false;
        for (int j = 0; j < seen_count; j++) {
            if (seen[j] == pv_board.hash) { repeated = true; break; }
        }
        if (repeated) {
            if (i == 0)
                std::cout << ' ' << text;
            break;
        }

        if (seen_count < MAX_GAME_HISTORY + MAX_PLY + 2)
            seen[seen_count++] = pv_board.hash;

        std::cout << ' ' << text;
    }
}

// =============================================================================
// PONDER MOVE
// =============================================================================
// The move "bestmove X ponder Y" names for the GUI to ponder on (Y), with
// the "Ponder" option on: the reply the line of the move played expects --
// its second move --, or, when the line ends at the move, the transposition
// table's move for the position after it, as a later search there would try
// first. Either must be legal in that position; MOVE_NONE when neither is,
// and bestmove names no move to ponder on: a line cut short by the table
// and no entry after it, or a move that ends the game. Nor after no move at
// all (MOVE_NONE, "bestmove 0000"), at a root with no legal move: a GUI
// sends one to ponder on when the reply the engine expected mates or
// stalemates it. The table's probe refreshes the entry it finds (tt.h):
// harmless, it runs once the search is over, and only with the option on.
static Move ponder_reply(const Board& board, Move best, const Move* line,
                         int length) {
    if (best == MOVE_NONE)
        return MOVE_NONE;
    Board after = board;
    after.make_move(best);
    auto legal_reply = [&after](Move m) {
        return m != MOVE_NONE && is_pseudo_legal(after, m) && after.is_legal(m);
    };

    if (length >= 2 && line[0] == best && legal_reply(line[1]))
        return line[1];

    TTData data;
    if (TT.probe(after.hash, data) && legal_reply(data.move))
        return data.move;
    return MOVE_NONE;
}

// =============================================================================
// ITERATIVE DEEPENING -- TOP LEVEL
// =============================================================================
// Search at depth 1, 2, 3, ... until a limit stops it: the time manager's
// limits, the depth limit ("go depth"), the node limit ("go nodes"), the
// mate a mate search looks for ("go mate", MATE SEARCH below), or a
// "stop" command. Two shortcuts answer without a full search: a single
// move -- a single legal move, searched to depth 1 for its score, or a
// single move the tablebases keep at the root, played at once with their
// verdict -- and, with a single line, a mate in 1 (the loop stops). Under
// "go infinite" bestmove must wait for "stop", so the single-move
// shortcut is skipped and the search goes on, showing the real score of
// the forced line; a mate in 1 still ends the loop, and the caller waits
// idle for "stop" before printing bestmove. While pondering ("go ponder")
// the same holds until "ponderhit", which the caller waits for too, and
// which then ends the search of a single move at once. An analysis of
// some root moves ("go searchmoves") and a mate search skip the
// single-move shortcut too: they search to their limits. With more than
// one line (MultiPV), each iteration searches them one after another
// (MULTIPV, below), and a mate in 1 does not end the loop: the other
// lines go on.
// Each iteration uses results from the previous one (via the TT) to search
// more efficiently. If time expires mid-search, we use the last fully
// completed iteration's result.
//
// This is the main thread's search. With helpers (the pool's other threads,
// Lazy SMP), it starts them once it knows there is something to search --
// after the single-move shortcut -- and stops them when its loop ends,
// whatever ended it, before the summary of an interrupted search: the
// node count printed there is then the exact total of every thread. Until
// then the output shows the helpers' counts as they last published them.
// The helpers search on their own (help()), filling the transposition
// table this search reads; the move, the score and every decision of the
// time manager remain this search's.
//
// Best move resolution per iteration (priority order):
//   1. root_best_move_: set directly in negamax() when ply==0 finds a new best.
//      Always comes from the actual move loop -- we never do TT early returns
//      at the root, so this is guaranteed to be a legal move in the position.
//   2. safe_move: pre-seeded before the loop with the first legal move --
//      the first among those of "searchmoves" when it names any; at a root
//      the tablebases ranked, the first move they kept.
//      Last resort -- guarantees bestmove is never "0000" under any circumstances,
//      including if depth 1 aborts before finding any move (extreme time pressure).
//
// After each completed iteration:
//   - Check soft_stop() instead of should_stop() -- allows time extensions.
//   - If the best move changed between iterations, extend soft limit x1.5
//     (PV instability: the engine is reconsidering, needs more time).
//   - If the score dropped >= SCORE_DROP_THRESHOLD, extend soft limit x1.25
//     (the engine found something bad and needs time to find a response).
//   - If the aspiration window failed high, extend soft limit x1.10 per
//     fail-high, up to x1.50 (the position is volatile).
//   The three can apply in the same iteration (multiplicative), and each
//   is scaled by the depth: its full factor from EXTENSION_FULL_DEPTH (15)
//   on, depth^2 / 15^2 of it below.

SearchResult SearchWorker::go(Board& board) {
    // Reset all per-search state (reset_search_state()): everything that
    // accumulates within a single search starts from a clean slate, so
    // results from a previous search cannot leak into this one.
    reset_search_state();

    // The node limit of this search ("go nodes N"; 0 = none), copied once
    // so negamax() and quiescence() test a member of their own: node_limit_,
    // exact at every node, when this thread searches alone; with helpers,
    // shared_node_limit_, the total of every thread, which poll_stop()
    // tests every 2048 nodes.
    const bool with_helpers = pool_.active_ > 1;
    node_limit_        = with_helpers ? 0 : TM.node_limit;
    shared_node_limit_ = with_helpers ? TM.node_limit : 0;

    // Advance TT generation. Entries written or refreshed before this point
    // belong to a previous search and are now eligible for replacement by
    // aging if a slot is contested. See tt.cpp store() / probe() for details.
    // Before the helpers start (below), which read the generation as they
    // probe and store: the pool's dispatch orders this write before them.
    TT.new_search();

    TM.start(board.side_to_move);

    // Pondering ("go ponder", timeman.h): whether the search begins on the
    // opponent's time. Read once, for the decisions taken before the loop:
    // "ponderhit" may clear TM.pondering at any moment, and a search that
    // began pondering keeps them -- once "ponderhit" comes, the time
    // manager ends it at once where the time is up, or where it has a
    // single move to play (TM.should_stop()).
    const bool pondering = TM.pondering;

    // An analysis: of the root moves "go searchmoves" names (the pool's
    // search_moves_), or a mate search ("go mate", TM.mate_limit). Either
    // searches to its limits, even with a single move to play (the forced
    // move, below): "go depth 20 searchmoves e2e4" asks for e2e4 at depth
    // 20, and a mate search for the mate.
    const bool analysis = pool_.search_moves_.count > 0 || TM.mate_limit > 0;

    SearchResult result;
    Score        last_score = 0;
    Score        prev_score = 0;
    Move         last_move  = MOVE_NONE;
    Move         prev_move  = MOVE_NONE;
    int          last_depth = 0;
    // The move an interrupted iteration proved better than the last
    // completed one's, when it is played instead (see the loop's end).
    Move         reused_move = MOVE_NONE;

    // Pre-seed safe_move with the first legal move before the search starts.
    // Last-resort fallback -- guarantees bestmove is never "0000" even if depth 1
    // is interrupted before a single root move has been searched (a node
    // limit of a few nodes), which leaves root_best_move_ empty. Replaced by
    // a better move as soon as the search has one: a completed iteration's
    // best, or the best of the root moves that depth 1 finished before it
    // was interrupted.
    //
    // legal_root_count counts the root's moves the search may play: its
    // legal moves, or those of "searchmoves" when it names any -- the
    // moves root_move_allowed() lets through, as the tables have not
    // ranked the root yet --; then, at a root they rank, those they keep
    // (below). safe_move is the first of them. legal_moves counts every
    // legal move, for the tables' check below.
    Move safe_move = MOVE_NONE;
    int legal_root_count = 0;
    [[maybe_unused]] int legal_moves = 0;
    {
        MoveList seed_moves;
        generate_all_moves(board, seed_moves);
        for (int i = 0; i < seed_moves.count; i++) {
            const Move m = seed_moves.moves[i];
            if (!board.is_legal(m))
                continue;
            legal_moves++;
            if (!pool_.root_move_allowed(m))
                continue;
            if (safe_move == MOVE_NONE) safe_move = m;
            legal_root_count++;
        }
    }

    // -------------------------------------------------------------------------
    // TABLEBASES AT THE ROOT
    // -------------------------------------------------------------------------
    // A root the tables know -- no more pieces than the search probes, no
    // castling rights -- has its moves ranked by them (Syzygy::rank_root()),
    // and the search keeps to the moves of the best rank: every thread skips
    // the others at the root (negamax(), Search::root_move_allowed()). Among
    // the wins the 50-move rule leaves safe the search chooses as anywhere
    // else; a win that must hurry keeps only the moves that reach its next
    // capture or pawn move soonest (syzygy.h). With "searchmoves", the
    // tables rank its moves alone against each other, and the search keeps
    // to the best of those. The root's move count, the fallback move and
    // the single-move shortcut below count the kept moves alone.
    // SyzygyProbeDepth does not apply here: the root is ranked whatever the
    // depth. A mate search probes no tables (Search::start()): this block
    // never runs for it.
    //
    // With the DTZ tables, or a root that is not a win, the tree is not
    // probed for the rest of this search (tb_cardinality_ to 0): the ranking
    // already keeps the result, move after move, and probes in the tree
    // would only cost time and hide behind their scores what the search
    // sees on the way to the mate. Only a win the WDL tables ranked -- they
    // know nothing of the distance to the next capture or pawn move -- keeps
    // them, to keep the win as the search goes.
    //
    // The ranking probed every legal move, each a tablebase hit. One line
    // says what it found:
    //   info string Syzygy: root in the tables (DTZ), win, 3 of 18 moves searched
    // with WDL for the WDL tables, and the result one of win, cursed win,
    // draw, blessed loss and loss; the second count is that of the moves
    // the search may play, those of "searchmoves" when it names any. A
    // single move kept, outside "go infinite", pondering and an analysis,
    // is "1 of 18 moves: played at once".
    if (   pool_.tb_cardinality_ > 0 && board.castling_rights == 0
        && popcount(board.by_color[WHITE] | board.by_color[BLACK]) <= pool_.tb_cardinality_
        && Syzygy::rank_root(board, pool_.search_moves_.moves,
                             pool_.search_moves_.count, pool_.tb_root_))
    {
        const Syzygy::RootRanking& root = pool_.tb_root_;
        // The tables' move generator and Facon's agree on the legal moves.
        assert(root.legal == legal_moves);

        stats_.tbhits   += uint64_t(root.legal);
        if (root.by_dtz || root.result != Syzygy::Wdl::WIN)
            pool_.tb_cardinality_ = 0;

        std::cout << "info string Syzygy: root in the tables ("
                  << (root.by_dtz ? "DTZ" : "WDL") << "), "
                  << wdl_name(root.result) << ", "
                  << root.count << " of " << legal_root_count << " moves"
                  << ((root.count == 1 && !TM.wait_for_stop && !pondering
                       && !analysis)
                          ? ": played at once" : " searched")
                  << "\n" << std::flush;

        legal_root_count = root.count;
        safe_move        = root.moves[0];
    }

    // Forced move: only one legal move exists, or only one the tables kept
    // (above). No point searching for a choice -- every millisecond saved
    // here is banked for future moves where there IS a choice. The move
    // still gets an info line before bestmove, with a score: GUIs and match
    // runners (fastchess, cutechess) read it -- some crash or warn if
    // bestmove arrives without any preceding info line, and those that
    // adjudicate by score take it for the position's.
    //   - A single move the tables kept is played at once: its score is
    //     their verdict (shown_score()), which is exact.
    //   - A single legal move is searched to depth 1 first, in the loop
    //     below (forced_move caps it): a handful of nodes -- a fraction of a
    //     millisecond with one thread, a few milliseconds with helpers, which
    //     start and stop for it as for any search -- for a real score in its
    //     line where a placeholder 0 used to stand. With the table the
    //     previous searches filled, that score is often a deeper one, from a
    //     TT entry of the position after the move. A node limit of a few
    //     nodes can still stop it inside depth 1, as any search: the move
    //     played is then the same, from the fallback (safe_move), and the
    //     output has no score, as for any search stopped there.
    // Not under "go infinite" (TM.wait_for_stop) nor while pondering:
    // bestmove must wait for "stop" -- or "ponderhit" -- anyway, so nothing
    // is saved, and searching normally gives the GUI the real score and
    // line of the forced move to show while it waits. A pondering search
    // with a single move is ended at once by "ponderhit" (TM.single_move):
    // the move needs no time of ours. An analysis ("searchmoves", "go
    // mate"; 'analysis' above) takes neither shortcut, the forced move nor
    // the end at "ponderhit": what it asks for is a search to its limits,
    // of a single move as of any other.
    const bool forced_move = (legal_root_count == 1 && !TM.wait_for_stop
                              && !pondering && !analysis);
    if (legal_root_count == 1 && pondering && !analysis)
        TM.single_move = true;
    if (forced_move && pool_.tb_root_.ranked) {
        std::cout << "info depth 0 score " << uci_score(shown_score(0))
                  << " nodes 0 time 0 pv "
                  << board.move_to_uci(safe_move) << "\n" << std::flush;
        result.best_move = safe_move;
        result.score     = 0;
        result.depth     = 0;
        // With the "Ponder" option on, the move to ponder on: here only the
        // table's move after it can name one (ponder_reply()).
        if (pool_.report_ponder_)
            result.ponder = ponder_reply(board, safe_move, nullptr, 0);
        return result;
    }

    // Cap the iterative deepening at MAX_PLY - 1 regardless of what
    // "go depth" requested: LMR_table is indexed by depth (valid indices
    // 0..MAX_PLY-1) and single lines are capped at MAX_PLY - 1 anyway.
    // cmd_go() clamps and reports; the min() here is defense in depth so
    // no caller can drive the loop into an out-of-bounds table read.
    int max_depth = (TM.depth_limit > 0) ? std::min(TM.depth_limit, MAX_PLY - 1)
                                         : MAX_PLY - 1;

    // A single legal move (forced_move, above): one iteration, at depth 1,
    // whatever "go depth" asked for -- the search is there for the score.
    if (forced_move)
        max_depth = 1;

    // There is a search to run: the helpers start on the same position.
    // They have no limit of their own, the depth limit included -- they
    // search until stop_helpers(), after this loop.
    pool_.start_helpers();

    // MultiPV: how many lines this search reports -- the option (the pool's
    // multipv_), but never more than the root's moves: its legal moves,
    // those of "searchmoves" or those the tables kept (legal_root_count).
    // With a single line every test of 'lines' below leaves the search as
    // it always was, and the vectors of lines stay empty.
    const int lines = std::min(pool_.multipv_, legal_root_count);
    if (lines > 1) {
        lines_.assign(size_t(lines), RootLine{});
        prev_lines_.assign(size_t(lines), RootLine{});
    }
    prev_line_count_ = 0;
    // The line an interrupted iteration stopped in, counted from 1, when it
    // is not the first: the first line of that iteration completed, and the
    // best of the lines that did is played (see below). 0 otherwise.
    int aborted_line = 0;

    for (int depth = 1; depth <= max_depth; depth++) {
        // Reset per-iteration state (begin_iteration()).
        begin_iteration(depth);

        // The root's move count (legal_root_count): computed once before
        // the loop.
        root_move_count_ = legal_root_count;

        // The iteration: aspiration_search() searches it with the window
        // around the last completed iteration's score, widening it until
        // the score falls inside, and counts the window's fail-highs for
        // the time manager (below).
        int aw_fail_highs = 0;  // Count fail-highs for TM extension
        Score score = aspiration_search(board, depth, last_score, aw_fail_highs);

        // Discard incomplete results: if aborted mid-iteration the score and
        // root_best_move_ are unreliable -- keep the last fully completed result.
        // Depth 1 is discarded like any other: no iteration is completed
        // then, nothing is recorded or printed for it -- its score would be
        // whatever the aborted search returned --, and the move comes from
        // the fallback (below). Only a node limit of a few nodes stops a
        // search that early: the clock and "stop" are polled every 2048
        // nodes, long after depth 1 is done.
        //
        // Except one thing the interrupted iteration did prove: when it
        // searched the last completed iteration's best move first -- since
        // it began or last failed low -- and then a different root move beat
        // alpha, and no later search of the iteration found that move below
        // alpha (negamax() clears it then), that move is better at this
        // depth (root_raised_, search.h), and it is played instead.
        // last_score stays the completed iteration's -- the new move's score
        // is only a lower bound for this depth --; the output below shows
        // the new move's own (root_raised_score_).
        if (abort_search_ && depth > 1 && root_raised_ != MOVE_NONE
            && root_first_ == last_move && root_raised_ != last_move
            && board.is_legal(root_raised_)) {
            reused_move = root_raised_;
            last_move   = root_raised_;
            safe_move   = root_raised_;
            record_interrupted(root_raised_);
        }
        // Interrupted inside depth 1: the root moves whose search finished
        // have real scores, and root_best_move_ is the best of them (it is
        // set only by a move whose search completed), a better fallback
        // than the first legal move. With none finished, that one stays.
        if (abort_search_ && depth == 1 && root_best_move_ != MOVE_NONE)
            safe_move = root_best_move_;
        if (abort_search_) break;

        // root_best_move_ is always set from the move loop at ply 0 -- we never
        // do TT early returns at the root. MOVE_NONE here means the position
        // has no legal moves (mate or stalemate); safe_move is the fallback.
        // Any other value is a move that loop made and searched on this very
        // position, which does not change between iterations: it is legal by
        // construction, and needs no test of its own.
        Move iter_move = root_best_move_;
        if (iter_move != MOVE_NONE) {
            last_move = iter_move;
            safe_move = iter_move;
        }

        last_score = score;
        last_depth = depth;

        // ---------------------------------------------------------------------
        // MULTIPV
        // ---------------------------------------------------------------------
        // With more than one line, the iteration goes on with the others,
        // one after another: line k searches the root without the k moves
        // of the lines before it (root_line_taken(), negamax()), so its best
        // is the best of the moves left, with an exact score at this depth.
        // Its aspiration window is centered on its score in the last
        // completed iteration -- for a line that iteration did not have,
        // the line before it in this one --, and the move it had there is
        // tried first (root_hint_, unless a line before took it). Its
        // seldepth is its own: it starts from the depth, as each iteration
        // does. Only the first line's fail-highs count for the time manager,
        // which reads the iteration's result alone: the first line after
        // the sort (below).
        if (lines > 1) {
            save_line(0, score);
            int done = 1;
            for (int k = 1; k < lines; k++) {
                multipv_line_   = k;
                const Move hint = k < prev_line_count_
                                ? prev_lines_[size_t(k)].move : MOVE_NONE;
                root_hint_      = root_line_taken(hint) ? MOVE_NONE : hint;
                root_best_move_ = MOVE_NONE;
                pv_length_[0]   = 0;
                stats_.seldepth = depth;
                const Score center = k < prev_line_count_
                                   ? prev_lines_[size_t(k)].score
                                   : lines_[size_t(k - 1)].score;
                int unused_fail_highs = 0;
                const Score line_score = aspiration_search(board, depth, center,
                                                           unused_fail_highs);
                if (abort_search_)
                    break;
                save_line(k, line_score);
                done++;
            }
            multipv_line_ = 0;
            root_hint_    = MOVE_NONE;

            // The best first: sorted by score, stably, so that equal scores
            // keep the order they were found in. Each later line's best is
            // the best of fewer moves, so its score is normally no higher
            // than the line before; when an unstable search makes it higher,
            // its move is the better one at this depth, and comes first. The
            // first line after the sort is the iteration's result: the move,
            // the score the time manager and the next iteration read, and
            // the root's line (pv_table_[0], which the later lines' searches
            // overwrote), for record_iteration() below.
            std::stable_sort(lines_.begin(), lines_.begin() + done,
                             [](const RootLine& a, const RootLine& b) {
                                 return a.score > b.score;
                             });
            last_move  = lines_[0].move;
            safe_move  = last_move;
            last_score = lines_[0].score;
            std::copy(lines_[0].pv, lines_[0].pv + lines_[0].pv_length,
                      pv_table_[0]);
            pv_length_[0] = lines_[0].pv_length;

            // Stopped inside a later line: the first line of this iteration
            // completed, so the iteration has a result -- the best of the
            // lines that completed, sorted above, with its score at this
            // depth. Those lines are printed, the best first, as a block of
            // their own; the summary below names the line the search
            // stopped in.
            if (abort_search_) {
                aborted_line = done + 1;
                record_iteration(last_move, last_score, depth);
                print_lines(board, done, depth);
                break;
            }
        }

        // The iteration's result, as the vote among the threads reads it
        // (opinion_). With more than one line the threads do not vote, but
        // the opinion is kept all the same.
        record_iteration(last_move, last_score, depth);

        // The iteration's output: with more than one line, the block of
        // lines (print_lines()); with one, its info line, below.
        if (lines > 1) {
            print_lines(board, lines, depth);
        } else {
            // The nodes of every thread: the helpers' as they last published
            // them (search_nodes()).
            int64_t elapsed = TM.elapsed_ms();
            uint64_t total_nodes = search_nodes();
            // 64 bits, as every nps the search prints: with hundreds of threads
            // the total can pass 2^31 nodes per second, beyond an int.
            uint64_t nps = (elapsed > 0)
                         ? total_nodes * 1000 / uint64_t(elapsed) : 0;

            // UCI info line
            std::cout << "info depth "   << depth
                      << " seldepth "    << stats_.seldepth;

            // The score as the output shows it (shown_score(), search.h).
            std::cout << " score " << uci_score(shown_score(last_score));

            std::cout << " nodes "    << total_nodes
                      << " nps "      << nps;
            // The tablebase hits, every thread's, when this search uses the
            // tables.
            if (pool_.tb_in_use())
                std::cout << " tbhits " << search_tbhits();
            std::cout << " time "     << elapsed
                      << " hashfull " << TT.hashfull();

            // Print the full PV line from the triangular PV array
            // (print_pv_line()).
            if (pv_length_[0] > 0) {
                print_pv_line(board, pv_table_[0], pv_length_[0]);
            } else if (last_move != MOVE_NONE && board.is_legal(last_move)) {
                // Fallback: PV array empty but we have a best move from the
                // root. Should not happen in normal search but guards
                // against edge cases (e.g. depth 1 where no alpha raise
                // occurred but a move was found).
                std::cout << " pv " << board.move_to_uci(last_move);
            }
            std::cout << "\n" << std::flush;
            // The end-of-iteration info line counts as substantive output.
            last_heartbeat_ms_ = elapsed;
        }

        // MultiPV: this iteration's lines are the next one's -- the centers
        // of their aspiration windows and the moves they try first.
        if (lines > 1) {
            std::swap(lines_, prev_lines_);
            prev_line_count_ = lines;
        }

        // -------------------------------------------------------------------------
        // MATE-IN-1 INSTANT PLAY (Facon 1.5)
        // -------------------------------------------------------------------------
        // If the score is exactly SCORE_MATE - 1, we have found a mate-in-1 from
        // the root: any further searching is wasted time. Break out of the
        // iterative deepening loop and play the move immediately. This is
        // orthogonal to the existing "mate found" reduction (which only fires
        // at depth >= 10 and reduces, rather than aborts, the search).
        // Under "go infinite" (TM.wait_for_stop) the search stops here too:
        // a mate in 1 is final, and searching on would only spend CPU on
        // the same answer. UCI forbids sending bestmove before "stop" in that
        // mode, so the caller (uci.cpp) holds it, waiting idle, until "stop"
        // or "quit" arrives. Only the message differs, since nothing is
        // played yet. The same while pondering (TM.pondering): the caller
        // holds bestmove until "ponderhit" or "stop".
        // Only with a single line: with more (MultiPV), the mate is the
        // first line, and the search goes on, as any search, to its limit
        // for the others -- what was asked for beyond the move.
        if (last_score == SCORE_MATE - 1 && lines <= 1) {
            char t_now[32];
            format_time(t_now, sizeof(t_now), TM.elapsed_ms());
            std::cout << (TM.wait_for_stop
                            ? "info string TM: mate-in-1 found -- search stopped, waiting for stop"
                            : TM.pondering
                            ? "info string TM: mate-in-1 found -- search"
                              " stopped, waiting for ponderhit or stop"
                            : "info string TM: mate-in-1 found -- playing instantly")
                      << " [" << t_now << "]\n" << std::flush;
            break;
        }

        // ---------------------------------------------------------------------
        // MATE SEARCH ("go mate N")
        // ---------------------------------------------------------------------
        // A mate search (TM.mate_limit, N) stops once an iteration's score --
        // the first line's, with more than one -- is a mate in N moves or
        // fewer, for either side, counted as the info line counts it:
        // "score mate K" or "score mate -K", with K <= N. A mate against
        // the side to move answers the question as well as its own: with
        // the opponent mating first, it has no mate in N. Under "go
        // infinite" or while pondering the caller holds bestmove, as for a
        // mate in 1. A search that finds none goes on to its other limits:
        // the clock, the depth, the nodes, "stop" or the deepest iteration.
        // No depth stands for N moves: a line the search reduces can need
        // more than 2N - 1 plies to show a mate in N. Nor is the first mate
        // shown always the shortest: the distance is that of the mate the
        // search has proved, and a deeper iteration can find a shorter one
        // -- a mate in N first seen as a longer one stops the search only
        // once it shows as a mate in N. The message names the limit and the
        // score, "TM: go mate 3 -- mate 2 found, playing instantly", and
        // ends as the mate in 1's does.
        if (TM.mate_limit > 0 && is_mate_score(last_score)
            && moves_to_mate(last_score) <= TM.mate_limit) {
            char t_now[32];
            format_time(t_now, sizeof(t_now), TM.elapsed_ms());
            std::cout << "info string TM: go mate " << TM.mate_limit << " -- "
                      << uci_score(last_score) << " found, "
                      << (TM.wait_for_stop
                            ? "search stopped, waiting for stop"
                            : TM.pondering
                            ? "search stopped, waiting for ponderhit or stop"
                            : "playing instantly")
                      << " [" << t_now << "]\n" << std::flush;
            break;
        }

        // -------------------------------------------------------------------------
        // DYNAMIC TIME MANAGEMENT
        // -------------------------------------------------------------------------
        // Quadratic depth scaling: scale extension factors by
        // (depth^2 / EXTENSION_FULL_DEPTH^2) so that PV changes at depth 2-9
        // (normal search behavior) have near-zero effect on the soft limit,
        // while from EXTENSION_FULL_DEPTH (15) on extensions apply the full
        // factor -- at depth 14, 196/225 = 0.87 of it.
        double depth_scale = std::min(1.0,
            double(depth) * double(depth) /
            double(EXTENSION_FULL_DEPTH) / double(EXTENSION_FULL_DEPTH));

        // PV instability: best move changed between iterations.
        // Before applying any extension: if easy-move reductions were applied,
        // cancel them first so the extension acts on the un-discounted soft
        // limit. Otherwise extending on a reduced value is nearly useless.
        if (depth > 1 && last_move != prev_move && last_move != MOVE_NONE) {
            if (easy_cumulative_ < 1.0) {
                TM.cancel_easy_move(easy_cumulative_);
                easy_cumulative_ = 1.0;
                stable_iters_ = 0;
            }
            TM.extend_time(1.0 + 0.5 * depth_scale, "PV change", depth);
        }

        // Score drop: evaluation fell significantly.
        if (depth > 1 && (prev_score - last_score) >= SCORE_DROP_THRESHOLD) {
            if (easy_cumulative_ < 1.0) {
                TM.cancel_easy_move(easy_cumulative_);
                easy_cumulative_ = 1.0;
                stable_iters_ = 0;
            }
            TM.extend_time(1.0 + 0.25 * depth_scale, "score drop", depth);
        }

        // AW fail-high extension: if the aspiration window failed high one or
        // more times this iteration, the position is tactically volatile -- the
        // engine found something better than expected and needs time to resolve
        // the window correctly. The extension is proportional to the number of
        // fail-highs: x1.10 per fail-high, capped at x1.50.
        if (aw_fail_highs > 0) {
            double aw_factor = 1.0 + std::min(aw_fail_highs * 0.10, 0.50) * depth_scale;
            if (easy_cumulative_ < 1.0) {
                TM.cancel_easy_move(easy_cumulative_);
                easy_cumulative_ = 1.0;
                stable_iters_ = 0;
            }
            TM.extend_time(aw_factor, "AW fail-high", depth);
        }

        // Easy move reductions and special cases.
        // Depth >= 10: engine is past the opening instability. Stable iters
        // start counting here, and the first reduction comes with the fifth
        // stable iteration in a row: at depth 14 at the earliest.
        if (depth >= 10) {
            // Mate found by us: reduce time aggressively (one-shot).
            // Only for winning mate (score > 0). If we're being mated
            // (score < 0), we need MORE time to find a defense, not less.
            if (is_mate_score(last_score) && last_score > 0
                && !mate_reduction_applied_)
            {
                // Certain: also applies with a fixed movetime, where a
                // found mate is the one reason to answer early.
                TM.reduce_time(0.05, "mate found", /*certain=*/true);
                mate_reduction_applied_ = true;
            } else if (!is_mate_score(last_score)) {
                // Progressive easy-move: track stable iterations where
                // both move and score are unchanged (within 5cp).
                bool move_stable  = (last_move == prev_move && last_move != MOVE_NONE);
                bool score_stable = (std::abs(last_score - prev_score) < 5);
                if (move_stable && score_stable)
                    stable_iters_++;
                else
                    stable_iters_ = 0;

                // From the fifth stable iteration in a row on, each stable
                // iteration applies a x0.95 reduction. Progressive: the
                // longer the position stays stable, the more time is saved.
                // 0.95^5 = 0.77, 0.95^10 = 0.60, 0.95^15 = 0.46.
                if (stable_iters_ >= 5) {
                    TM.reduce_time(EASY_REDUCE_FACTOR, "easy move");
                    easy_cumulative_ *= EASY_REDUCE_FACTOR;
                }
            }
        }

        // Save state for the next iteration's comparisons
        prev_move       = last_move;
        prev_score      = last_score;
        prev_best_move_ = last_move;  // used by negamax() ply==0 for new-best guard

        // Re-check soft limit after potential extensions
        if (TM.soft_stop()) break;
    }

    // The search is over, whatever ended it: the helpers stop, and once
    // stop_helpers() returns their counts are final, so the summary below
    // prints the exact total.
    pool_.stop_helpers();

    // -------------------------------------------------------------------------
    // Final summary on aborted iteration
    // -------------------------------------------------------------------------
    // When the search is interrupted mid-iteration (hard time limit, "stop"
    // command, etc.), several minutes of search activity can elapse between
    // the last heartbeat and the bestmove output. Without a final summary,
    // that data is lost -- the log shows the last heartbeat from minutes
    // earlier and then jumps directly to bestmove.
    //
    // Emit a final info block ONLY when abort_search_ is true. When the
    // search ends cleanly via soft_stop() at iteration boundary, no summary
    // is needed -- the last "info depth" line already reflects the complete
    // state.
    //
    // Two lines:
    //   - "info depth" with the depth at which the search was aborted
    //     (last_depth + 1). Nodes / time / nps / hashfull are in raw UCI
    //     units (parseable by GUIs). When the move played is the one the
    //     interrupted iteration proved better, the line also carries that
    //     move's score there -- a lower bound for the position at that
    //     depth, marked "lowerbound" as UCI allows -- and its line, so that
    //     the last line printed begins with the move played.
    //   - "info string" with a human-readable summary. Nodes / nps shown as
    //     M (one decimal), time as h:mm:ss,ms. The score is the last
    //     completed iteration's -- partial iterations are not trusted and
    //     their scores are discarded by the loop above --, or, when the
    //     interrupted one proved another move better, that move's, as on
    //     the info line: the summary names the move and gives its score as
    //     a bound ("or better"). A search interrupted inside depth 1 has
    //     no completed iteration and no score: its summary ends "no
    //     iteration completed", and its info line gives depth 1.
    // With MultiPV, stopped inside a line after the first, the iteration's
    // first line completed: its depth is the last completed one, the depth
    // the search stopped at, and the summary names the line it stopped in
    // ("aborted while searching line 3 at depth 18"); the lines completed
    // were printed just before. Stopped inside the first line, the info
    // line that carries a score says "multipv 1".
    if (abort_search_) {
        uint64_t total_nodes = search_nodes();
        int64_t  elapsed     = TM.elapsed_ms();
        uint64_t nps         = (elapsed > 0) ? total_nodes * 1000 / uint64_t(elapsed) : 0;
        int      aborted_at  = aborted_line ? last_depth : last_depth + 1;

        // The score the two lines show (above): the last completed
        // iteration's, or the move played's when it is the one the
        // interrupted iteration proved better.
        const Score shown = (reused_move != MOVE_NONE) ? root_raised_score_
                                                       : last_score;

        // UCI-parseable info line: raw nodes/time/nps for parsers.
        std::cout << "info depth "  << aborted_at;
        // A score the tables give is exact: no "lowerbound" (shown_score(),
        // search.h), nor "or better" in the summary below.
        if (reused_move != MOVE_NONE) {
            std::cout << " seldepth " << stats_.seldepth;
            if (lines > 1)
                std::cout << " multipv 1";
            std::cout << " score " << uci_score(shown_score(shown));
            if (!table_shown(shown))
                std::cout << " lowerbound";
        }
        std::cout << " nodes "      << total_nodes
                  << " nps "        << nps;
        if (pool_.tb_in_use())
            std::cout << " tbhits " << search_tbhits();
        std::cout << " time "       << elapsed
                  << " hashfull "   << TT.hashfull();
        if (reused_move != MOVE_NONE)
            print_pv_line(board, root_raised_pv_, root_raised_pv_length_);
        std::cout << "\n";

        // Format elapsed as h:mm:ss,ms for human readability (same format
        // as TM messages and AW fail-low/high info strings: format_time(),
        // timeman.h).
        char t_elapsed[32];
        format_time(t_elapsed, sizeof(t_elapsed), elapsed);

        // Human-readable summary: M for nodes/nps, h:mm:ss,ms for time.
        std::cout << "info string aborted while searching";
        if (aborted_line)
            std::cout << " line " << aborted_line;
        std::cout << " at depth " << aborted_at
                  << " -- "
                  << (total_nodes / 1000000) << "."
                  << ((total_nodes / 100000) % 10) << "M nodes, "
                  << t_elapsed << ", "
                  << (nps / 1000000) << "."
                  << ((nps / 100000) % 10) << "M nps -- ";

        // The move played instead of the last completed iteration's, when
        // the interrupted iteration proved it better, with its score there;
        // otherwise the last completed iteration's score. Interrupted
        // inside depth 1 (last_depth is still 0) there is neither: no
        // iteration completed, so there is no score to show, and the
        // summary says so.
        if (last_depth == 0) {
            std::cout << "no iteration completed";
        } else {
            if (reused_move != MOVE_NONE)
                std::cout << "playing " << board.move_to_san(reused_move)
                          << ", which beat depth " << last_depth
                          << "'s move at depth " << aborted_at << ": ";
            else
                std::cout << "using score from depth " << last_depth << ": ";

            std::cout << text_score(shown_score(shown));
            if (reused_move != MOVE_NONE && !table_shown(shown))
                std::cout << " or better";
        }
        std::cout << "\n" << std::flush;
    }

    // Final bestmove: prefer last_move (best from last completed iteration,
    // or the move an interrupted one proved better), fall back to safe_move
    // (pre-seeded first legal move) if nothing better was found. This
    // guarantees bestmove is never "0000".
    result.best_move = (last_move != MOVE_NONE) ? last_move : safe_move;
    result.score     = last_score;
    result.depth     = last_depth;

    // The line of the move played, for the move to ponder on (below): the
    // main thread's opinion, the line of its last completed iteration or of
    // the move an interrupted one proved better -- none before an iteration
    // completed --, or, when the vote picks another move, the line of the
    // thread that reports it.
    const RootOpinion* played = &opinion_;

    // With helpers, the threads vote for the move (Search::vote()) -- except
    // under a depth limit, where the answer is the main thread's search to
    // that depth: the helpers, which have no limit of their own, may be
    // deeper. When the vote picks another move than the main thread's, its
    // reporting thread's line is printed last, so the last line begins with
    // the move played, as GUIs and match runners expect, and a summary
    // names the vote and the main thread's own choice. Nor with more than
    // one line (MultiPV): the move is the first line of the main thread's
    // block, and the helpers searched a single line.
    if (with_helpers && TM.depth_limit == 0 && lines <= 1) {
        const Search::VoteResult vote = pool_.vote();
        const RootOpinion& chosen = pool_.opinion_of(vote.thread);
        if (vote.thread != 0 && chosen.move != result.best_move) {
            const uint64_t total_nodes = search_nodes();
            const int64_t  elapsed     = TM.elapsed_ms();
            const uint64_t nps = (elapsed > 0) ? total_nodes * 1000 / uint64_t(elapsed) : 0;

            // The scores as the output shows them (shown_score(), search.h):
            // one the tables give is exact, with no "lowerbound" nor "or
            // better".
            std::cout << "info depth " << chosen.depth
                      << " score " << uci_score(shown_score(chosen.score));
            if (chosen.lower_bound && !table_shown(chosen.score))
                std::cout << " lowerbound";
            std::cout << " nodes "    << total_nodes
                      << " nps "      << nps;
            if (pool_.tb_in_use())
                std::cout << " tbhits " << search_tbhits();
            std::cout << " time "     << elapsed
                      << " hashfull " << TT.hashfull();
            print_pv_line(board, chosen.pv, chosen.pv_length);
            std::cout << "\n";

            // The main thread's own choice: its opinion, or, before it
            // completed an iteration, the fallback move.
            std::cout << "info string vote: playing " << board.move_to_san(chosen.move)
                      << " " << text_score(shown_score(chosen.score))
                      << (chosen.lower_bound && !table_shown(chosen.score)
                              ? " or better" : "")
                      << " at depth " << chosen.depth
                      << ", the move of " << vote.supporters << " of "
                      << vote.voters << " threads; the main thread's was "
                      << board.move_to_san(result.best_move);
            if (opinion_.depth > 0)
                std::cout << " " << text_score(shown_score(opinion_.score))
                          << (opinion_.lower_bound && !table_shown(opinion_.score)
                                  ? " or better" : "")
                          << " at depth " << opinion_.depth;
            std::cout << "\n" << std::flush;

            result.best_move = chosen.move;
            result.score     = chosen.score;
            result.depth     = chosen.depth;
            played           = &chosen;
        }
    }

    // With the "Ponder" option on (report_ponder_), the move to ponder on:
    // the reply the line of the move played expects, or the table's move
    // after it (ponder_reply()). The helpers are idle by now, so the probe
    // of the table races with nothing.
    if (pool_.report_ponder_)
        result.ponder = ponder_reply(board, result.best_move, played->pv,
                                     played->pv_length);

    return result;
}

// =============================================================================
// ITERATIVE DEEPENING -- the parts go() and help() share
// =============================================================================

// Everything that accumulates within a single search starts from a clean
// slate: node and tablebase-hit counters (and the counts published from
// them), abort flag, the heartbeat's timestamp, the iteration depth and root
// move count, and the easy-move / mate-reduction tracking used by time
// management. The helpers never print and never manage time, but resetting
// those few fields costs nothing and keeps one reset for every search.
void SearchWorker::reset_search_state() {
    stats_             = SearchStats{};
    abort_search_      = false;
    nodes_published_.store(0, std::memory_order_relaxed);
    tbhits_published_.store(0, std::memory_order_relaxed);
    // No opinion until an iteration completes (the line itself need not be
    // cleared: its length says how much of it counts).
    opinion_.move        = MOVE_NONE;
    opinion_.score       = 0;
    opinion_.depth       = 0;
    opinion_.lower_bound = false;
    opinion_.pv_length   = 0;
    last_heartbeat_ms_ = 0;
    current_depth_     = 0;
    root_move_count_   = 0;
    prev_best_move_    = MOVE_NONE;
    stable_iters_             = 0;
    easy_cumulative_          = 1.0;
    mate_reduction_applied_   = false;

    // Clear the killer and countermove tables: entries from a previous
    // position are irrelevant and can mislead move ordering for the new
    // position. countermoves_ is filled with zeros, which corresponds to
    // MOVE_NONE (no countermove known yet). The butterfly history is only
    // halved: what the game's earlier searches learned still helps order
    // this one, at half its weight (see history_ in search.h). The division
    // truncates toward zero, so an entry of +1 or -1 becomes 0. Each worker
    // halves its own: a helper's tables are as much its own as the main
    // thread's are.
    std::memset(killers_,      0, sizeof(killers_));
    for (auto& side : history_)
        for (auto& row : side)
            for (int& entry : row)
                entry /= 2;
    std::memset(countermoves_, 0, sizeof(countermoves_));
    // conthist_ and the correction tables are deliberately NOT reset here:
    // their signal persists across searches within a game, and they are
    // cleared per game in new_game().
}

// root_best_move_ must start as MOVE_NONE so we can detect whether negamax()
// reached the move loop at the root or returned via TT hit. root_first_ and
// root_raised_ start empty: they are what this iteration proves (search.h).
// pv_length_ must be zeroed so stale PV lines from the previous iteration do
// not bleed into the new one at any ply.
void SearchWorker::begin_iteration(int depth) {
    stats_.seldepth = depth;
    root_best_move_ = MOVE_NONE;
    root_first_     = MOVE_NONE;
    root_raised_    = MOVE_NONE;
    current_depth_  = depth;
    std::memset(pv_length_, 0, sizeof(pv_length_));
}

// The root's line is the iteration's when it begins with the move: the
// usual case. When it does not -- the move kept from an earlier iteration
// because this one's was not legal, say -- the move alone stands for it.
void SearchWorker::record_iteration(Move move, Score score, int depth) {
    opinion_.move        = move;
    opinion_.score       = score;
    opinion_.depth       = depth;
    opinion_.lower_bound = false;
    if (pv_length_[0] > 0 && pv_table_[0][0] == move) {
        std::copy(pv_table_[0], pv_table_[0] + pv_length_[0], opinion_.pv);
        opinion_.pv_length = pv_length_[0];
    } else {
        opinion_.pv[0]     = move;
        opinion_.pv_length = 1;
    }
}

// The move an interrupted iteration proved better than the last completed
// one's (root_raised_, at the iteration's depth, current_depth_): its score
// there is a lower bound, and its line the copy taken when it beat alpha.
void SearchWorker::record_interrupted(Move move) {
    opinion_.move        = move;
    opinion_.score       = root_raised_score_;
    opinion_.depth       = current_depth_;
    opinion_.lower_bound = true;
    std::copy(root_raised_pv_, root_raised_pv_ + root_raised_pv_length_, opinion_.pv);
    opinion_.pv_length   = root_raised_pv_length_;
}

// MultiPV: the root moves of the lines before the one being searched. A
// linear scan of at most MULTIPV_MAX - 1 moves, at the root alone; for the
// first line, no move at all.
bool SearchWorker::root_line_taken(Move m) const {
    for (int i = 0; i < multipv_line_; i++)
        if (lines_[size_t(i)].move == m)
            return true;
    return false;
}

// MultiPV: line k from its search, just completed -- the root's best move,
// which the search always has (a line never runs out of moves: there are
// no more lines than root moves), its score, its seldepth and its line, as
// record_iteration() takes the line.
void SearchWorker::save_line(int k, Score score) {
    assert(root_best_move_ != MOVE_NONE);
    RootLine& line = lines_[size_t(k)];
    line.move      = root_best_move_;
    line.score     = score;
    line.seldepth  = stats_.seldepth;
    if (pv_length_[0] > 0 && pv_table_[0][0] == root_best_move_) {
        std::copy(pv_table_[0], pv_table_[0] + pv_length_[0], line.pv);
        line.pv_length = pv_length_[0];
    } else {
        line.pv[0]     = root_best_move_;
        line.pv_length = 1;
    }
}

// MultiPV: the iteration's lines as one block of info lines, the best first
// -- "multipv 1" to "multipv <count>" --, together as UCI asks of the
// lines of one iteration. Each gives its own seldepth, score and line; the
// nodes, the time and the rest are the search's at the moment of printing,
// the same in every line. Like the single line, the block counts as
// substantive output for the heartbeat.
void SearchWorker::print_lines(const Board& board, int count, int depth) {
    const int64_t  elapsed     = TM.elapsed_ms();
    const uint64_t total_nodes = search_nodes();
    const uint64_t nps = (elapsed > 0)
                       ? total_nodes * 1000 / uint64_t(elapsed) : 0;
    for (int i = 0; i < count; i++) {
        const RootLine& line = lines_[size_t(i)];
        std::cout << "info depth "  << depth
                  << " seldepth "   << line.seldepth
                  << " multipv "    << i + 1
                  << " score "      << uci_score(shown_score(line.score))
                  << " nodes "      << total_nodes
                  << " nps "        << nps;
        if (pool_.tb_in_use())
            std::cout << " tbhits " << search_tbhits();
        std::cout << " time "     << elapsed
                  << " hashfull " << TT.hashfull();
        print_pv_line(board, line.pv, line.pv_length);
        std::cout << "\n";
    }
    std::cout << std::flush;
    last_heartbeat_ms_ = elapsed;
}

// Aspiration windows: search with a narrow window around the previous
// iteration's score. Saves nodes when the true score is close to the
// expected value. On failure, widen the window on the failing side and
// re-search. Only applied at depth >= 4 -- below that scores are too
// unstable to narrow around. Each thread runs its own: a helper's window
// follows the helper's own scores.
Score SearchWorker::aspiration_search(Board& board, int depth, Score previous,
                                      int& fail_highs) {
    // Whether the root's side to move is in check, which negamax() takes
    // from its caller (search.h): the same root position for every window.
    const bool in_check = board.in_check();

    if (depth < 4 || is_decisive_score(previous)) {
        // Full window for early depths, or when the previous score was
        // decisive -- a mate or a tablebase result, a proof rather than an
        // estimate. Scores that near the ends of the range would make the
        // window wrap around or sit entirely outside the valid range,
        // causing unnecessary re-searches or pathological behavior. A previous
        // score of 0 gets the window like any other: by depth 4 there is
        // always a previous score, and 0 -- a balanced or drawn position
        // -- is a common one, which used to cost every later iteration
        // the full window.
        return negamax(board, -SCORE_INFINITE, SCORE_INFINITE, depth, 0,
                       in_check);
    }

    // Start with a narrow window centered on the previous score.
    Score alpha_asp = previous - ASP_WINDOW;
    Score beta_asp  = previous + ASP_WINDOW;
    Score delta     = ASP_WINDOW;

    while (true) {
        const Score score = negamax(board, alpha_asp, beta_asp, depth, 0,
                                    in_check);

        // Abort propagation: if the search was aborted, exit immediately.
        if (abort_search_)
            return score;

        if (score <= alpha_asp) {
            // Fail-low: score is below our window. Widen on the low side only.
            // Do NOT modify beta_asp -- squeezing the upper bound risks an
            // artificial fail-high on re-search (yo-yo effect) when TT and
            // LMR interactions cause the score to rebound above the narrowed
            // ceiling. Standard: only ever widen in the failing direction.
            // The new bound is the score less delta; the next widening
            // doubles it. The log line shows both: the delta applied
            // here and the next one.
            int old_alpha = alpha_asp;
            const Score applied = delta;
            alpha_asp = std::max(score - delta, -SCORE_INFINITE);
            delta    *= 2;

            // What the iteration proved at the root does not survive
            // a fail-low (root_first_ and root_raised_, search.h): the
            // search again may start from another move, the one the
            // failed search scored highest, and a move that beats
            // its lowered alpha is not shown better than the last
            // iteration's best, which only failed below the old one.
            root_first_  = MOVE_NONE;
            root_raised_ = MOVE_NONE;

            // The log line, the main thread's alone -- the helpers print
            // nothing --, and the first MultiPV line's alone (multipv_line_,
            // search.h). The elapsed time is formatted as h:mm:ss,ms
            // (format_time(), timeman.h), and the score as every summary
            // gives a score (text_score()): "+35cp", "mate 2", a tablebase
            // result as the info lines show it -- never the internal
            // number of a mate or of a tablebase score. The window's
            // bounds are printed as the search holds them: they are bounds,
            // not scores, and the widest is SCORE_INFINITE.
            if (index_ == 0 && multipv_line_ == 0) {
                char t_now[32];
                format_time(t_now, sizeof(t_now), TM.elapsed_ms());
                std::cout << "info string AW: fail-low"
                          << " depth " << depth
                          << " score " << text_score(score)
                          << " -- window [" << old_alpha << ", " << beta_asp << "]"
                          << " -> [" << alpha_asp << ", " << beta_asp << "]"
                          << " delta " << applied << " (next " << delta << ")"
                          << " [" << t_now << "]\n" << std::flush;
            }
        } else if (score >= beta_asp) {
            // Fail-high: score is above our window. Widen on the high
            // side only: the score plus delta, which then doubles, as
            // on a fail-low.
            int old_beta = beta_asp;
            const Score applied = delta;
            beta_asp = std::min(score + delta, SCORE_INFINITE);
            delta   *= 2;
            fail_highs++;

            // The log line, as on a fail-low: the time through
            // format_time(), the score through text_score().
            if (index_ == 0 && multipv_line_ == 0) {
                char t_now[32];
                format_time(t_now, sizeof(t_now), TM.elapsed_ms());
                std::cout << "info string AW: fail-high"
                          << " depth " << depth
                          << " score " << text_score(score)
                          << " -- window [" << alpha_asp << ", " << old_beta << "]"
                          << " -> [" << alpha_asp << ", " << beta_asp << "]"
                          << " delta " << applied << " (next " << delta << ")"
                          << " [" << t_now << "]\n" << std::flush;
            }
        } else {
            // Score is inside the window -- search is complete for this depth.
            return score;
        }
    }
}

// Out of line ([[gnu::noinline]]): it runs once every 2048 nodes, and
// inlined into negamax() and quiescence() it would only grow their code and
// their stack frames, which every ply of a line pays for. The published
// counts, the nodes and the tablebase hits, are relaxed stores -- plain
// moves on x86-64 -- of the counters the search increments as plain
// integers. The main thread keeps its old question, the time manager's
// (TM.should_stop()), and adds the node limit shared with the helpers; a
// helper asks only whether the main thread has told it to stop, and never
// reads the time manager, whose limits the main thread writes during the
// search (extend_time() can raise the hard limit).
[[gnu::noinline]] bool SearchWorker::poll_stop() {
    const uint64_t nodes = stats_.nodes + stats_.qnodes;
    nodes_published_.store(nodes, std::memory_order_relaxed);
    tbhits_published_.store(stats_.tbhits, std::memory_order_relaxed);

    if (index_ != 0)
        return pool_.helpers_stop_.load(std::memory_order_relaxed);

    return TM.should_stop()
        || (shared_node_limit_ && nodes + pool_.helper_nodes() >= shared_node_limit_);
}

uint64_t SearchWorker::search_nodes() const {
    const uint64_t own = stats_.nodes + stats_.qnodes;
    return index_ == 0 ? own + pool_.helper_nodes() : own;
}

uint64_t SearchWorker::search_tbhits() const {
    return index_ == 0 ? stats_.tbhits + pool_.helper_tbhits() : stats_.tbhits;
}

// =============================================================================
// THE HELPERS' SEARCH
// =============================================================================
// Lazy SMP: every helper runs the main thread's iterative deepening on its
// own copy of the root, with its own aspiration windows, histories and
// killers, sharing only the transposition table and the correction
// history's position tables (search.h). Nothing tells a helper which part
// of the tree to search. The threads start together and drift apart on
// their own -- the timing of each decides what it finds in the table, and
// what it finds reorders its moves -- and every result each one stores is
// there for the others to use: the main thread's iterations complete sooner
// on what the helpers have already searched. The move is the one the
// threads vote for when the search ends (Search::vote()), the time and the
// output the main thread's (go()).
//
// A helper has no limit of its own -- no clock, no depth, no node limit --
// and no output: it searches until the main thread's signal (poll_stop(),
// and the test at each iteration's start, which spares it starting another
// iteration once told to stop). Its result is its opinion (opinion_), which
// votes for the move when the search ends (Search::vote()); it publishes
// the exact counts, nodes and tablebase hits, before it returns, for the
// totals the main thread prints after stop_helpers(). The forced-move and
// mate-in-1 shortcuts and the rules of "go infinite" and of pondering are
// the main thread's; the reuse of an interrupted iteration's move is every
// thread's, for its opinion.
void SearchWorker::help(Board& board) {
    reset_search_state();
    node_limit_        = 0;
    shared_node_limit_ = 0;

    Score last_score = 0;
    for (int depth = 1; depth <= MAX_PLY - 1; depth++) {
        if (pool_.helpers_stop_.load(std::memory_order_relaxed))
            break;

        begin_iteration(depth);

        int fail_highs = 0;  // Counted by aspiration_search(); a helper has no use for it
        const Score score = aspiration_search(board, depth, last_score, fail_highs);
        if (abort_search_) {
            // What the interrupted iteration proved, as go() keeps it: a
            // root move that beat the last completed iteration's best after
            // that move was searched first, and that no later search of the
            // iteration found below alpha (root_first_, root_raised_).
            if (depth > 1 && root_raised_ != MOVE_NONE
                && root_first_ == opinion_.move && root_raised_ != opinion_.move
                && board.is_legal(root_raised_))
                record_interrupted(root_raised_);
            break;
        }
        last_score = score;

        // The completed iteration's move, for the vote: only a legal one
        // (MOVE_NONE when the position has none).
        const Move move = root_best_move_;
        if (move != MOVE_NONE && board.is_legal(move))
            record_iteration(move, score, depth);
    }

    nodes_published_.store(stats_.nodes + stats_.qnodes, std::memory_order_relaxed);
    tbhits_published_.store(stats_.tbhits, std::memory_order_relaxed);
}

#ifdef FACON_DEBUG
// =============================================================================
// SEARCH PROFILE REPORT (FACON_DEBUG builds only)
// =============================================================================
// add() sums two profiles counter by counter. print() writes the report that
// "bench" and the "profile" command show (uci.cpp): each count with the share
// or average that makes it comparable across versions, whose trees differ in
// size. Each share names its whole -- all nodes, the expanded nodes, the
// moves searched, the tries -- on its own line.

// tt_store() counts a store at TT_STORE_EMPTY plus the outcome's rank in
// TTStore (tt.h): the two lists must stay in the same order.
static_assert(SearchProfile::TT_STORE_EMPTY     + int(TTStore::EMPTY)
                  == SearchProfile::TT_STORE_EMPTY
           && SearchProfile::TT_STORE_EMPTY     + int(TTStore::SAME_REPLACED)
                  == SearchProfile::TT_STORE_SAME
           && SearchProfile::TT_STORE_EMPTY     + int(TTStore::SAME_KEPT)
                  == SearchProfile::TT_STORE_SAME_KEPT
           && SearchProfile::TT_STORE_EMPTY     + int(TTStore::OLDER_SEARCH)
                  == SearchProfile::TT_STORE_OLDER
           && SearchProfile::TT_STORE_EMPTY     + int(TTStore::THIS_SEARCH)
                  == SearchProfile::TT_STORE_CURRENT,
              "the profile's TT store counters must follow TTStore");

void SearchProfile::add(const SearchProfile& other) {
    for (int i = 0; i < COUNTERS; i++)
        count[i] += other.count[i];
}

void SearchProfile::print(std::ostream& out) const {
    // The label column: the longest label ("later moves at PV nodes") is 23
    // characters, so 26 leaves a gap before the values.
    constexpr int LABEL_W = 26;
    // Decimals: one for the shares that move by whole points from one
    // version to the next; two for the ones that sit near or below 1%
    // (re-searches, the PV share) and for the averages (plies, moves, the
    // place of the cutting move), where one decimal would hide the change.
    constexpr int COARSE = 1;
    constexpr int FINE   = 2;

    // part as a percentage of whole, and the average sum / n -- both 0 when
    // the whole is empty, so a profile without searches prints zeros.
    auto pct = [](uint64_t part, uint64_t whole) {
        return whole ? 100.0 * double(part) / double(whole) : 0.0;
    };
    auto avg = [](uint64_t sum, uint64_t n) {
        return n ? double(sum) / double(n) : 0.0;
    };
    // A number with a fixed count of decimals, as text.
    auto num = [](double value, int decimals) {
        std::ostringstream t;
        t << std::fixed << std::setprecision(decimals) << value;
        return t.str();
    };

    const uint64_t* c        = count;
    // The node count the engine reports. A main-search node passed to
    // quiescence at depth 0 is in NODES and in QNODES, and the engine counts
    // it once (SearchStats, search.h).
    const uint64_t  nodes    = c[NODES] - c[TO_QUIESCENCE] + c[QNODES];
    const uint64_t  expanded = c[PV_NODES] + c[NONPV_NODES];
    const uint64_t  pruned   = c[RFP_CUTS] + c[RAZOR_CUTS]
                             + c[NMP_CUTS] + c[PROBCUT_CUTS];

    // The report is built in a string stream and written in one piece, so
    // the caller's stream keeps its formatting flags.
    std::ostringstream s;
    // One line of the report: indented, the label padded to LABEL_W, then
    // whatever the caller streams after it.
    auto line = [&s](const char* label) -> std::ostringstream& {
        s << "  " << std::left << std::setw(LABEL_W) << label << std::right;
        return s;
    };

    s << "Search profile\n";
    line("nodes") << nodes << " = main search " << c[NODES]
                  << " - to quiescence " << c[TO_QUIESCENCE]
                  << " + quiescence " << c[QNODES]
                  << " (" << num(pct(c[QNODES], nodes), COARSE) << "%)\n";

    s << "Main search\n";
    line("in check, extended") << c[IN_CHECK] << "\n";
    line("draws") << c[DRAWS] << " (repetition, 50-move rule)\n";
    line("depth 0, to quiescence") << c[TO_QUIESCENCE] << "\n";
    line("TT hits") << c[TT_HITS]
                    << " (" << num(pct(c[TT_HITS], c[NODES]), COARSE)
                    << "% of main-search nodes), cutoffs " << c[TT_CUTOFFS]
                    << " (" << num(pct(c[TT_CUTOFFS], c[NODES]), COARSE) << "%)\n";
    // The stores written, by what they replaced; a store that kept the same
    // position's deeper entry wrote nothing and is counted apart.
    const uint64_t written = c[TT_STORE_EMPTY] + c[TT_STORE_SAME]
                           + c[TT_STORE_OLDER] + c[TT_STORE_CURRENT];
    line("TT stores") << written << ", by both searches: into an empty entry "
                      << num(pct(c[TT_STORE_EMPTY], written), COARSE)
                      << "%, the same position "
                      << num(pct(c[TT_STORE_SAME], written), COARSE)
                      << "%, an earlier search's "
                      << num(pct(c[TT_STORE_OLDER], written), COARSE)
                      << "%, this search's "
                      << num(pct(c[TT_STORE_CURRENT], written), COARSE) << "%\n";
    line("  not stored") << c[TT_STORE_SAME_KEPT]
                         << " (the same position, deeper, kept)\n";
    line("expanded") << expanded << ": PV " << c[PV_NODES]
                     << " (" << num(pct(c[PV_NODES], expanded), FINE)
                     << "%), non-PV " << c[NONPV_NODES]
                     << "; IIR at " << c[IIR] << "\n";

    s << "Whole nodes pruned (share of expanded nodes)\n";
    line("reverse futility") << c[RFP_CUTS]
                             << " (" << num(pct(c[RFP_CUTS], expanded), COARSE)
                             << "%)\n";
    line("razoring") << c[RAZOR_CUTS]
                     << " (" << num(pct(c[RAZOR_CUTS], expanded), COARSE) << "%), "
                     << num(pct(c[RAZOR_CUTS], c[RAZOR_TRIES]), COARSE) << "% of "
                     << c[RAZOR_TRIES] << " tries\n";
    line("null move") << c[NMP_CUTS]
                      << " (" << num(pct(c[NMP_CUTS], expanded), COARSE) << "%), "
                      << num(pct(c[NMP_CUTS], c[NMP_TRIES]), COARSE) << "% of "
                      << c[NMP_TRIES] << " tries, reduced "
                      << num(avg(c[NMP_PLIES], c[NMP_TRIES]), FINE)
                      << " plies on average\n";
    line("ProbCut") << c[PROBCUT_CUTS]
                    << " (" << num(pct(c[PROBCUT_CUTS], expanded), COARSE) << "%), "
                    << num(pct(c[PROBCUT_CUTS], c[PROBCUT_TRIES]), COARSE) << "% of "
                    << c[PROBCUT_TRIES] << " tries\n";

    s << "Moves\n";
    line("searched") << c[MOVES_SEARCHED] << "\n";
    line("LMR") << c[LMR_REDUCED] << " reduced ("
                << num(pct(c[LMR_REDUCED], c[MOVES_SEARCHED]), COARSE)
                << "% of the moves searched), "
                << num(avg(c[LMR_PLIES], c[LMR_REDUCED]), FINE)
                << " plies on average\n";
    line("LMR re-searches")
        << c[LMR_RESEARCHES]
        << " (" << num(pct(c[LMR_RESEARCHES], c[LMR_REDUCED]), FINE)
        << "% of the reduced), " << c[LMR_RESEARCHES_PV] << " at PV nodes; "
        << c[LMR_DEEPER] << " one ply deeper, " << c[LMR_SHALLOWER]
        << " one ply shallower (" << c[LMR_NOT_RESEARCHED]
        << " of them not searched again)\n";
    line("later moves at PV nodes")
        << c[PVS_SCOUTS] << " searched with a zero window, not reduced; "
        << c[PVS_RESEARCHES] << " again with the open window, "
        << c[PVS_RESEARCH_LOWS] << " of them back at or below alpha\n";
    line("late move pruning") << "at " << c[LMP_NODES] << " nodes\n";
    line("futility pruning") << "at " << c[FUTILITY_NODES] << " nodes, "
                             << c[FUTILITY_NODES_PV] << " of them PV nodes\n";
    line("singular extensions")
        << c[SINGULAR_EXTENSIONS] << ", "
        << num(pct(c[SINGULAR_EXTENSIONS], c[SINGULAR_TRIES]), COARSE)
        << "% of " << c[SINGULAR_TRIES] << " verifications\n";

    s << "How expanded nodes end (share of expanded nodes)\n";
    line("pruned, as above") << pruned
                             << " (" << num(pct(pruned, expanded), COARSE) << "%)\n";
    line("cutoff") << c[CUTOFFS]
                   << " (" << num(pct(c[CUTOFFS], expanded), COARSE) << "%), "
                   << c[CUTOFFS_PV] << " at PV nodes\n";
    line("fail-low") << c[FAIL_LOWS]
                     << " (" << num(pct(c[FAIL_LOWS], expanded), COARSE) << "%), "
                     << c[FAIL_LOWS_PV] << " at PV nodes, "
                     << num(avg(c[FAIL_LOW_MOVES], c[FAIL_LOWS]), FINE)
                     << " moves searched on average\n";
    line("exact") << c[EXACTS]
                  << " (" << num(pct(c[EXACTS], expanded), COARSE)
                  << "%), PV nodes only\n";
    line("no legal move") << c[NO_LEGAL_MOVE] << "\n";

    s << "Cutoffs (share of cutoffs)\n";
    line("by the first move")
        << num(pct(c[CUTOFF_AT_1], c[CUTOFFS]), COARSE) << "%, average place "
        << num(avg(c[CUTOFF_PLACE_SUM], c[CUTOFFS]), FINE) << "\n";
    line("by place");
    for (int i = 0; i < CUTOFF_BUCKETS; i++) {
        // "8+" for the last place, which also counts every later one.
        s << (i > 0 ? "  " : "") << (i + 1) << (i == CUTOFF_BUCKETS - 1 ? "+" : "")
          << ": " << num(pct(c[CUTOFF_AT_1 + i], c[CUTOFFS]), COARSE) << "%";
    }
    s << "\n";
    // The share of the cutoffs one kind of move made.
    auto kind = [&](int counter) { return num(pct(c[counter], c[CUTOFFS]), COARSE); };
    line("by kind") << "TT move " << kind(CUTOFF_BY_TT)
                    << "%, capture " << kind(CUTOFF_BY_CAPTURE)
                    << "%, killer " << kind(CUTOFF_BY_KILLER)
                    << "%, countermove " << kind(CUTOFF_BY_COUNTER)
                    << "%, other quiet " << kind(CUTOFF_BY_QUIET) << "%\n";

    s << "Quiescence\n";
    line("in check") << c[Q_IN_CHECK]
                     << " (" << num(pct(c[Q_IN_CHECK], c[QNODES]), COARSE)
                     << "% of quiescence nodes)\n";
    line("stand pat cutoffs")
        << c[Q_STAND_PAT_CUTS]
        << " (" << num(pct(c[Q_STAND_PAT_CUTS], c[QNODES]), COARSE) << "%)\n";
    line("moves searched") << c[Q_MOVES] << "\n";
    line("cutoffs by a move") << c[Q_CUTOFFS] << "\n";
    line("TT hits") << c[Q_TT_HITS]
                    << " (" << num(pct(c[Q_TT_HITS], c[QNODES]), COARSE)
                    << "% of quiescence nodes), cutoffs " << c[Q_TT_CUTOFFS]
                    << " (" << num(pct(c[Q_TT_CUTOFFS], c[QNODES]), COARSE)
                    << "%)\n";
    line("TT stores") << c[Q_TT_STORES] << "\n";

    out << s.str();
}

// =============================================================================
// PRUNING LOG (FACON_DEBUG builds only)
// =============================================================================
// note() keeps each kind's sample (PruneLog in search.h): the first SAMPLES
// decisions outright, then the n-th one in place of a random record with
// probability SAMPLES / n, which keeps every decision so far in the sample
// with that same probability. The random numbers come from xorshift64 (shifts
// 13, 7, 17), one generator for the whole log; get_fen() runs only for a
// decision that is kept.

void PruneLog::note(Kind kind, const Board& board, int ply, int depth,
                    Score alpha, Score beta) {
    const uint64_t n = ++seen[kind];
    std::vector<Record>& sample = records[kind];
    if (sample.size() < size_t(SAMPLES)) {
        sample.push_back({board.get_fen(), ply, depth, alpha, beta});
        return;
    }
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 7;
    rng_ ^= rng_ << 17;
    const uint64_t slot = rng_ % n;
    if (slot < uint64_t(SAMPLES))
        sample[slot] = {board.get_fen(), ply, depth, alpha, beta};
}

const char* PruneLog::name(int kind) {
    // The profile report's names for the same prunings, then the reduction
    // kinds, in Kind's order.
    static const char* const NAMES[KINDS] = {
        "reverse futility", "razoring", "null move", "ProbCut",
        "late move pruning", "futility pruning",
        "LMR at PV nodes", "LMR killer, countermove", "LMR gives check",
        "LMR good history", "LMR bad history",
        "LMR cut, not improving", "LMR cut, improving",
        "LMR all, not improving", "LMR all, improving"
    };
    return NAMES[kind];
}

PruneLog::Kind SearchWorker::reduction_kind(bool pv_node,
                                            bool killer_or_counter,
                                            bool gives_check, int history,
                                            bool cut_node, bool improving) {
    if (pv_node)                             return PruneLog::LMR_PV;
    if (killer_or_counter)                   return PruneLog::LMR_KILLER;
    if (gives_check)                         return PruneLog::LMR_CHECK;
    // The history adjustment acts from LMR_HISTORY_DIVISOR on, either way.
    if (history >=  LMR_HISTORY_DIVISOR)     return PruneLog::LMR_GOOD_HISTORY;
    if (history <= -LMR_HISTORY_DIVISOR)     return PruneLog::LMR_BAD_HISTORY;
    if (cut_node)
        return improving ? PruneLog::LMR_CUT_IMPROVING
                         : PruneLog::LMR_CUT_NOT_IMPROVING;
    return improving ? PruneLog::LMR_ALL_IMPROVING
                     : PruneLog::LMR_ALL_NOT_IMPROVING;
}

// A move futility pruning skips is made and legal already. One late move
// pruning skips was never made: it is made here, recorded unless it leaves
// its own king in check -- an illegal move is no decision, and the search
// would have skipped it anyway -- and unmade, which leaves the board as it
// found it.
void SearchWorker::log_skipped_move(PruneLog::Kind kind, Board& board,
                                    Move m, bool made, int ply, int depth,
                                    Score alpha, Score beta) {
    if (made) {
        prune_log_.note(kind, board, ply + 1, depth - 1, alpha, beta);
        return;
    }
    board.make_move(m);
    // After make_move, the side that moved is ~side_to_move.
    if (!board.is_attacked(board.king_square(~board.side_to_move),
                           board.side_to_move))
        prune_log_.note(kind, board, ply + 1, depth - 1, alpha, beta);
    board.unmake_move(m);
}

// The per-search state reset as go() resets it (reset_search_state(): the
// node counters, the abort flag, the move-ordering tables -- the evasions
// are ordered by the history, halved here as go() halves it), the node
// limit of a thread searching alone, the TT's generation and the clock --
// then one quiescence search from ply 0 with the full window, whose value
// is exact. It runs on the calling thread, the main thread's worker alone.
Score SearchWorker::quiescence_value(Board& board) {
    reset_search_state();
    node_limit_        = TM.node_limit;
    shared_node_limit_ = 0;
    TT.new_search();
    TM.start(board.side_to_move);
    return quiescence(board, -SCORE_INFINITE, SCORE_INFINITE, 0,
                      board.in_check());
}
#endif
