// =============================================================================
// Last modified: 2026-11-28 13:41
// eval.cpp -- Static position evaluation
//
// Implements the static evaluation: evaluate(), which assigns a score (in
// centipawns, from the side-to-move's perspective) to a board position
// without performing any search, together with the coefficient trace and the
// per-group breakdown of the "eval" command -- all three produced by one
// walk over the position (see THE EVALUATION WALK below). Components:
//
//   - Material balance (piece values from eval.h)
//   - Piece-square tables (tapered MG/EG, defined below)
//   - Pawn structure (isolated, doubled and backward pawns, the isolated
//     and backward ones also when exposed on their file; passed pawns; pawns
//     side by side, defended pawns and candidate passers, by rank; weak
//     levers; islands)
//   - Positional terms (mobility; open files, rook on 7th, rooks defending
//     each other, trapped rook; bishop pair; knight and bishop outposts, a
//     knight one move from an outpost, knights and bishops behind or
//     blocking a pawn, a bishop's own pawns on its colour, long diagonals)
//   - Piece tropism (tunable per-piece bonus for proximity to the enemy king,
//     bucketed by Chebyshev distance)
//   - King safety: pawn shelter and storm, and the king danger -- the attack
//     on each king, from the attackers of its zone to the open files at it,
//     as a sum that a transform turns into a penalty growing faster than it
//   - Threats: what is attacked, by what, and whether it is held; restricted
//     squares, squares that hit the queen, overloaded defenders, threatening
//     pawn pushes
//   - Tempo, and the passed pawns in play: the kings near them, the square
//     in front and the path to promotion, rooks and queens behind them
//   - Complexity: the endgame value made larger or smaller by the pawns on
//     the board, pawns on both flanks and pawn endings, never past zero
//   - Mopup term (drives toward mate in pawnless winning endings)
//   - Endgame scaling (shrinks drawish material signatures toward zero)
//
// Output convention: positive = good for the side to move, negative = bad.
// All values are in centipawns (100 = one pawn). Game phase is tracked on
// a 0..256 scale, with 256 = full middlegame material and 0 = pure endgame
// (only kings on the board); see game_phase() below.
//
// Facon 1.0 -- Oxido
//   - Initial implementation: material plus one piece-square table per
//     piece, the king's interpolated between a middlegame and an endgame
//     table by the game phase (the non-pawn material left); the score is
//     White's minus Black's, from the side to move's point of view.
//
// Facon 1.1 -- Herrumbre
//   - King safety: penalty for enemy pieces attacking the king zone.
//     The king zone is the king's square plus all adjacent squares (up to 9
//     squares total). Each enemy piece type has an attack weight, and the
//     penalty grows quadratically with the total weight. Scaled by game phase
//     so it only applies in the middlegame.
//
// Facon 1.2 -- Rojo Vivo
//   - Mopup evaluation: in pawnless endings with a decisive material
//     advantage, adds a bonus to the winning side for: (a) pushing the
//     losing king toward a corner (Manhattan distance from central region),
//     and (b) closing the distance between kings (14 - manhattan_distance).
//     Activated only when no pawns remain and the raw material+PST advantage
//     exceeds MOPUP_THRESHOLD. Constants defined in eval.h.
//
// Facon 1.3 -- Yunque
//   - Pawn structure evaluation: five terms computed via bitboard operations
//     with no per-square loops. All terms are from White's perspective and
//     mirrored for Black by flipping rank bits.
//     * Isolated pawns: no friendly pawns on adjacent files. Penalty per pawn.
//     * Doubled pawns: more than one pawn on the same file. Penalty per extra.
//     * Backward pawns: cannot advance safely, cannot be supported by a
//       friendly pawn. Penalty per pawn.
//     * Passed pawns: no enemy pawn can block or attack on the path to
//       promotion. Bonus scaled by rank (rank 7 = largest bonus).
//     * Connected pawns: supported diagonally by a friendly pawn. Small bonus.
//     Constants defined in eval.h.
//
// Facon 1.4 -- Hoja
//   - Positional evaluation (positional_eval): mobility for knights, bishops,
//     rooks, queens (count of pseudo-legal squares, excluding own pieces).
//     Rook on open/semi-open files and 7th rank. Bishop pair bonus. Knight
//     outpost bonus for knights that cannot be attacked by enemy pawns.
//     All terms computed via bitboard operations, constants in eval.h.
//
// Facon 1.5 -- Espiga
//   - evaluate_verbose(): debug helper that prints a per-component breakdown
//     of evaluate() to stdout. Reproduces the exact logic of evaluate() but
//     accumulates each term separately. Called from the UCI "eval" command.
//     Not in the search hot path.
//   - game_phase() inversion fix: the function returned the opposite of its
//     documented contract -- 0 in startpos (should have been 256 = middlegame)
//     and 256 in pure endgame (should have been 0). Consumers (king_safety,
//     pst_value for the king) were written assuming the documented contract,
//     so they silently used the wrong tables: king_safety returned 0 in the
//     middlegame (zeroed by phase_mg=0), and pst_value used PST_KING_EG
//     instead of PST_KING_MG from move 1 (incentivizing centralizing the king
//     from the opening). The fix inverts the counting: phase now starts at 0
//     and adds material present, instead of starting at TOTAL_PHASE and
//     subtracting material absent. Consumers are unchanged. Bench signature
//     changes (expected: evaluation values move, alpha-beta cutoffs change,
//     node counts shift).
//   - Knight outpost forward_mask fix: the forward_mask used to disqualify
//     outposts incorrectly included the knight's own rank, causing
//     false-negatives when an enemy pawn sat on the same rank in an adjacent
//     file. Such pawns cannot attack the knight (pawns capture diagonally
//     forward, not horizontally), so they should not disqualify the outpost.
//     Fix: forward_mask is now STRICTLY ahead of the knight. Includes a guard
//     against undefined behavior (1ULL << 64) for the edge case of a white
//     knight on rank 8 (which can occur in endgames).
//   - eval command label fix: the game_phase line in the "eval" output said
//     "0 = endgame, 256 = middlegame", which was misleading because phase
//     reflects non-pawn material remaining and does not distinguish opening
//     from middlegame. Corrected to "0 = bare kings, 256 = full non-pawn
//     material" -- factually accurate.
//   - Mopup insufficient material guard extended: the guard for drawn
//     endgames now covers K+N+N vs K and K+B+B vs K (when both bishops are
//     on same-colored squares), in addition to the previously covered K+B
//     vs K and K+N vs K. Without these additions the strong side's material
//     exceeded MOPUP_THRESHOLD and corner-chasing activated in theoretically
//     drawn positions, causing the engine to refuse draws and wander.
//     K+B+B with opposite-colored bishops correctly remains a winning
//     endgame and continues to trigger mopup.
//   - Knight outpost refactor: the previous outpost detection was incomplete
//     -- it required only that the square not be attackable by enemy pawns,
//     but the documented design also called for friendly pawn support, which
//     was never implemented. The bonus was a flat 20cp regardless of how
//     anchored the knight was. Refactored to two tiers:
//     KNIGHT_OUTPOST_REACHABLE (10cp, no friendly pawn support) and
//     KNIGHT_OUTPOST_SUPPORTED (25cp, supported by a friendly pawn).
//     Following the convention used by other HCE engines.
//   - evaluate_verbose() label fix: the "skipped: |partial| below threshold"
//     message was emitted in cases where mopup_eval was actually called and
//     returned 0 due to its insufficient material guard. Added a third
//     explanatory branch: "(skipped: insufficient material in mopup)" for
//     the cases where partial DOES exceed the threshold but the position
//     is a theoretical draw (KB vs K, KN vs K, KNN vs K, KBB same color vs K).
//
// Note on drawn pawnless endings: a "fix" was attempted that overrode the
// final score to 0 when mopup_eval correctly identified a drawn material
// configuration (KB vs K, KN vs K, KNN vs K, KBB same color vs K). The
// override was logically correct (these endings are theoretically drawn)
// but caused measurable gameplay regression in extended testing: the engine
// became less motivated to reach positions that propagated such draws back
// through search, even when intermediate positions along the way were
// genuinely winning. The override was reverted. The underlying limitation
// -- evaluate() reports the raw material count for these pawnless endings
// rather than recognizing them as draws -- is acknowledged and deferred
// to a future version with proper material-signature endgame recognition.
//
// Facon 1.6 -- Temple
//   - PSTs refactored to fully tapered form. Each non-king PST (pawn,
//     knight, bishop, rook, queen) is now stored as two separate tables,
//     PST_<piece>_MG and PST_<piece>_EG, interpolated at lookup time by
//     game_phase -- the same shape PST_KING_MG / PST_KING_EG already used.
//     Initial values: each MG and EG pair holds identical values, equal to
//     the previous single table, so the static evaluation is mathematically
//     unchanged. The duplication is the refactor; positional refinement
//     (pulling MG and EG apart) is the next step.
//   - pst_value() unified: the per-piece-type switch now selects one (MG,EG)
//     pair and runs the same interpolation formula for all piece types.
//     The previous code had a fast-path returning the raw table value for
//     the five non-king types and only interpolated the king. The new path
//     is uniform; with MG == EG the interpolation is an algebraic identity,
//     so values produced are bit-identical to the previous version.
//   - Comment audit pass: comments across this file (and its companion
//     eval.h) revised for completeness and didactic clarity. PSTs now
//     document the chess intuition behind each table's shape; the mirror
//     trick in pst_value() is explained with a concrete example; the
//     double-counting of the queen in king_safety() is justified; the
//     historical note inside game_phase() is condensed into a contract
//     statement. Em dashes and other non-ASCII punctuation in comments
//     replaced with ASCII equivalents for portability. No functional
//     changes.
//   - Pawn structure refactored to tapered form. The five hand-set
//     constants (isolated, doubled, backward, connected, passed-by-rank)
//     are each split into MG and EG variants. pawn_structure() now takes
//     phase_mg as a parameter, accumulates two running totals -- one for
//     middlegame, one for endgame -- across all five terms and both sides,
//     and blends them with a single integer division at the end (the
//     "blend-of-difference" convention; see notes in pawn_structure()).
//     Initial values: every MG equals its corresponding EG, so the blend
//     returns the same value the pre-tapered code did. Bench signature
//     is preserved bit-for-bit at the starting state of 1.6.
//   - Positional evaluation refactored to tapered form. Same shape as the
//     pawn-structure refactor: the ten positional constants (mobility per
//     piece type, rook open/semi-open file and 7th rank, bishop pair, the
//     two knight-outpost tiers) are each split into MG and EG variants.
//     positional_eval() now takes phase_mg, accumulates running mg/eg
//     totals across all terms and both sides, and blends them with a single
//     integer division at the end (Option B). Initial values: every MG
//     equals its corresponding EG, so bench signature is preserved.
//     With this change the entire eval (PSTs, pawn structure, positional
//     terms) is uniformly tapered. King safety stays single-valued and
//     remains the only intentional exception, since its quadratic shape
//     makes a linear MG/EG split poorly behaved -- it will be reformulated
//     as a tunable lookup table later in 1.6.
//   - Material + PST loop refactored to "blend-of-totals" (Option B).
//     pst_value() was retired; two new helpers, pst_mg_value() and
//     pst_eg_value(), return the raw MG and EG table entries respectively
//     (no internal blend). The loop in evaluate() now accumulates mg_score
//     and eg_score directly -- both include material (phase-independent,
//     identical in MG and EG) and the corresponding raw PST term -- and a
//     single blend formula at the end produces the score. evaluate_verbose()
//     mirrors the same shape internally; its displayed "PST" line still
//     shows the same blended figure users saw before.
//     Why this matters. pawn_structure() and positional_eval() already used
//     Option B; the material+PST loop was the last component on per-piece
//     Option A. With the loop unified, the full evaluation produces a single
//     phase blend per call, which is the convention any external evaluation
//     tooling will consume.
//     Bench signature changes by a small amount. The king PST has MG != EG
//     by design -- a king on rank 1 scores +20 in MG and -50 in EG, because
//     the king should hide in the corner in the middlegame and march to the
//     centre in the endgame. With one piece having unequal MG and EG,
//     reordering the blend (per-piece in Option A vs single global blend in
//     Option B) shifts integer truncation by up to ~1 cp per position.
//     Non-king PSTs all have MG == EG in 1.6's initial state, so they
//     contribute zero to the shift. The signature change is expected and
//     is documented in the per-version notes (project rule 3.4).
//   - Tunable weights centralized into a single flat array.
//     `eval_weights[NUM_WEIGHTS]` (934 entries) holds every weight the
//     calibration can adjust. Reads in pawn_structure(), positional_eval(),
//     pst_mg_value(), and pst_eg_value() now look up `eval_weights[...]`
//     instead of the previously-named compile-time constants. All previous
//     per-weight constexpr (PAWN_ISOLATED_MG, MOBILITY_KNIGHT_MG, etc.) and
//     all per-piece PST arrays (PST_PAWN_MG[64] etc.) are removed; their
//     values are now the initial entries of `eval_weights`. Material values
//     (PIECE_VALUE), king-safety constants (KING_ATTACK_WEIGHT, SAFETY_SCALE),
//     mopup constants and game-phase tables remain as compile-time data:
//     they are out of the tuning scope by design and do not need to be
//     mutable. The change is pure storage refactor -- the evaluate() loop
//     reads from the array exactly the same numbers it previously read from
//     named constants, in the same order. Bench signature is preserved
//     bit-for-bit.
//   - Eval trace mode. trace_evaluate() walks the same code paths that
//     evaluate() does but, instead of multiplying counts by weights and
//     accumulating a score, it counts how many times each eval_weights[]
//     slot would have been added (white contributions positive, black
//     contributions negative). The result is a coefficient vector that
//     external evaluation tooling can use to reconstruct evaluate(board)
//     and, more importantly, to recompute the score under hypothetical
//     alternate weight sets without re-running the full eval machinery.
//     The phase_mg of the original blend is stored alongside the vector
//     so the consumer can reapply the exact blend the engine used.
//     Mopup (not tunable, no MG/EG split) is accumulated into a single
//     `additional_score` scalar from White's perspective, together with
//     material. King safety used to live there too but is now a tunable
//     group recorded in the coefficient vector like every other tuned term.
//
//     The contract is bit-exact:
//
//         evaluate(board) ==
//             score_from_trace(trace, eval_weights, board.side_to_move)
//
//     for every legal position. score_from_trace() applies the same blend
//     formula evaluate() uses internally, so when called with the live
//     eval_weights[] it must match the engine score exactly. A divergence
//     means trace_evaluate() has a bug -- some feature is being counted
//     wrong, or some feature contributing to the score is missing from
//     the coefficient vector entirely.
//
//     trace_evaluate() and score_from_trace() are not called from search.
//     Bench signature is preserved bit-for-bit.
//   - First fitted weight set integrated. The eval_weights[] initialiser
//     now holds values fitted against a large corpus of labelled quiet
//     positions, instead of the original hand-set values. Material was modelled
//     as a separate tunable during tuning and then folded back into the PSTs
//     (see the big comment on the eval_weights[] definition), so PIECE_VALUE
//     stays fixed at 100/320/330/500/900 while the evaluation reproduces what
//     the fit optimised. This is the first change of the 1.6 cycle that
//     intentionally alters playing strength, so bench signature changes and
//     self-play vs the previous dev is expected to show a real Elo delta (the
//     whole point of the change).
//   - Weight-group offsets converted from enum to constexpr int (in eval.h).
//     Eliminates the C++20 -Wdeprecated-enum-enum-conversion warnings that
//     arose from summing two different enum types in index arithmetic
//     (GROUP_START + offset). Identical generated code; bench signature
//     preserved bit-for-bit. No change to this file's logic -- listed here
//     only because the per-version notes track the whole eval subsystem.
//   - King safety reformulated from a quadratic penalty into a sum of linear,
//     tunable terms, and moved into eval_weights[] (new KING_SAFETY group,
//     16 slots appended at offset 820; NUM_WEIGHTS 820 -> 836). The old
//     KING_ATTACK_WEIGHT[] table and SAFETY_SCALE quadratic are gone. The new
//     form has two families: a per-attacker-type weight (knight, bishop, rook,
//     queen) added once per attacking piece, and an attacker-count bucket
//     (1, 2, 3, 4+) added once according to how many pieces attack the zone.
//     The buckets are binary features, so the model stays linear (a hard
//     requirement for the linear fit) while still letting the count term grow
//     non-linearly; the 4+ bucket is a structural ceiling, so the unbounded
//     penalties that sank the earlier hand-set quadratic attempt cannot occur.
//     The queen's old double-count is dropped -- it is one attacker with its
//     own tuned weight. king_safety() now returns raw MG/EG penalties that
//     evaluate() folds into its single end-of-function blend, and
//     trace_evaluate() records the king-safety counts as coefficients (no
//     longer in additional_score), so the term is tuned jointly with every
//     other weight. The evaluate() == score_from_trace() bit-exact contract
//     is preserved (verified on king-attack positions). This alters playing
//     strength and the bench signature; the weights ship at hand-set seed
//     values here and are then fitted (the fitted build is what is
//     measured by self-play).
//   - Piece tropism added as a new tunable group (TROPISM, 32 slots appended
//     at offset 836; NUM_WEIGHTS 836 -> 868). For each knight, bishop, rook
//     and queen, the Chebyshev distance to the enemy king is bucketed into
//     {1, 2, 3, 4+} and the corresponding (piece, bucket) weight is added.
//     Bucketing keeps the model linear (required for tuning) while letting the
//     distance->value curve be non-linear. This reintroduces a feature that
//     measured neutral when hand-set in 1.5; here it is fitted. Chebyshev
//     distance (a new helper) is used deliberately instead of the Manhattan
//     king_distance() in mopup -- concentric king-pressure rings vs corralling
//     a lone king, different geometries for different purposes. Folded into the
//     single evaluate() blend and recorded as trace coefficients, so the
//     evaluate() == score_from_trace() contract holds to within 3 cp of
//     blend rounding (evaluate() applied the tapered blend in four places,
//     the reconstruction in one; integer division does not distribute over
//     addition). Alters playing strength and the bench
//     signature; ships at hand-set seeds and is then tuned.
//   - Pawn shelter/storm added as a new tunable group (SHELTER_STORM, 32 slots
//     appended at offset 868). Scores the pawns in front of each king as two
//     families. Shelter: for the king's file and the two adjacent files, the
//     friendly pawn nearest the king shelters it, scored by the rank gap
//     bucketed into {1, 2, 3, 4+}, where a file with no friendly pawn maps to
//     the 4+ (worst) bucket. Storm: enemy pawns advancing on those same files
//     are a threat, also bucketed by distance. Tapered, folded into the single
//     evaluate() blend, and recorded as trace coefficients. Ships at hand-set
//     seeds and is then tuned.
//   - King safety extended with a second tunable group (KING_SAFETY_V2, 16
//     slots appended at offset 900), complementing the attacker-based
//     KING_SAFETY group. Two families, scored per king and tapered. Open files
//     toward the king: the king's file and the two adjacent files are each
//     classified as open (no pawns) or semi-open (no friendly pawns), with the
//     king's own file weighted separately from the adjacent ones. Safe checks:
//     squares from which an enemy piece could deliver check without being
//     captured, counted per attacking piece type. Folded into the single
//     evaluate() blend and recorded as trace coefficients. Ships at hand-set
//     seeds and is then tuned.
//   - Positional refinement group added (POSITIONAL2, appended at offset 916),
//     a small thematic set of features each validated by self-play before
//     inclusion. Tempo: a side-to-move bonus, the one term that captures who
//     is on move. Bishop outpost: a bishop on an advanced square no enemy pawn
//     can challenge, with a larger bonus when a friendly pawn supports it
//     (mirrors the existing knight outpost). Passed-pawn refinement: for each
//     passed pawn, king proximity (own king near the pawn is good, enemy king
//     near is bad, weighted to the endgame), blockade (an enemy piece on the
//     stop square neutralizes the pawn, a minor more effectively than a major),
//     free path (a clear run to promotion), and protection (the pawn defended
//     by a friendly pawn). All terms are tapered, folded into the single
//     evaluate() blend, and recorded as trace coefficients. Each ships at
//     hand-set seeds and is then tuned.
//
// Facon 1.7 -- Filo
//   - Single-blend evaluation. evaluate() previously applied the tapered
//     MG/EG blend in four places: the main accumulation plus three helpers
//     (pawn_structure, positional_eval, positional2) that returned
//     pre-blended scores. Integer division does not distribute over
//     addition, so evaluate() and score_from_trace() -- which blends the
//     summed coefficients once -- could legitimately differ by up to 3 cp
//     in intermediate phases, and the strict-equality fidelity check in
//     the "trace" command reported those benign rounding deltas as bugs.
//     evaluate() now mirrors the EvalTrace decomposition exactly: every
//     tuned term accumulates raw MG/EG totals, material (phase-independent,
//     not tuned) accumulates exactly in an additional term outside the
//     blend, and one blend -- the same expression score_from_trace()
//     applies -- collapses the poles. evaluate() == score_from_trace()
//     now holds bit-for-bit by construction, and the strict fidelity check
//     is correct as written. Alters the bench signature (rounding deltas
//     of a few cp on mid-phase positions change the search tree).
//   - All seven eval helpers (king_safety, tropism, shelter_storm,
//     king_safety_v2, pawn_structure, positional_eval, positional2) are now
//     raw extractors: void functions filling MG/EG out-parameters, no
//     phase parameter, no internal blend. The only tapered blend in the
//     evaluation path lives in evaluate(). evaluate_verbose() blends
//     locally for its per-component display rows and recomputes its total
//     with the evaluate() expression, so the displayed total is now
//     bit-exact as well.
//   - pawn_structure() split into a pure computation
//     (pawn_structure_compute) and a caching wrapper keyed by
//     Board::pawn_hash. The cached values are bit-identical to the
//     computed ones, so the bench fingerprint must NOT move. Compiled out
//     of the calibration build via FACON_NO_PAWN_CACHE.
//   - Threat evaluation: six attacker/victim families counted from the
//     attack maps the mobility sweep already builds, in both
//     positional_eval() and the parallel walk in trace_evaluate(). The
//     counting itself lives in one shared function so the two paths cannot
//     disagree about what a threat is.
//
// Facon 1.8 -- Cabo
//   - One evaluation walk. evaluate(), trace_evaluate() and the breakdown
//     behind the "eval" command used to be three walks written separately
//     and kept in step by hand, and the third had drifted: its total left out
//     the threat term, and the endgame scale it applied was never shown,
//     while its comments promised a bit-exact total and a scale row. Now one
//     class template, EvalWalk<Recorder>, computes the score with the same
//     code in every mode. Every tuned term passes through one function,
//     term(), which adds its weights to the running poles and hands the term
//     to a recorder: an empty one for evaluate(), whose calls compile to
//     nothing; one that counts coefficients for the trace; one that keeps
//     per-group, per-side poles for the breakdown. A term is written once,
//     so the three outputs cannot disagree about it.
//   - Each piece's attack set is computed once. The piece sweep visits every
//     knight, bishop, rook and queen of a side a single time and feeds, from
//     that one attack set, mobility, the count of attackers on the enemy king
//     zone and the per-type attack maps; the safe checks and the threats read
//     those maps afterwards. Before, a slider's magic lookup ran four times
//     per evaluation (its mobility, the enemy king's zone, the defender's map,
//     the attacker's reach). Tropism and the bishop outpost ride the same
//     pass instead of a second loop over the pieces. The values are identical,
//     so the bench signature does not move.
//   - The pawn cache moved into EvalContext (eval.h), owned by the caller, so
//     the static table and its FACON_NO_PAWN_CACHE build switch are gone. Only
//     evaluate() reads the cache: the trace and the breakdown need every term,
//     so they always compute the pawn structure, which makes trace_evaluate()
//     safe to call from several threads as it is.
//   - The mopup decision and the endgame scale are taken once, by the walk,
//     from its own running score; the trace used to rebuild that score twice
//     with a temporary blend just to decide them. cannot_force_mate() is the
//     only definition of insufficient mating material (the breakdown kept a
//     copy of its conditions to explain a missing mopup; it now reports the
//     walk's own reason), and mopup_eval() became mopup_bonus(), without the
//     guard the walk now applies before calling it.
//   - The material + PST loop takes each piece's slot from a table, without a
//     switch per lookup; pst_mg_value() and pst_eg_value() are gone. The
//     passed-pawn test is written once, in is_passed_pawn(), which the pawn
//     structure now uses too.
//   - Comment corrections: the pawn cache is 256 KB (16-byte entries), not
//     192 KB; the passed-pawn bonus of relative rank 1 is reachable and fitted
//     (only ranks 0 and 7 stay zero); the backward-pawn note said isolated
//     pawns were excluded, but the code never excluded them (a pawn can carry
//     both penalties, as it always could); several helpers were still
//     described as returning blended scores; two section banners were out of
//     place. The banners of the eval_weights[] initialiser follow the
//     WEIGHT_GROUPS table, and its rows the layout the calibration tool emits;
//     values unchanged.
//   - evaluate() takes material and the piece-square terms from the board.
//     Board keeps each side's sums of exactly these entries current as
//     pieces move (Board::psq, maintained in board.cpp), so the walk adds
//     White's sums minus Black's instead of visiting every piece; the
//     values are identical, and the bench signature does not move. The
//     trace and the breakdown still visit the pieces, because they record
//     each term, so their checks against evaluate() compare the board's
//     running sums with a count from scratch. The piece-square slot table
//     moved to eval.h with pst_slot(), which the board's helpers and the
//     walk share.
//
// Facon 1.9 -- Vaina
//   - Comment corrections only; the evaluation is unchanged. The mopup's
//     king-proximity term ranges from 0 to 12, not to 14: the kings are
//     never adjacent, as eval.h already said. The clamp of game_phase()
//     guards against the extra pieces of any promotion, not of
//     "under-promotions". The walk's comment on the full attack maps no
//     longer refers to Board::attacked_by(), which is gone.
//   - Header: the 1.0 section, which this file lacked, added.
//   - Faster, with the same scores. The walk keeps one running total instead
//     of two: each (MG, EG) weight pair is packed into one 64-bit integer,
//     EG * 2^32 + MG, so a term costs one multiplication and one addition
//     instead of two of each, and finish() unpacks the two poles once. The
//     packed sums are plain integer sums, so the poles come out exactly as
//     before whenever they fit in an int -- which the two int totals
//     already needed. The packed copy of eval_weights[] is made on the first
//     evaluation, in any program that evaluates.
//   - The pawn cache also keeps each side's passed pawns, found by the pawn
//     terms anyway, so the passed-pawn refinements no longer test every pawn
//     on every evaluation.
//   - Comment correction: nothing writes eval_weights[] during tuning -- the
//     calibration tool reads it and fits its own copy of the parameters --,
//     as the comment on its definition said; the packed copy, like the
//     board's running sums, relies on that.
//   - Mobility by number of squares, over a new mobility area:
//       * Each knight, bishop, rook and queen scores the weight pair of the
//         number of squares it reaches, from its kind's table (eval.h),
//         instead of one weight per square. The tables started as the old
//         weight times the number, so that a piece reaching as many squares
//         as before scored what it scored before, until they were fitted
//         (below).
//       * The area leaves out the squares an enemy pawn attacks, as before;
//         those of our own pawns that are blocked or on their second or third
//         rank; and those of our king and queens. The squares of our other
//         pieces now count: until now every square of ours was left out.
//       * A piece pinned to its king counts only the squares of the pin's
//         line, its legal moves: king_blockers() finds the pieces alone on
//         the king's lines to the enemy sliders, the pinned pieces among
//         them, and piece_sweep() corrects their counts after its loops. The
//         attack maps keep each piece's whole attack set.
//       * term() divides the slot as unsigned, which saves the instructions
//         of a signed division now that a mobility slot depends on a count.
//   - Threats by attacker and victim, held or loose, replacing the six
//     families of 1.7:
//       * Two new maps per side. attacked2_: the squares the side attacks
//         at least twice, counting each pawn, piece and the king once. held_:
//         the squares the side holds -- attacks with a pawn, or at least once
//         and as often as the other side does, counting up to two. all_atk_
//         and attacked2_ are built piece by piece in the sweep, held_ in
//         run(); all_atk_ used to be assembled in run() from the per-type
//         maps.
//       * Each enemy piece a side attacks, and each enemy pawn it attacks
//         that the enemy does not hold, scores once: in the row of the
//         cheapest kind of piece attacking it (pawn, minor, rook, queen,
//         king), in the cell of its own kind, held or loose. The tuned values
//         of 1.7 were the seeds, until the cells were fitted (below): a
//         family's value in its held cells, that value plus the hanging one
//         in its loose cells, and the hanging value alone in the loose cells
//         of the pieces no family covered.
//       * New terms, seeded by hand and then fitted: loose pawns; restricted
//         squares; squares from which a knight or a slider would hit the
//         enemy queen; overloaded defenders. The threatening pawn push is the
//         same as before.
//       * threats() runs each side as an instance of a template on the color
//         (threat_terms()): with the color known when it is compiled, a
//         term's sign and its maps' addresses are constants, which saves
//         about 70 instructions per evaluation over taking the color as an
//         argument.
//   - Faster again, with the same scores:
//       * The king-pawn cache. A king's shelter and storm depend only on
//         where the pawns stand and where that king stands, so evaluate()
//         keeps their sum, per king, in a second cache of the EvalContext
//         (eval.h), under the pawns' key with the king's own Zobrist number
//         mixed in, and computes them only when the key is not there. Their
//         loop moved from king_terms() to king_pawn_terms(), which
//         king_pawns() runs on a miss, and always for the trace and the
//         breakdown.
//       * Tropism reads a piece's bucket from a table of every pair of
//         squares, built when the program is compiled (TROPISM_TABLE),
//         instead of computing the distance to the enemy king and its bucket
//         for every piece.
//     Together, the bench at depth 11 runs about 15% fewer instructions for
//     the same nodes.
//   - The mobility tables and the six threat groups fitted, every other
//     weight held at its value, against the corpus of labelled quiet
//     positions the other weights were fitted on: their rows of the
//     initialiser now hold the fitted values, in place of the seeds the two
//     items above describe.
//   - King danger, the group of the new SAFETY method (eval.h), replacing
//     KING_SAFETY and KING_SAFETY_V2: one danger sum for each king, which a
//     transform turns into a penalty that grows with the sum's square.
//       * The sum: the enemy pieces that reach the king zone, by kind, and
//         their attacks on it, scaled to the zone's size; the squares next
//         to the king that the enemy attacks and only the king defends; the
//         squares from which each kind of enemy piece can give check without
//         being taken, and those from which it would be taken; a missing
//         enemy queen; our pieces pinned to the king, and the enemy pieces
//         that would give check by moving; the enemy's attacks on the king's
//         flank, and its double attacks there; our knights and bishops in
//         the zone; the open and semi-open files at the king; and a
//         constant, which lets the fit move every sum at once.
//       * The gate: a king has a sum only when two enemy pieces reach its
//         zone, or one does and the enemy still has a queen.
//       * The transform: a penalty of the square of the sum over 1024 in the
//         middlegame and of the sum over 16 in the endgame, each when the
//         sum is positive (THE KING DANGER, below).
//       * The walk: king_danger() adds up the sums and adds the penalty to
//         the poles. The recorders see each danger term (danger_term()) and
//         each king's result (danger()) apart from the other terms: the
//         trace keeps each king's counts, the breakdown each side's penalty
//         and sums. score_from_trace() applies the transform.
//       * The sweep counts the attacks of the zone's attackers on it too
//         (zone_atk_), and the pieces alone on the lines from a king to the
//         enemy sliders, which gave the king's pinned pieces, give the enemy
//         pieces there as well (king_blockers()). The safe checks, which
//         every king had, are counted for a king past the gate alone, and by
//         square instead of once by kind; the open files, which the
//         king-pawn cache kept, too.
//       * The weights were seeded by hand, and then fitted (below).
//   - Shelter and storm:
//       * Only the pawns on a king's rank or ahead of it count, of either
//         side: the distance to a pawn was the difference of ranks either
//         way, so the pawns a king had left behind sheltered it, and the
//         enemy pawns that had gone past it stormed it.
//       * A storm pawn that one of ours blocks -- ours stands on the square
//         it would advance to -- scores in cells of its own (BLOCKED), apart
//         from one free to advance. The BLOCKED cells were seeded with the
//         weights of the storm, which every storm pawn scored before, and
//         then fitted (below).
//   - KING_DANGER, SHELTER_STORM and TROPISM fitted, every other weight
//     held at its value, against the same corpus: their rows of the
//     initialiser now hold the fitted values. Tropism joined the fit because
//     it also scores the pieces near a king.
//   - Pawn structure:
//       * Pawns side by side: a pawn with a pawn of its side beside it, on
//         the same rank, scores a pair for its relative rank (PAWN_PHALANX),
//         which no term counted before.
//       * Defended pawns by rank: CONNECTED, one pair for every pawn that a
//         pawn of its side defends, became PAWN_DEFENDED, a pair for each
//         relative rank of the defended pawn.
//       * Exposed: an isolated or a backward pawn, not passed, that no enemy
//         pawn stands in front of on its file takes a pair on top of its own.
//       * Weak levers, the pawns that two enemy pawns attack and none of
//         ours defends, and islands, the runs of adjacent files that hold
//         pawns of one side: a penalty per pawn and per island.
//       * All of them depend on the pawns alone, so the pawn cache keeps
//         them with the rest of the pawn structure.
//       * The weights were seeded by hand -- PAWN_DEFENDED's, at every rank,
//         with the value CONNECTED had -- and then fitted (below).
//   - PAWN_STRUCT, PASSED_BONUS, PAWN_PHALANX and PAWN_DEFENDED fitted,
//     every other weight held at its value, against the same corpus: their
//     rows of the initialiser now hold the fitted values. PASSED_BONUS
//     joined the fit because a passed pawn that has a pawn of its side
//     beside it, or one that defends it, now takes those pairs too.
//   - The passed pawns in play, in place of the passed-pawn refinement of
//     1.6 (POSITIONAL2's king proximity, blockade, free path, protection):
//       * Every term is a table by the passer's relative rank.
//       * The kings: the distance from each to the passer's stop square, the
//         square in front of it (PASSER_KING); 1.6 measured the distance to
//         the pawn.
//       * The square in front: an enemy piece on it, whatever its kind
//         (BLOCKED; 1.6 told a minor from a major); empty, and either not
//         attacked by the enemy or held by us (SAFE_ADVANCE, new)
//         (PASSER_PATH).
//       * The path: every square to promotion empty and attacked by no enemy
//         pawn, piece or king (SAFE_PATH; 1.6's free path asked only for the
//         squares to be empty) (PASSER_PATH).
//       * Behind: the first piece behind the pawn on its file, a rook or a
//         queen, of the pawn's side or of the enemy's (PASSER_ROOK, new).
//       * A passer defended by a pawn of its side had a pair of its own;
//         PAWN_DEFENDED scores it now, by rank, like any defended pawn.
//       * Candidate passers (PAWN_CANDIDATE, new): a pawn not passed, with
//         no enemy pawn in front of it on its file and at least as many of
//         its side's pawns on the adjacent files, beside or behind it, as
//         enemy pawns there ahead of it. They depend on the pawns alone and
//         are kept in the pawn cache.
//       * The weights were seeded by hand, from the values of the terms they
//         replace where there is one, and then fitted (below).
//   - PASSED_BONUS, PAWN_DEFENDED, PAWN_CANDIDATE, PASSER_KING, PASSER_PATH
//     and PASSER_ROOK fitted, every other weight held at its value, against
//     the same corpus: their rows of the initialiser now hold the fitted
//     values. PASSED_BONUS joined the fit because every term of a passer is
//     added to it, and PAWN_DEFENDED because it now scores the passer that a
//     pawn defends.
//   - The minor pieces, counted after the sweep in a function of their own,
//     minor_terms(), which takes the outposts over from the knight and
//     bishop loops:
//       * The outposts: one mask per side, the squares on its relative ranks
//         4 to 6 outside the enemy pawns' attack span, for knights and
//         bishops alike, where each piece tested the enemy pawns on its
//         adjacent files ahead of it. The squares are the same, and so are
//         the scores of the outpost pairs.
//       * A knight that is not on an outpost but can jump to one that a pawn
//         of its side defends, with no piece of its side on it (new).
//       * A knight or a bishop with a pawn of its side on the square in front
//         of it, and one with an enemy pawn there, which it blocks: a pair
//         for each kind and case (new).
//       * A bishop's own pawns on the squares of its colour, a pair for each,
//         and another for each of them that an enemy pawn in front of it
//         fixes there (new).
//       * A bishop on a long diagonal that sees both of its central squares,
//         or stands on one and sees the other, only the pawns counted as
//         blockers (new).
//   - The rooks:
//       * The seventh rank scores only a rook with enemy pawns on its rank or
//         the enemy king on its back rank; it scored any rook there.
//       * A rook defending a rook of its side, once for each, along its file
//         and along its rank (new).
//       * A trapped rook: on its back rank with its king, beyond the king as
//         seen from the centre, with no castling right left to that side and
//         at most two squares to go to (new). piece_attacks() now returns the
//         mobility count it scores, which the test reads.
//   - The new weights were seeded by hand, the seventh rank's pair with the
//     values it had, and then fitted (below).
//   - MINOR_PIECES, KNIGHT_OUTPOST, BISHOP_PAIR and ROOK_BONUSES fitted,
//     every other weight held at its value, against the same corpus: their
//     rows of the initialiser now hold the fitted values. KNIGHT_OUTPOST
//     joined the fit because a knight one jump from an outpost competes with
//     one on it, BISHOP_PAIR because with both bishops the pawns on their
//     colours add up to all the pawns, and the whole of ROOK_BONUSES because
//     its seventh-rank pair changed what it scores.
//   - The complexity (THE COMPLEXITY, below), the group of the new
//     COMPLEXITY method (eval.h):
//       * The terms, for the position: a constant, the pawns on the board,
//         pawns on both flanks, and no pieces but pawns. Their counts times
//         the group's endgame weights make one sum.
//       * The transform: the sum, with the sign of the endgame value -- the
//         endgame pole, every other term in it, plus material --, is added
//         to the endgame pole before the blend, but never more than the
//         whole value the other way, so the value keeps its sign or becomes
//         0. A value of 0 takes nothing.
//       * The walk: finish() applies it, through complexity(). The recorders
//         see the counts, the value, the sum and the adjustment
//         (complexity()): the trace keeps the counts, and the material apart
//         from the mopup; the breakdown the adjustment in the group's row,
//         and the value, the sum and the adjustment apart.
//       * The reconstruction: score_from_trace() applies the transform to
//         the poles of the trace, now taken by trace_poles(), which the new
//         endgame_value_from_trace() shares to give the value the transform
//         adjusts.
//       * The weights were seeded by hand, and then fitted (below).
//   - COMPLEXITY fitted, every other weight held at its value, against the
//     same corpus: its row of the initialiser now holds the fitted values.
//   - King and pawn against king, known exactly (finish()): with only the
//     kings and one pawn on the board, the bitbase (kpk.h) says whether the
//     side with the pawn wins, and endgame_scale() is not asked. A won
//     position gets KPK_WIN_BONUS for that side and no scale; a drawn one is
//     scaled by SCALE_KPK_DRAWN. The recorders see the bonus and the verdict
//     (kpk()): the trace adds the bonus to additional_score, the breakdown
//     keeps both, and score_from_breakdown() adds the bonus.
//   - Every weight fitted together, starting from the values in place,
//     against the same corpus: the whole initialiser now holds the fitted
//     values. Until now each change of this version had fitted its own
//     groups, every other weight held; fitted with the rest, the folded
//     material moved most, from the middlegame to the endgame (see the note
//     on the material, above the initialiser).
// =============================================================================

#include "eval.h"
#include "bitboard.h"
#include "kpk.h"
#include <algorithm>  // std::max, std::min
#include <cstdlib>    // std::abs

// =============================================================================
// EVAL_WEIGHTS DEFINITION AND INITIAL VALUES
// =============================================================================
// `eval_weights[NUM_WEIGHTS]` holds every tunable weight in the evaluation.
// The WEIGHT_GROUPS table in eval.h is its layout, and each banner below is
// that table's row for the group: name, slots, and what the group holds. The
// values come from the calibration tool, which emits this block in exactly
// this form (same banners, same rows), so a new fit replaces it without hand
// editing.
//
// The array is not `const`, but nothing writes it while a program runs: the
// calibration tool reads it -- for its starting values, and for each
// position's score from its trace -- and fits its own copy of the
// parameters. The evaluation's packed copy (see THE EVALUATION WALK) and the
// board's running sums are right only because of that (see the declaration
// in eval.h).
//
// Notation. Every group stores (MG, EG) pairs, so each row reads mg, eg, mg,
// eg, ... with two spaces between one pair and the next. A piece-square table
// takes eight rows of eight squares: the first row is rank 1 (a1..h1) and the
// last is rank 8, from White's perspective (index 0 = a1, index 63 = h8).
// Black pieces are mirrored vertically (sq ^ 56) before indexing; see the
// piece-square section below. A mobility table runs from 0 squares reached
// up, eight counts to a row.
//
// Material folded into the piece-square tables. The fit modelled material as
// five parameters of its own, while PIECE_VALUE stays fixed at
// 100/320/330/500/900; the fitted material was then folded into the tables,
// each entry holding fitted_material + fitted_entry - PIECE_VALUE (per
// phase), so the evaluation reproduces what the fit optimised. That is why
// the queen table runs from about +5 to +90 in MG and +490 to +650 in EG,
// and the rook table's EG entries all sit above +210 while its MG entries
// stay between about -55 and +20: the fit valued those pieces close to
// their fixed PIECE_VALUE in the middlegame and well above it in the
// endgame, and the difference lives in the table. The king table carries
// no fold (the king's material value is 0).
//
// All values are in centipawns (100 cp = one pawn). Negative entries are
// penalties for the side that owns the feature; positive entries are bonuses.

int eval_weights[NUM_WEIGHTS] = {
// ---- PAWN_STRUCT (offsets 0..15): isolated, doubled, backward; exposed isolated/backward; lever; island ----
        1,  -14,      0,  -18,      4,    1,     -1,    2,    -13,   -6,     20,    7,    -17,   13,      0,    0,
// ---- PASSED_BONUS (offsets 16..31): passed pawn by relative rank; ranks 0 and 7 unreachable, kept at 0 ----
        0,    0,     25,   13,    -27,   45,    -37,   64,      3,   85,    104,   86,    257,  108,      0,    0,
// ---- PAWN_PHALANX (offsets 32..47): pawn beside a pawn of its side, by relative rank; 0 and 7 kept at 0 ----
        0,    0,      3,   -2,      7,    5,     11,   11,     24,   32,     47,  107,   -146,  221,      0,    0,
// ---- PAWN_DEFENDED (offsets 48..63): pawn defended by a pawn, by relative rank; 0, 1 and 7 kept at 0 ----
        0,    0,      0,    0,     17,   14,     13,   11,     18,   23,     22,   77,    131,   96,      0,    0,
// ---- PAWN_CANDIDATE (offsets 64..79): candidate passer by relative rank; 0, 6 and 7 kept at 0 ----
        0,    0,      3,   -4,      4,    6,      3,   22,     12,   30,     41,   93,      0,    0,      0,    0,
// ---- PASSER_KING (offsets 80..111): passer: own king, enemy king distance to its stop square, by rank ----
        0,    0,      1,   -3,      5,   -9,     11,  -19,      5,  -24,    -10,  -24,    -26,  -16,      0,    0,
        0,    0,     -6,   -1,      0,    1,     -4,   13,     -4,   25,     -8,   43,      5,   45,      0,    0,
// ---- PASSER_PATH (offsets 112..159): passer: stop square blocked, stop square safe, path safe, by rank ----
        0,    0,    -21,   25,     -5,   13,     -2,   10,     -1,    9,    -10,   -6,    -48,  -61,      0,    0,
        0,    0,      6,   11,      8,    3,     10,   12,     12,   24,     26,   49,     21,  125,      0,    0,
        0,    0,    -77,   39,    -62,   23,    -80,   42,    -67,   58,    -46,  128,    -68,  111,      0,    0,
// ---- PASSER_ROOK (offsets 160..191): passer: rook or queen behind it, its own or the enemy's, by rank ----
        0,    0,      3,    6,      2,    7,     10,    5,      6,   21,     15,   32,      6,   21,      0,    0,
        0,    0,      7,   12,    -14,   -5,    -10,  -27,    -10,  -51,     53, -146,    100, -219,      0,    0,
// ---- MOBILITY_KNIGHT (offsets 192..209): knight by number of squares reached, 0 to 8 ----
      -16,  -21,     -8,   -7,      5,   18,     12,   26,     18,   33,     23,   43,     30,   43,     35,   44,
       36,   37,
// ---- MOBILITY_BISHOP (offsets 210..237): bishop by number of squares reached, 0 to 13 ----
      -25,  -17,     -6,   -5,      7,   15,     13,   30,     20,   38,     25,   47,     27,   54,     30,   56,
       31,   60,     32,   61,     41,   55,     41,   57,     43,   59,     39,   45,
// ---- MOBILITY_ROOK (offsets 238..267): rook by number of squares reached, 0 to 14 ----
        0, -116,     -1,  -11,     10,   -1,      7,    8,     10,   14,     10,   21,     11,   29,     13,   34,
       14,   39,     17,   45,     15,   51,     16,   56,     20,   58,     22,   56,     22,   61,
// ---- MOBILITY_QUEEN (offsets 268..323): queen by number of squares reached, 0 to 27 ----
      -12,   68,    -21,   -9,     -6,  -34,     12,  -68,     20,  -39,     26,  -14,     30,    9,     34,   24,
       39,   33,     43,   35,     48,   39,     51,   43,     54,   46,     57,   50,     60,   51,     67,   46,
       65,   56,     69,   53,     72,   50,     94,   25,     91,   25,    107,    4,    116,   -4,     88,   -1,
      102,   -6,     74,  -10,     35,  -29,      3,  -27,
// ---- ROOK_BONUSES (offsets 324..335): rook on open, semi-open file, seventh rank; defending a rook; trapped ----
       32,    8,     14,    6,    -19,   29,     13,   -3,     -1,   -1,    -49,  -11,
// ---- BISHOP_PAIR (offsets 336..337): both bishops on the board ----
       24,   67,
// ---- KNIGHT_OUTPOST (offsets 338..341): knight outpost, reachable and pawn-supported tiers ----
       13,   -1,     33,   20,
// ---- MINOR_PIECES (offsets 342..357): knight to outpost; minor behind/blocking pawn; bishop pawns, diagonal ----
       14,   19,      5,   10,      3,   25,      8,    1,      1,   33,     -2,   -6,     -3,  -10,     23,   18,
// ---- PST_PAWN (offsets 358..485): pawn square table, material folded in ----
      -31,   18,    -31,   18,    -31,   18,    -31,   18,    -31,   18,    -31,   18,    -31,   18,    -31,   18,
      -45,   41,    -41,   41,    -40,   37,    -37,   33,    -36,   49,    -22,   41,    -13,   31,    -43,   23,
      -52,   34,    -55,   30,    -46,   23,    -46,   23,    -40,   28,    -44,   28,    -33,   21,    -40,   17,
      -47,   40,    -48,   35,    -45,   21,    -30,   11,    -29,   13,    -33,   20,    -39,   29,    -41,   24,
      -39,   55,    -39,   39,    -36,   25,    -37,   10,    -20,   11,    -23,   21,    -30,   34,    -36,   38,
      -10,   50,    -26,   63,     -8,   39,     -6,   25,      1,   25,     31,   32,      8,   55,    -20,   59,
       -6,   76,     -7,   80,    -16,  110,     40,   68,     38,   72,     39,   68,    -22,   99,    -56,  106,
      -31,   18,    -31,   18,    -31,   18,    -31,   18,    -31,   18,    -31,   18,    -31,   18,    -31,   18,
// ---- PST_KNIGHT (offsets 486..613): knight square table, material folded in ----
       -3,   41,     27,   33,     26,   57,     44,   66,     50,   67,     48,   55,     33,   40,     36,   31,
       22,   44,     33,   53,     43,   59,     55,   66,     61,   62,     60,   60,     53,   46,     47,   62,
       30,   53,     47,   60,     58,   67,     59,   82,     74,   81,     66,   66,     69,   61,     58,   58,
       45,   64,     59,   67,     71,   81,     75,   86,     80,   92,     81,   78,     91,   67,     64,   66,
       44,   73,     63,   71,     75,   84,     82,   96,     70,   95,     80,   92,     62,   83,     65,   68,
       28,   67,     45,   68,     57,   89,     50,   98,     51,   99,     66,   71,     27,   72,     22,   61,
       17,   58,     33,   69,     41,   70,     48,   73,     37,   71,     50,   69,     29,   69,     29,   38,
      -82,  -16,    -78,   58,    -26,   73,      6,   56,     27,   67,    -33,   44,    -71,   50,    -48,  -47,
// ---- PST_BISHOP (offsets 614..741): bishop square table, material folded in ----
       61,   29,     87,   45,     67,   54,     64,   60,     75,   62,     59,   68,     78,   48,     79,   14,
       73,   51,     64,   35,     86,   49,     69,   65,     77,   62,     87,   60,     82,   40,     86,   40,
       64,   56,     88,   68,     66,   56,     77,   75,     85,   79,     70,   53,     91,   62,     85,   48,
       59,   55,     63,   66,     74,   76,     64,   61,     59,   58,     83,   69,     74,   67,     81,   44,
       51,   63,     68,   68,     72,   71,     47,   77,     54,   62,     73,   78,     74,   66,     48,   70,
       49,   71,     58,   67,     33,   61,     58,   76,     42,   85,     50,   70,     46,   75,     45,   73,
       50,   61,     30,   58,     55,   73,     38,   85,     40,   77,     40,   80,      1,   66,     20,   65,
       22,   54,     15,   77,      7,   77,    -27,   91,    -18,   82,      1,   71,     28,   69,    -13,   40,
// ---- PST_ROOK (offsets 742..869): rook square table, material folded in ----
      -15,  231,    -10,  232,     -6,  237,      2,  228,      7,  224,      2,  228,      5,  223,     -4,  215,
      -27,  228,    -23,  236,    -14,  237,    -11,  234,     -6,  228,      3,  223,     14,  214,    -19,  218,
      -32,  245,    -25,  243,    -25,  245,    -19,  242,     -7,  237,     -6,  232,     20,  219,     -2,  220,
      -31,  255,    -31,  259,    -25,  253,    -20,  252,    -20,  250,    -31,  254,    -10,  249,    -25,  244,
      -25,  270,    -12,  268,    -13,  269,    -23,  265,    -21,  257,    -11,  259,    -12,  265,    -25,  264,
      -25,  270,     -1,  265,    -12,  268,    -19,  261,     -5,  263,     -3,  262,     20,  265,    -14,  259,
       -1,  246,     -2,  253,      2,  258,      3,  248,    -22,  255,      1,  254,     -3,  256,     17,  244,
      -31,  276,    -39,  281,    -46,  287,    -54,  282,    -52,  280,    -47,  289,    -49,  298,    -15,  276,
// ---- PST_QUEEN (offsets 870..997): queen square table, material folded in ----
       39,  544,     49,  549,     47,  560,     47,  569,     53,  556,     48,  537,     52,  530,     61,  519,
       52,  539,     49,  548,     54,  554,     62,  553,     59,  559,     70,  531,     76,  505,     87,  492,
       51,  550,     54,  569,     50,  587,     48,  588,     53,  595,     52,  595,     67,  572,     61,  565,
       45,  571,     45,  600,     47,  597,     49,  615,     47,  612,     54,  597,     57,  591,     63,  581,
       39,  597,     56,  596,     60,  600,     48,  616,     48,  613,     51,  599,     54,  617,     43,  604,
       53,  583,     55,  583,     54,  614,     55,  612,     38,  628,     45,  611,     39,  602,     29,  616,
       46,  575,     49,  572,     46,  605,     28,  622,     17,  648,     32,  622,     30,  610,     72,  611,
        6,  577,      8,  572,     16,  594,     43,  574,     26,  594,     15,  611,     65,  547,     22,  586,
// ---- PST_KING (offsets 998..1125): king square table, no material fold (king value 0) ----
       25,  -99,     42,  -64,     27,  -40,    -13,  -30,     12,  -44,     -3,  -37,     26,  -60,     34, -105,
       42,  -62,      7,  -26,      3,  -18,    -16,   -8,    -19,   -5,     -8,  -15,     13,  -29,     23,  -55,
      -16,  -48,     14,  -20,    -17,    0,    -21,   11,    -14,    8,    -12,   -2,     -2,  -15,    -34,  -31,
      -43,  -39,     -7,  -14,    -32,   15,    -53,   30,    -46,   27,     -8,   10,    -21,   -1,    -82,  -17,
      -36,  -27,      4,    1,    -40,   29,    -42,   38,    -44,   43,     -3,   35,      1,   17,    -73,   -4,
      -84,   -6,     14,   19,    -21,   40,    -21,   47,     32,   56,     90,   39,     60,   30,     12,   -8,
      -91,  -15,    -34,   25,    -57,   41,     64,   12,      4,   39,     51,   38,     26,   44,    -14,   12,
       -7, -100,      6,  -69,    -27,  -25,     13,  -25,    -61,    9,    -45,    9,     -1,    2,     91, -121,
// ---- KING_DANGER (offsets 1126..1169): king zone attackers and attacks, weak ring, checks, pins, flank, files ----
      -88,  -77,     45,   31,     62,   40,     40,   18,     -9,   17,      4,  -16,     38,   -6,    175,   68,
      137,   44,    184,   61,     89,   17,     25,    4,   -202, -164,     36,   16,    105,   40,     10,  -17,
       19,   17,    -27,  -20,     -7,    5,      1,   14,      4,  -22,     15,    2,
// ---- TROPISM (offsets 1170..1201): N, B, R, Q distance to the enemy king; buckets 1, 2, 3, 4+ ----
      -27,   41,    -48,   52,    -58,   72,    -73,   73,    -60,   56,    -57,   74,    -69,   84,    -78,   91,
      -54,   93,    -48,   92,    -65,   99,    -82,  104,      8,    0,   -141,  175,   -141,  189,   -150,  189,
// ---- SHELTER_STORM (offsets 1202..1249): pawns in front: shelter, storm free or blocked, by file and distance ----
       30,   -3,     17,    5,      4,   -5,    -18,    0,     20,  -10,      5,   -3,      2,  -10,     -7,   -7,
       60,    2,     -2,    9,     10,    9,     22,    1,     -8,   20,    -46,    5,    -15,    5,      9,   -4,
        0,    0,     -1,  -23,     16,   -7,     39,   -6,    -21,   48,     -9,  -18,      4,   -9,     14,   -4,
// ---- POSITIONAL2 (offsets 1250..1255): tempo; bishop outpost, reachable and pawn-supported ----
       32,   40,      9,   -1,     40,   10,
// ---- THREAT_BY_PAWN (offsets 1256..1269): cheapest attacker a pawn; loose pawn, held/loose minor, rook, queen ----
       -2,   14,     74,   55,     68,   48,     86,   41,    105,   12,     94,  -20,     91,  -47,
// ---- THREAT_BY_MINOR (offsets 1270..1283): cheapest attacker a minor; loose pawn, held/loose minor, rook, queen ----
        6,   41,     24,   27,     51,   52,     57,   44,     84,   17,     66,   30,     80,   -9,
// ---- THREAT_BY_ROOK (offsets 1284..1297): cheapest attacker a rook; loose pawn, held/loose minor, rook, queen ----
       -1,   45,     11,    2,     35,   55,    -32,  -28,    -26,   24,     46,   83,     92,  -21,
// ---- THREAT_BY_QUEEN (offsets 1298..1311): cheapest attacker a queen; loose pawn, held/loose minor, rook, queen ----
       12,   -1,      0,    9,     34,   30,      7,  -13,     41,    6,    -14,  -91,     38,  -83,
// ---- THREAT_BY_KING (offsets 1312..1317): attacked by our king alone: loose pawn, minor, rook ----
      -27,   55,     66,   24,     89,   13,
// ---- THREAT_EXTRA (offsets 1318..1327): restricted squares; queen hits by knights, sliders; overload; push ----
        4,    0,     18,   -5,     22,   -1,     17,   10,     16,   10,
// ---- COMPLEXITY (offsets 1328..1335): bias, pawns, pawns on both flanks, pawn ending; MG slots kept at 0 ----
        0, -139,      0,    8,      0,   69,      0,   66
};


// =============================================================================
// GAME PHASE DETECTION
// =============================================================================
// Returns a 0..256 weight used to blend middlegame and endgame evaluation
// terms. 256 means "full non-pawn material on the board" (startpos, treated
// as full middlegame); 0 means "only kings left" (pure endgame). The
// transition is smooth: as material comes off, the weight drops gradually.
//
// Each piece type contributes to the raw phase count:
//   Knight=1, Bishop=1, Rook=2, Queen=4 (pawns and kings don't count)
// Maximum raw phase = 4*1 + 4*1 + 4*2 + 2*4 = 24 (full piece set, both sides).
// The result is then scaled to 0..256 for easy use in fixed-point blending
// (multiply by phase_mg / 256, no floating point needed).
//
// Contract: the function counts material PRESENT, not material absent, so
// 256 gives the middlegame poles their full weight and 0 the endgame poles --
// what the single blend at the end of the evaluation walk expects. (An
// earlier version of this function inverted the count, with all the
// downstream symptoms one would expect; the inversion was fixed in 1.5.)

static const int PHASE_VALUE[7] = { 0, 0, 1, 1, 2, 4, 0 };
constexpr int TOTAL_PHASE = 24;  // 4 knights + 4 bishops + 4 rooks + 2 queens

static int game_phase(const Board& board) {
    int phase = 0;
    // Sum phase contribution from every minor and major piece on the board.
    for (int pt = KNIGHT; pt <= QUEEN; pt++)
        phase += popcount(board.piece_bb(PieceType(pt))) * PHASE_VALUE[pt];
    // Clamp: promotions can put more pieces on the board than the starting
    // position had (a second queen, a third rook or minor piece), pushing
    // the raw count above TOTAL_PHASE. Cap it so the scaled result stays
    // within 0..256.
    phase = std::min(phase, TOTAL_PHASE);
    // Scale 0..TOTAL_PHASE linearly to 0..256, with rounding (+ TOTAL_PHASE/2).
    return (phase * 256 + TOTAL_PHASE / 2) / TOTAL_PHASE;
}

// =============================================================================
// GEOMETRY HELPERS
// =============================================================================

// Chebyshev distance between two squares: max(|file diff|, |rank diff|), i.e.
// the number of king moves between them. Range 0..7. Used by the passed-pawn
// king distances; tropism (piece to enemy king) reads the same distance,
// bucketed, from a table (TROPISM_TABLE below).
//
// Note this is deliberately a DIFFERENT metric from the Manhattan
// king_distance() used by mopup: mopup models corralling a lone king toward
// a corner (where Manhattan is the calibrated, validated choice), whereas
// tropism models concentric king-pressure rings. Same idea (king distance),
// different geometry, each suited to its purpose.
static inline int chebyshev_distance(Square a, Square b) {
    return std::max(std::abs(file_of(a) - file_of(b)),
                    std::abs(rank_of(a) - rank_of(b)));
}

// Tropism bucket: maps a Chebyshev distance (>=1 in practice; a piece is
// never on the enemy king's square) to its bucket index 0..3 for distances
// {1, 2, 3, 4+}. Distance 0 would also map to bucket 0 but cannot occur.
static constexpr int tropism_bucket(int dist) {
    if (dist <= 1) return 0;
    if (dist == 2) return 1;
    if (dist == 3) return 2;
    return 3;  // 4 or more
}

// The tropism bucket of every pair of squares: bucket[k][s] is
// tropism_bucket() of the Chebyshev distance between the squares k and s.
// The piece sweep reads it for every knight, bishop, rook and queen of every
// evaluation, with the enemy king's square first: the distance is symmetric,
// and in that order the pieces of a side, all measured against one king,
// read one row of 64 bytes. A table read is cheaper than computing the
// distance and its bucket each time. Built when the program is compiled, so
// it needs no initialisation call and every program that links eval.cpp has
// it. The distance is written out here rather than taken from
// chebyshev_distance(), which a compile-time function cannot call: file_of()
// and rank_of() (types.h) are not constexpr, and neither is std::abs in
// C++17. The file of a square is its low three bits and the rank the three
// above, as file_of() and rank_of() read them. 64 * 64 bytes = 4 KB.
struct TropismTable {
    uint8_t bucket[64][64];
    constexpr TropismTable() : bucket() {
        for (int k = 0; k < 64; k++) {
            for (int s = 0; s < 64; s++) {
                const int file_diff = (k & 7) - (s & 7);
                const int rank_diff = (k >> 3) - (s >> 3);
                const int files = file_diff < 0 ? -file_diff : file_diff;
                const int ranks = rank_diff < 0 ? -rank_diff : rank_diff;
                bucket[k][s] = uint8_t(tropism_bucket(files > ranks ? files : ranks));
            }
        }
    }
};
static constexpr TropismTable TROPISM_TABLE{};

// Shelter/storm bucket: a rank gap to bucket 0..3 for {1, 2, 3, 4+}. A gap
// of 0 is a pawn beside the king, on its rank (on the king's own file a pawn
// never shares the king's square), and shares the first bucket. "No pawn on
// the file" is passed as SS_DIST_NONE, a gap larger than the board, which
// lands in the 4+ bucket.
static constexpr int SS_DIST_NONE = 99;
static inline int shelter_storm_bucket(int gap) {
    if (gap <= 1) return 0;
    if (gap == 2) return 1;
    if (gap == 3) return 2;
    return 3;  // 4 or more, including SS_DIST_NONE
}

// Flood-fill a bitboard toward each promotion edge. Doubling each shift
// (8 -> 16 -> 32) covers the full board height in three OR-shift steps,
// since 8 + 16 + 32 = 56 = 7 rank shifts at most.
static inline Bitboard fill_north_bb(Bitboard b) {
    b |= b << 8; b |= b << 16; b |= b << 32;
    return b;
}
static inline Bitboard fill_south_bb(Bitboard b) {
    b |= b >> 8; b |= b >> 16; b |= b >> 32;
    return b;
}

// Is the pawn on `sq` (belonging to `us`) passed? A pawn is passed when no
// enemy pawn can block or capture it on its way to promotion: the union of
// its front file from the stop square forward and the two adjacent files
// from the stop square forward holds no enemy pawn. The union is built by
// flooding the stop square and the pawn's two diagonal attack squares to the
// promotion edge -- no per-rank loops. The one definition of "passed": the
// pawn structure applies it, and the passed-pawn refinements read the pawns
// it found (passed_ in the walk).
static inline bool is_passed_pawn(Square sq, Color us, Bitboard their_pawns) {
    Bitboard front, attack_forward;
    Square stop = (us == WHITE) ? Square(sq + 8) : Square(sq - 8);
    if (us == WHITE) {
        front          = fill_north_bb(square_bb(stop));
        attack_forward = fill_north_bb(pawn_attacks_bb(us, square_bb(sq)));
    } else {
        front          = fill_south_bb(square_bb(stop));
        attack_forward = fill_south_bb(pawn_attacks_bb(us, square_bb(sq)));
    }
    return !(their_pawns & (front | attack_forward));
}

// All squares of file f (0 = a-file .. 7 = h-file).
static inline Bitboard file_bb(int f) {
    return FILE_A_BB << f;
}

// The files adjacent to file f (f-1 and f+1, whichever exist), not f itself.
// A pawn is isolated when (our pawns & adjacent_files_bb(f)) is empty; the
// candidate passers look there for a pawn's helpers and sentries.
static inline Bitboard adjacent_files_bb(int f) {
    Bitboard adj = 0;
    if (f > 0) adj |= FILE_A_BB << (f - 1);
    if (f < 7) adj |= FILE_A_BB << (f + 1);
    return adj;
}

// The squares that two of `pawns` (pawns of side c) attack at once. A pawn
// takes forward to one side or the other, so a square two pawns attack has
// one on each diagonal behind it: it is among the squares attacked toward
// the east and among those attacked toward the west. The weak levers of the
// pawn structure use it.
static inline Bitboard pawn_double_attacks_bb(Color c, Bitboard pawns) {
    return (c == WHITE) ? (shift_north_east(pawns) & shift_north_west(pawns))
                        : (shift_south_east(pawns) & shift_south_west(pawns));
}

// Squares strictly ahead of `sq` from the point of view of side `us`: every
// rank above it for White, every rank below it for Black. The candidate
// passers use it to tell a pawn's sentries, ahead of it, from its helpers,
// beside or behind it; the king terms, to find the pawns in front of a king.
//
//   White: ranks STRICTLY > rank_of(sq). For a square on rank 8 (rank_of = 7)
//     the shift would be 1ULL << 64, undefined behaviour, so the mask is an
//     explicit 0 there (no rank lies above rank 8). A king does stand on rank
//     8, so the guard is real, not theoretical.
//   Black: ranks STRICTLY < rank_of(sq). On rank 1 (rank_of = 0) the shift is
//     0 and the mask is 0 -- no guard needed.
static inline Bitboard forward_ranks_bb(Square sq, Color us) {
    const int r = rank_of(sq);
    if (us == WHITE)
        return (r >= 7) ? 0ULL : ~((1ULL << (8 * (r + 1))) - 1);
    return (1ULL << (8 * r)) - 1;
}

// =============================================================================
// INSUFFICIENT MATERIAL, ENDGAME SCALING AND MOPUP
// =============================================================================

// True when `side` has no way to force checkmate against a lone king, no
// matter how the game goes: bare king, king and one minor, king and two
// knights, or king and two bishops that share a square colour. Opposite-
// coloured bishops DO mate, so they are excluded.
//
// The one definition of insufficient mating material, with two consumers,
// both in the evaluation walk: the mopup decision (no corner-chasing when the
// stronger side cannot mate) and the endgame scaling below. The breakdown
// of the "eval" command reports the walk's decision instead of re-deriving it.
static bool cannot_force_mate(const Board& board, Color side) {
    if (board.piece_bb(side, PAWN) || board.piece_bb(side, ROOK)
        || board.piece_bb(side, QUEEN))
        return false;

    Bitboard knights = board.piece_bb(side, KNIGHT);
    Bitboard bishops = board.piece_bb(side, BISHOP);
    int n = popcount(knights);
    int b = popcount(bishops);

    if (n + b <= 1) return true;        // K, K+N, K+B
    if (b == 0 && n == 2) return true;  // K+N+N -- drawn against best defence

    if (n == 0 && b == 2) {             // K+B+B -- drawn only on one colour
        Bitboard copy = bishops;
        Square s1 = pop_lsb(copy);
        Square s2 = pop_lsb(copy);
        return ((file_of(s1) + rank_of(s1)) & 1)
            == ((file_of(s2) + rank_of(s2)) & 1);
    }
    return false;                        // KBN, KRK, KQK, three minors, ...
}

// -----------------------------------------------------------------------------
// Endgame scaling
// -----------------------------------------------------------------------------
// Material signatures the engine should not treat at face value. The mopup
// decision stops the CHASING in a drawn pawnless ending, but without a scale
// the evaluation still scored KB vs K at the full value of the bishop --
// about +330 -- so the engine believed it was winning a dead draw, and would
// decline repetitions it should have taken.
//
// The fix is a multiplicative scale on the final score, never a clamp. See
// the SCALE_* constants in eval.h for why none of them is zero.
//
// A king and pawn against king is not judged here: the bitbase (kpk.h)
// knows its result, and finish() takes the factor from it in place of this
// function's -- none for a win, SCALE_KPK_DRAWN for a draw.
//
// `strong` is the side the score currently favours, exactly as the mopup
// decision picks it: from the sign of the score so far.
static int endgame_scale(const Board& board, Color strong) {
    // 1. The side that is ahead cannot force mate at all. This is the case
    //    that motivated the whole term.
    if (cannot_force_mate(board, strong))
        return SCALE_DRAWN;

    Color weak = ~strong;

    // 2. Rook against a single minor with no pawns anywhere: a theoretical
    //    draw with correct defence, though it is won often enough in
    //    practice that the score should shrink rather than vanish.
    if (board.piece_bb(PAWN) == 0
        && popcount(board.all_pieces(strong)) == 2
        && board.piece_bb(strong, ROOK)
        && popcount(board.all_pieces(weak)) == 2
        && (board.piece_bb(weak, KNIGHT) || board.piece_bb(weak, BISHOP)))
        return SCALE_DRAWISH;

    // 3. Opposite-coloured bishops and nothing else but pawns, with at most
    //    a one-pawn difference. The classic drawn-but-not-dead ending: the
    //    defending bishop covers squares the attacking one can never touch.
    //    Deliberately narrow -- a larger pawn edge often does win, and this
    //    is the first attempt at this family.
    if (board.piece_bb(KNIGHT) == 0 && board.piece_bb(ROOK) == 0
        && board.piece_bb(QUEEN) == 0
        && popcount(board.piece_bb(WHITE, BISHOP)) == 1
        && popcount(board.piece_bb(BLACK, BISHOP)) == 1) {
        Square ws = lsb(board.piece_bb(WHITE, BISHOP));
        Square bs = lsb(board.piece_bb(BLACK, BISHOP));
        bool opposite = (((file_of(ws) + rank_of(ws)) & 1)
                      != ((file_of(bs) + rank_of(bs)) & 1));
        int pawn_diff = std::abs(popcount(board.piece_bb(WHITE, PAWN))
                               - popcount(board.piece_bb(BLACK, PAWN)));
        if (opposite && pawn_diff <= 1)
            return SCALE_OCB;
    }

    return SCALE_NORMAL;
}

// -----------------------------------------------------------------------------
// Mopup
// -----------------------------------------------------------------------------
// In pawnless endings with a decisive material advantage, the PST king tables
// alone are insufficient to guide conversion -- the engine may wander without
// making progress. Mopup adds a bonus for two things:
//
//   1. Corner distance of the losing king: how far the weak king is from the
//      center. We want to maximize this -- a king in the corner has fewer
//      escape squares and is easier to checkmate.
//      Range: 0 (in the central 2x2 region) to 6 (corner). Computed as the
//      Manhattan distance from the d-e file range x ranks 4-5.
//
//   2. King proximity: the Manhattan distance between the two kings.
//      We want to minimize this, so we reward (14 - distance).
//      Range: 0..12. The kings are never adjacent, so the least distance
//      is 2 -- two squares apart on a rank or a file -- which scores 12; in
//      opposite corners the distance is 14 and the score 0.
//
// Activation (decided by the walk, in this order):
//   - No pawns remain on the board.
//   - The score so far is at least MOPUP_THRESHOLD (300 cp) from zero.
//     Below this threshold the position may be drawn -- mopup would make the
//     engine chase the opponent's king in a drawn endgame.
//   - The stronger side can force mate at all (cannot_force_mate() above).
//     K+B, K+N, K+N+N and K+B+B on one colour exceed the threshold on
//     material alone, yet no sequence of moves forces mate against best
//     defence; chasing there would make the engine refuse draws to wander.
// mopup_bonus() computes the bonus only; the walk has checked all three.

// Returns the Manhattan distance from the central 2x2 region of the board.
// The central region in 0-based indices is files 3..4 (d and e) and ranks
// 3..4 (the 4th and 5th ranks in 1-based chess notation). A square inside
// that region returns 0; the farther it is, the larger the result, up to 6
// for the four corners.
static int center_distance(Square sq) {
    int file = file_of(sq);
    int rank = rank_of(sq);
    // For each axis, take the distance to the nearest central coordinate
    // (file 3 or 4 horizontally, rank 3 or 4 vertically). max(3-x, x-4) is
    // non-negative when x is outside [3,4] and may be negative when x is
    // inside; the std::max(_, 0) below clamps that to 0.
    int fd = std::max(3 - file, file - 4);
    int rd = std::max(3 - rank, rank - 4);
    return std::max(fd, 0) + std::max(rd, 0);
}

// Returns the Manhattan distance between two squares (sum of file and rank
// differences). Used as a king-to-king distance proxy in mopup.
static int king_distance(Square a, Square b) {
    return std::abs(file_of(a) - file_of(b))
         + std::abs(rank_of(a) - rank_of(b));
}

// Returns the mopup bonus in centipawns from White's perspective: positive
// when White is the strong side, negative when Black is.
// strong_side: the side with the material advantage, which can force mate.
static Score mopup_bonus(const Board& board, Color strong_side) {
    Color  weak_side   = ~strong_side;
    Square strong_king = board.king_square(strong_side);
    Square weak_king   = board.king_square(weak_side);

    // The mopup bonus has two additive terms:
    //   1. Drive the weak king toward the corner: bonus grows with how far
    //      the weak king is from the centre (0 if centred, max 6 in a corner).
    //   2. Bring the strong king close: bonus grows as the kings get nearer
    //      (king_distance is Manhattan; subtracting from 14 inverts the sign
    //      so closer = higher).
    // These together encode the standard mating procedure: corral the lone
    // king into a corner using both kings working as a team.
    int bonus = MOPUP_CORNER_WEIGHT   *  center_distance(weak_king)
              + MOPUP_PROXIMITY_WEIGHT * (14 - king_distance(strong_king, weak_king));

    return (strong_side == WHITE) ? Score(bonus) : Score(-bonus);
}

// =============================================================================
// RECORDERS
// =============================================================================
// The evaluation walk below computes the score itself, with the same code
// in every mode. A recorder only observes what the walk adds. It is the
// walk's template parameter, so each recorder gets its own compiled copy of
// the walk and calls into an empty recorder disappear entirely.
//
// The interface every recorder provides:
//
//   kSeesTerms           true when the recorder must observe every term.
//                        When false, the walk may produce part of the score
//                        without visiting its terms one by one: from the
//                        caches of the EvalContext, the pawn-structure poles
//                        with the passed pawns, and each king's shelter and
//                        storm poles; from the board's running sums
//                        (Board::psq), material and the piece-square terms.
//   phase(p)             the phase weight of the position (0..256).
//   term(us, slot, n)    a tuned term: n occurrences, credited to side `us`,
//                        of the (MG, EG) weight pair whose MG slot is `slot`.
//                        `n` is the count for that side alone; the walk
//                        applies the White-minus-Black sign itself.
//   danger_term(us, offset, n)
//                        a term of the danger sums of the king of side `us`
//                        (the KING_DANGER group, the SAFETY method): n
//                        occurrences of the pair whose MG slot is
//                        KING_DANGER_START + offset. It reaches the score
//                        only through danger() below, never through term().
//   danger(us, sum_mg, sum_eg, pen_mg, pen_eg)
//                        the danger of the king of side `us`, after its last
//                        danger_term(): its two sums and the two penalties
//                        the transform made of them, which the walk
//                        subtracts from the side's score. Not called for a
//                        king the gate keeps out of the group.
//   complexity(counts, value, sum, adjust)
//                        the complexity of the position (the COMPLEXITY
//                        group, the COMPLEXITY method): `counts` holds the
//                        count of each pair of the group, as many as
//                        COMPLEXITY_SLOTS / 2, `value` is the endgame value
//                        the transform read, `sum` the counts times the
//                        endgame weights, and `adjust` what the transform
//                        made of them, which the walk adds to the endgame
//                        pole. Called once per evaluation.
//   material(us, v)      PIECE_VALUE v of one piece of side `us`.
//   mopup(v, status)     the mopup bonus (White's view, 0 when not applied)
//                        and the reason it was or was not applied.
//   kpk(v, status)       the KPK bonus (White's view, 0 unless the bitbase
//                        says the side with the pawn wins) and the
//                        bitbase's verdict, NOT_KPK when the board holds
//                        more than the kings and one pawn.
//   scale(f)             the endgame scale factor applied to the score.

// evaluate(): records nothing. Every call compiles to nothing, so the walk
// it drives is the bare score computation.
struct NoRecorder {
    static constexpr bool kSeesTerms = false;
    void phase(int) {}
    void term(Color, int, int) {}
    void danger_term(Color, int, int) {}
    void danger(Color, int, int, int, int) {}
    void complexity(const int*, int, int, int) {}
    void material(Color, Score) {}
    void mopup(Score, MopupStatus) {}
    void kpk(Score, KpkStatus) {}
    void scale(int) {}
};

// trace_evaluate(): counts, per eval_weights[] slot, how many times the walk
// added it, White counts positive and Black counts negative. Every tuned
// term contributes the same count to its MG and its EG slot (a feature
// occurs once, whatever the phase); the blend between the two happens only
// when the score is reconstructed. A danger term is counted for its king
// instead, in king_danger[][] (see EvalTrace in eval.h): the transform needs
// each king's sums, which a White-minus-Black count would mix. The counts of
// the complexity go to complexity[], for the position. Material, mopup and
// the KPK bonus, which are not in eval_weights[], go to additional_score, and
// the material to material as well: the complexity's transform reads it.
struct TraceRecorder {
    static constexpr bool kSeesTerms = true;
    EvalTrace& trace;

    void phase(int p) { trace.phase_mg = p; }
    void term(Color us, int slot, int count) {
        const int n = (us == WHITE) ? count : -count;
        trace.coefficients[slot]     += n;
        trace.coefficients[slot + 1] += n;
    }
    void danger_term(Color us, int offset, int count) {
        trace.king_danger[us][offset / 2] += count;
    }
    void danger(Color, int, int, int, int) {}
    void complexity(const int* counts, int, int, int) {
        for (int p = 0; p < COMPLEXITY_SLOTS / 2; p++)
            trace.complexity[p] = counts[p];
    }
    void material(Color us, Score v) {
        const Score n = (us == WHITE) ? v : -v;
        trace.additional_score += n;
        trace.material         += n;
    }
    void mopup(Score v, MopupStatus) { trace.additional_score += v; }
    void kpk(Score v, KpkStatus) { trace.additional_score += v; }
    void scale(int f) { trace.endgame_scale = f; }
};

// breakdown_evaluate(): keeps, per weight group and per side, the raw MG and
// EG poles the walk added -- count * weight, each side's own contribution
// from its own point of view. The group of a slot comes from the
// WEIGHT_GROUPS table (a short linear scan per term: a debug command can
// afford it). The KING_DANGER row gets each side's penalty, negated, which
// is what that side's danger added to the score; the danger terms
// themselves add nothing there, and each king's sums are kept apart. The
// COMPLEXITY row gets the complexity's adjustment, on the endgame pole of
// the side it helps -- White's when it is positive, Black's, negated, when
// it is negative --, and the value, the sum and the adjustment are kept.
struct BreakdownRecorder {
    static constexpr bool kSeesTerms = true;
    EvalBreakdown& out;

    void phase(int p) { out.phase_mg = p; }
    void term(Color us, int slot, int count) {
        const int g = weight_group_of(slot);
        out.mg[g][us] += count * eval_weights[slot];
        out.eg[g][us] += count * eval_weights[slot + 1];
    }
    void danger_term(Color, int, int) {}
    void danger(Color us, int sum_mg, int sum_eg, int pen_mg, int pen_eg) {
        const int g = weight_group_of(KING_DANGER_START);
        out.mg[g][us]       -= pen_mg;
        out.eg[g][us]       -= pen_eg;
        out.danger_gated[us] = true;
        out.danger_mg[us]    = sum_mg;
        out.danger_eg[us]    = sum_eg;
    }
    void complexity(const int*, int value, int sum, int adjust) {
        const int g = weight_group_of(COMPLEXITY_START);
        if (adjust > 0)
            out.eg[g][WHITE] += adjust;
        else
            out.eg[g][BLACK] -= adjust;
        out.complexity_value  = value;
        out.complexity_sum    = sum;
        out.complexity_adjust = adjust;
    }
    void material(Color us, Score v) { out.material[us] += v; }
    void mopup(Score v, MopupStatus status) {
        out.mopup        = v;
        out.mopup_status = status;
    }
    void kpk(Score v, KpkStatus status) {
        out.kpk        = v;
        out.kpk_status = status;
    }
    void scale(int f) { out.endgame_scale = f; }
};

// =============================================================================
// THE EVALUATION WALK
// =============================================================================
// One walk computes the static evaluation for every consumer: evaluate() (the
// search), trace_evaluate() (the coefficient vector) and breakdown_evaluate()
// (the "eval" command). It always computes the score; the Recorder template
// parameter only decides what is recorded on the way (see RECORDERS above).
//
// Accumulators. poles_ holds the running White-minus-Black totals of every
// TUNED term at its raw middlegame and endgame poles, both in one integer:
// MG total + EG total * 2^32 (see PACKED WEIGHTS below). material_ holds the
// non-tuned, phase-independent material exactly, outside the blend. At the
// end the two totals are taken apart, the complexity adjusts the endgame
// total, and one blend collapses them -- the only division of the poles that
// rounds, and the same expression score_from_trace() applies -- then mopup
// and the endgame scale are applied and the sign is set for the side to
// move.
//
// Every tuned term the walk visits goes through term(): it adds the weight
// pair to the poles and tells the recorder. The exceptions are the groups of
// a transform. A term of a king's danger: king_danger() adds it to the
// king's danger sums instead, telling the recorder through danger_term(),
// and then adds to the poles the penalty the transform makes of the sums
// (see THE KING DANGER below). The complexity's terms: complexity() adds
// them to the position's sum, and adds to the endgame total the adjustment
// the transform makes of the sum, telling the recorder of both through its
// own complexity() (see THE COMPLEXITY below).
// evaluate() also adds blocks already summed, without visiting their terms:
// the pawn structure and each king's shelter and storm from the caches, and
// material and the piece-square terms from the board's running sums (see
// kSeesTerms above). Integer addition is associative and commutative and the
// totals stay far from overflow, so neither the order in which the sections
// add their terms nor adding a block as one pre-summed number changes the
// result.
//
// Order of the walk, and where each weight group is computed:
//   1. phase                    game_phase()
//   2. material_and_psts()      material; PST_PAWN .. PST_KING (the board's
//                               running sums for evaluate())
//   3. pawn_structure()         PAWN_STRUCT, PASSED_BONUS, PAWN_PHALANX,
//                               PAWN_DEFENDED, PAWN_CANDIDATE, and which pawns
//                               are passed (all cached for evaluate())
//   4. piece_sweep(us), twice   MOBILITY_KNIGHT .. MOBILITY_QUEEN,
//                               BISHOP_PAIR, ROOK_BONUSES, TROPISM; builds
//                               the attack maps, counts the attackers of each
//                               king zone and their attacks on it, and finds
//                               the pieces alone on the lines from each king
//                               to the enemy sliders
//   5. minor_terms<us>(), twice KNIGHT_OUTPOST, POSITIONAL2's bishop outpost,
//                               MINOR_PIECES
//   6. attack maps completed    each king added; the squares each side holds
//   7. king_terms(us), twice    SHELTER_STORM (cached for evaluate()) and,
//                               past the gate, KING_DANGER
//   8. threats()                THREAT_BY_PAWN .. THREAT_BY_KING, THREAT_EXTRA
//   9. tempo_and_passers()      POSITIONAL2's tempo; PASSER_KING, PASSER_PATH,
//                               PASSER_ROOK
//  10. finish()                 COMPLEXITY, on the endgame total
//                               (complexity()); one blend + material, mopup,
//                               scale, sign
//
// Each knight, bishop, rook and queen has its attack set computed in step 4
// -- once, or twice for a pinned piece, whose mobility is corrected at the
// end of the sweep --; steps 7 and 8 read the maps built there, and step 5
// reads the knights' jumps again from their table. (Step 8 also looks up
// the defender of a square, for the overload, when two or more of the enemy
// pieces attacked have a single defender each: rare.)

// Index of a piece kind in the per-kind arrays below: PieceType - KNIGHT,
// so knight 0, bishop 1, rook 2, queen 3. Pawns and kings have their own
// handling and no index here.
constexpr int KIND_KNIGHT = 0;
constexpr int KIND_BISHOP = 1;
constexpr int KIND_ROOK   = 2;
constexpr int KIND_QUEEN  = 3;
constexpr int NUM_KINDS   = 4;

// Per-kind slots, indexed by KIND_*. Written out from the named offsets (not
// computed from the kind index) so a layout change in eval.h cannot silently
// shift them. MOBILITY_SLOT and TROPISM_SLOT hold the first slot of each
// kind's table; KD_ATTACKER_OFFSET and KD_SAFE_CHECK_OFFSET the MG offset,
// within the KING_DANGER group, of each kind's single pair.
//
// First slot of each kind's mobility table, the pair for no square reached;
// the pair for n squares is at + n * 2.
static constexpr int MOBILITY_SLOT[NUM_KINDS] = {
    MOBILITY_KNIGHT_START,
    MOBILITY_BISHOP_START,
    MOBILITY_ROOK_START,
    MOBILITY_QUEEN_START
};
// First (distance-1) slot of each kind's four tropism buckets; bucket b is
// at + b * 2, since the buckets are consecutive (MG, EG) pairs.
static constexpr int TROPISM_SLOT[NUM_KINDS] = {
    TROPISM_START + W_TROP_KNIGHT_D1_MG,
    TROPISM_START + W_TROP_BISHOP_D1_MG,
    TROPISM_START + W_TROP_ROOK_D1_MG,
    TROPISM_START + W_TROP_QUEEN_D1_MG
};
// The pair of each kind of attacker of a king zone, and of each kind's safe
// checks, in the king danger: offsets within KING_DANGER, as danger_term()
// takes them.
static constexpr int KD_ATTACKER_OFFSET[NUM_KINDS] = {
    W_KD_ATTACKER_KNIGHT_MG,
    W_KD_ATTACKER_BISHOP_MG,
    W_KD_ATTACKER_ROOK_MG,
    W_KD_ATTACKER_QUEEN_MG
};
static constexpr int KD_SAFE_CHECK_OFFSET[NUM_KINDS] = {
    W_KD_SAFE_CHECK_KNIGHT_MG,
    W_KD_SAFE_CHECK_BISHOP_MG,
    W_KD_SAFE_CHECK_ROOK_MG,
    W_KD_SAFE_CHECK_QUEEN_MG
};

// -----------------------------------------------------------------------------
// PACKED WEIGHTS
// -----------------------------------------------------------------------------
// The weights as the walk adds them: packed_weights[i] is the pair at slots
// 2i (MG) and 2i + 1 (EG) of eval_weights[] written as one integer,
// EG * 2^32 + MG. Adding n times a packed pair adds n times the MG weight
// plus n times the EG weight times 2^32, so one multiplication and one
// addition per term do the work of two of each, and the running total is
// exactly MG total + EG total * 2^32 -- integer arithmetic, nothing rounded.
// unpack_poles() takes the two totals apart.
//
// The copy is made from eval_weights[] on the first evaluation (see
// ensure_packed_weights()) and never again: like the board's running sums,
// it is right only because eval_weights[] does not change while a program
// runs (see its declaration in eval.h).

// One EG point in a packed pair: 2^32, above every bit an MG total that fits
// in an int can use.
constexpr int64_t EG_UNIT = int64_t(1) << 32;

static_assert(NUM_WEIGHTS % 2 == 0,
              "eval_weights[] holds (MG, EG) pairs, so its size is even");
static int64_t packed_weights[NUM_WEIGHTS / 2];

// A pair of poles as one integer. A multiplication, not a shift: shifting a
// negative value left is undefined in C++17.
static constexpr int64_t pack_poles(int mg, int eg) {
    return int64_t(eg) * EG_UNIT + mg;
}

// The two totals of a packed sum. Its low 32 bits are the MG total modulo
// 2^32; read as a signed 32-bit number they are the MG total itself, which
// fits in an int -- the condition the running sums need anyway, as the two
// int totals did before. Taking it away leaves the EG total times 2^32, so
// the division is exact. Written with a mask, a comparison and exact
// arithmetic because C++17 leaves to the compiler what narrowing a value
// that does not fit, or shifting a negative one right, produces.
static inline void unpack_poles(int64_t packed, int& mg, int& eg) {
    const int64_t low = int64_t(uint64_t(packed) & 0xFFFFFFFFu);
    mg = int(low >= EG_UNIT / 2 ? low - EG_UNIT : low);
    eg = int((packed - mg) / EG_UNIT);
}

// Fills packed_weights[] the first time it is called, and only then: the
// work is the initialisation of a function-local static, which C++ runs
// exactly once even when several threads arrive together, and every later
// call only finds it done. Every walk calls it (see EvalWalk's constructor),
// so any program that evaluates -- the engine, the calibration tool -- has
// the copy without an initialisation call of its own.
static void ensure_packed_weights() {
    static const bool ready = [] {
        for (int i = 0; i < NUM_WEIGHTS / 2; i++)
            packed_weights[i] = pack_poles(eval_weights[2 * i],
                                           eval_weights[2 * i + 1]);
        return true;
    }();
    (void)ready;
}

template <typename Recorder>
class EvalWalk {
public:
    EvalWalk(const Board& board, Recorder& rec) : board_(board), rec_(rec) {
        ensure_packed_weights();
    }

    // Runs the whole evaluation and returns the score from the side to
    // move's perspective. `ctx` is only used when the recorder lets the walk
    // take the caches (Recorder::kSeesTerms false); the other recorders pass
    // nullptr.
    Score run(EvalContext* ctx);

private:
    const Board& board_;
    Recorder&    rec_;

    // The running poles, packed, and the exact material term (see above).
    int64_t poles_    = 0;
    Score   material_ = 0;

    // Facts about the position computed once in run() and read by several
    // sections. Arrays are indexed [WHITE] / [BLACK].
    Bitboard occ_          = 0;   // all pieces of both sides
    Bitboard pawns_[2]     = {};  // each side's pawns
    Bitboard pawn_atk_[2]  = {};  // squares each side's pawns attack
    Square   king_sq_[2]   = {};  // each side's king square
    Bitboard king_zone_[2] = {};  // king square + its (up to) 8 neighbours

    // Built by piece_sweep(). atk_[side][kind] is the union of the attack
    // sets of that side's pieces of that kind; zone_hits_[side][kind] counts
    // that side's pieces of that kind whose attacks reach the ENEMY king
    // zone, and zone_atk_[side] the zone squares those pieces attack, summed
    // over the pieces. all_atk_[side] is every square the side attacks, and
    // attacked2_[side] every square it attacks at least twice, each pawn,
    // piece and the king counted once (run() adds the king to both).
    // queen_diag_[side] and queen_line_[side] are the side's queens' attack
    // sets split into the diagonals and the ranks and files: the threats on a
    // queen need the two apart. blockers_[side] holds the pieces, of either
    // side, that stand alone between that side's king and an enemy slider on
    // its line (see king_blockers()).
    Bitboard atk_[2][NUM_KINDS]       = {};
    int      zone_hits_[2][NUM_KINDS] = {};
    int      zone_atk_[2]             = {};
    Bitboard all_atk_[2]              = {};
    Bitboard attacked2_[2]            = {};
    Bitboard queen_diag_[2]           = {};
    Bitboard queen_line_[2]           = {};
    Bitboard blockers_[2]             = {};

    // Built by run() from the maps above: held_[side] is every square the
    // side holds -- attacks with a pawn, or at least once and as often as the
    // other side does, counting up to two (see the threats section).
    Bitboard held_[2] = {};

    // Each side's passed pawns: found by pawn_terms(), or taken from the
    // pawn cache with the poles (pawn_structure()); read by
    // tempo_and_passers().
    Bitboard passed_[2] = {};

    void  term(Color us, int slot, int count);
    void  material_and_psts();
    void  pawn_structure(EvalContext* ctx);
    void  pawn_terms();
    int   piece_attacks(Color us, int kind, Square sq, Bitboard att,
                        Bitboard mob_area, Bitboard& all, Bitboard& twice);
    Bitboard king_blockers(Color us) const;
    void  piece_sweep(Color us);
    template <Color us> void minor_terms();
    void  king_terms(Color us, EvalContext* ctx);
    void  king_pawns(Color us, EvalContext* ctx);
    void  king_pawn_terms(Color us);
    void  king_danger(Color us);
    void  threats();
    template <Color us> void threat_terms();
    void  tempo_and_passers();
    int   complexity(int eg);
    Score finish(int phase);
};

// -----------------------------------------------------------------------------
// term: one tuned term
// -----------------------------------------------------------------------------
// `count` occurrences of the weight pair whose MG slot is `slot`, credited to
// side `us`; a count of -1 takes one occurrence back (the pinned pieces'
// correction in piece_sweep()). White's terms add to the poles and Black's
// subtract, which keeps the poles White-minus-Black. The EG weight is always
// the slot after the MG weight (see the layout notes in eval.h), so an MG
// slot is even and the pair is packed_weights[slot / 2]: both poles in one
// addition. A slot is never negative, so it is divided as unsigned: a signed
// division needs a correction for negative values, which costs instructions
// whenever the slot is not a constant (a mobility table is indexed by the
// number of squares).
template <typename Recorder>
inline void EvalWalk<Recorder>::term(Color us, int slot, int count) {
    const int n = (us == WHITE) ? count : -count;
    poles_ += n * packed_weights[unsigned(slot) / 2];
    rec_.term(us, slot, count);
}

// -----------------------------------------------------------------------------
// run: the walk, in order
// -----------------------------------------------------------------------------
template <typename Recorder>
Score EvalWalk<Recorder>::run(EvalContext* ctx) {
    const int phase = game_phase(board_);
    rec_.phase(phase);

    // Position facts shared by the sections below.
    occ_ = board_.occupancy();
    for (Color c : { WHITE, BLACK }) {
        pawns_[c]     = board_.piece_bb(c, PAWN);
        pawn_atk_[c]  = pawn_attacks_bb(c, pawns_[c]);
        king_sq_[c]   = board_.king_square(c);
        // king_attack() gives the up-to-8 neighbours; OR in the king's own
        // square to get the zone.
        king_zone_[c] = king_attack(king_sq_[c]) | square_bb(king_sq_[c]);
    }

    material_and_psts();
    pawn_structure(ctx);

    // Both sweeps must finish before the king terms run: a king's safety
    // reads the attack maps and zone counts of the OTHER side's pieces.
    piece_sweep(WHITE);
    piece_sweep(BLACK);
    // The outposts and the other pawn-related terms of the minor pieces read
    // only the board and the pawns' attacks.
    minor_terms<WHITE>();
    minor_terms<BLACK>();

    // The sweep's maps hold each side's pawns and pieces; its king is added
    // here, an attacker and a defender like any piece. Then the squares each
    // side holds, in a loop of their own: a side's squares depend on the
    // other side's map, which needs its king first.
    for (Color c : { WHITE, BLACK }) {
        const Bitboard king_att = king_attack(king_sq_[c]);
        attacked2_[c] |= all_atk_[c] & king_att;
        all_atk_[c]   |= king_att;
    }
    for (Color c : { WHITE, BLACK })
        held_[c] = pawn_atk_[c] | attacked2_[c]
                 | (all_atk_[c] & ~attacked2_[~c]);

    king_terms(WHITE, ctx);
    king_terms(BLACK, ctx);
    threats();
    tempo_and_passers();
    return finish(phase);
}

// -----------------------------------------------------------------------------
// Material and piece-square tables
// -----------------------------------------------------------------------------
// Material is phase-independent and deliberately not tuned, so it goes to the
// exact material_ term (the trace keeps it in additional_score for the same
// reason). Each piece's raw PST entries go to the poles: one occurrence of
// the (MG, EG) pair of its square, mirrored for Black (pst_slot(), eval.h).
// They are summed into the poles and blended once at the end with everything
// else, never per piece -- see the 1.6 and 1.7 notes above for why that
// ordering matters to the bit-exact trace.
//
// evaluate() takes these sums ready-made. The board keeps, per side, the sum
// of exactly these entries over that side's pieces (Board::psq, maintained by
// the piece helpers in board.cpp), so White's sums minus Black's are what the
// loop below would add up, and the integers are identical. The recorders
// need every piece's term individually, so they keep the loop; that is also
// what turns the trace's and the "eval" breakdown's checks against
// evaluate() into a comparison of the board's running sums with a count from
// scratch.
template <typename Recorder>
void EvalWalk<Recorder>::material_and_psts() {
    if constexpr (!Recorder::kSeesTerms) {
        // evaluate(): the board's running sums, White's minus Black's, as
        // the poles and material_ are White-minus-Black.
        const PsqAccumulator& w = board_.psq[WHITE];
        const PsqAccumulator& b = board_.psq[BLACK];
        poles_    += pack_poles(w.mg - b.mg, w.eg - b.eg);
        material_ += w.material - b.material;
    } else {
        // Trace and breakdown: every piece one by one, so that each piece's
        // material and piece-square term reaches the recorder.
        for (Color us : { WHITE, BLACK }) {
            for (int pt = PAWN; pt <= KING; pt++) {
                Bitboard bb = board_.piece_bb(us, PieceType(pt));
                while (bb) {
                    const Square sq = pop_lsb(bb);
                    const Score  v  = PIECE_VALUE[pt];
                    material_ += (us == WHITE) ? v : -v;
                    rec_.material(us, v);
                    term(us, pst_slot(us, PieceType(pt), sq), 1);
                }
            }
        }
    }
}

// -----------------------------------------------------------------------------
// Pawn structure
// -----------------------------------------------------------------------------
// Ten terms, all from bitboard operations, each tapered:
//
// ISOLATED: a pawn with no friendly pawns on adjacent files has no support
//   and controls fewer squares. Penalty per isolated pawn.
//
// DOUBLED: two pawns on the same file block each other, only one can advance.
//   Penalty per extra pawn beyond the first on each file.
//
// BACKWARD: a pawn that cannot advance safely (the stop square is attacked by
//   an enemy pawn) and cannot be supported by a friendly pawn push. This is
//   the weakest pawn structure weakness: the pawn is stuck and an easy target.
//   Penalty per backward pawn.
//
// EXPOSED: an isolated or a backward pawn, not passed, that no enemy pawn
//   stands in front of on its file. The enemy's rooks and queen can attack it
//   along the file, and no pawn of theirs will ever stand between to block
//   them; on a file the enemy still has a pawn on, ahead of ours, that pawn
//   shields it. A penalty on top of ISOLATED or BACKWARD, per pawn, with a
//   pair for each of the two (PAWN_STRUCT group).
//
// PASSED: no enemy pawn can ever capture or block this pawn on its path to
//   promotion. Passed pawns are winning endgame assets. Bonus by the pawn's
//   relative rank (PASSED_BONUS group): the closer to promotion, the larger.
//   Relative rank 0 (the owner's back rank) and 7 (the promotion rank) can
//   never hold a pawn, so their slots exist only for simple indexing and stay
//   0. Rank 1 -- the pawn's starting rank -- can: a pawn that has never moved
//   is passed when no enemy pawn is left ahead of it on its own or adjacent
//   files, and that slot is fitted like the others. The fit is free to make
//   the EG values larger than the MG ones: a passed pawn in the endgame is
//   often decisive, while in a piece-heavy middlegame it may be blockaded or
//   attacked before it queens.
//
// PHALANX: a pawn with a pawn of its side beside it, on the same rank. The
//   two cover the squares in front of both, and either can advance with the
//   other behind it to defend it. Bonus by the pawn's relative rank
//   (PAWN_PHALANX group), as for PASSED, each pawn of the pair counted: a
//   pair that stands abreast is worth more the further it has come. Ranks 0
//   and 7 hold no pawn, and their slots stay 0.
//
// DEFENDED: a pawn that a pawn of its side defends, from diagonally behind
//   it. Bonus by the defended pawn's relative rank (PAWN_DEFENDED group),
//   once per pawn, however many pawns defend it. Until 1.9 this was one pair
//   for every rank (CONNECTED). Ranks 0 and 7 hold no pawn, and a pawn on
//   rank 1 has no rank behind it for a defender: their slots stay 0.
//
// CANDIDATE: a pawn that is not passed, but has no enemy pawn in front of it
//   on its file, so that only the enemy pawns on the adjacent files ahead of
//   it stop it (its sentries), with at least as many of its side's pawns on
//   those files, beside or behind it (its helpers): pushed together, the
//   helpers can trade the sentries off and leave it passed. Bonus by the
//   pawn's relative rank (PAWN_CANDIDATE group). Ranks 0 and 7 hold no pawn,
//   and every pawn on rank 6 is passed: their slots stay 0.
//
// WEAK LEVER: a pawn that two enemy pawns attack and no pawn of its side
//   defends. A pawn takes it, and only a piece can take back, which the
//   second enemy pawn then attacks. Penalty per pawn.
//
// ISLAND: a run of adjacent files that hold pawns of one side, cut off from
//   the next run by a file that holds none. The pawns of one island can
//   defend each other but not those of another, so each island is a group to
//   defend on its own. Penalty per island.
//
// Both sides run the same code; Black uses the same logic with north/south
// swapped (shift direction inverted).
//
// THE PAWN CACHE. These terms read exactly two things from the board -- the
// two pawn bitboards -- and add raw poles, not a blended score, so not even
// the game phase changes them. Their sum depends on pawn placement alone,
// which is exactly what Board::pawn_hash keys; so does which pawns are
// passed, which the terms find on the way (passed_) and the refinements of
// tempo_and_passers() need, so the cache keeps it with the poles. Pawn
// structure changes rarely inside a search, so the same key recurs across
// most of a subtree, and the cache in the EvalContext turns a full
// recomputation into one 64-bit comparison for the large majority of
// evaluate() calls.
//
// Entries self-invalidate: a hit requires the full 64-bit key to match, so a
// slot holding a different structure simply misses and is overwritten. There
// is deliberately no clear() -- nothing in a running engine can change what a
// given pawn structure evaluates to, since eval_weights are fixed at runtime.
// The empty-slot sentinel, key 0, is also the genuine key of a pawnless
// position, and the collision is exact: with no pawns every term iterates
// zero times, the poles are (0, 0) and no pawn is passed, what a zeroed slot
// holds. The bench covers it (position 10 is KBN vs K), so the fingerprint
// would move if this ever stopped being true.
//
// Only evaluate() uses the cache: the trace and the breakdown must see every
// term, which a cached pair of poles does not carry, so they always run
// pawn_terms(). That keeps them free of shared state.
template <typename Recorder>
void EvalWalk<Recorder>::pawn_structure(EvalContext* ctx) {
    if constexpr (Recorder::kSeesTerms) {
        (void)ctx;  // no cache: every term is visited and recorded
        pawn_terms();
    } else {
        PawnCacheEntry& e =
            ctx->pawn_cache[board_.pawn_hash & uint64_t(EvalContext::PAWN_CACHE_SIZE - 1)];
        if (e.key == board_.pawn_hash) {
            poles_         += e.poles;
            passed_[WHITE]  = e.passed[WHITE];
            passed_[BLACK]  = e.passed[BLACK];
            return;
        }
        // Miss: compute the terms into the running poles, and store their
        // sum -- the difference the computation made -- under this key,
        // with the passed pawns the computation found.
        const int64_t poles_before = poles_;
        pawn_terms();
        e.key           = board_.pawn_hash;
        e.poles         = poles_ - poles_before;
        e.passed[WHITE] = passed_[WHITE];
        e.passed[BLACK] = passed_[BLACK];
    }
}

template <typename Recorder>
void EvalWalk<Recorder>::pawn_terms() {
    // ------------------------------------------------------------------------
    // Attack spans for both sides.
    //
    // A pawn's attack span is the set of squares it (or its descendants on
    // the same file structure) could ever attack on the way to promotion.
    // For a white pawn on e4 that means d5, d6, ..., d8 and f5, f6, ..., f8:
    // the diagonal capture squares NE/NW from the pawn, swept forward. The
    // BACKWARD term needs them: a backward pawn is one whose own square is
    // NOT inside its side's attack span (no friendly pawn behind on an
    // adjacent file could push to defend it). A span is the one-step pawn
    // attacks, flooded toward the promotion edge.
    // ------------------------------------------------------------------------
    const Bitboard attack_span[2] = {
        fill_north_bb(pawn_attacks_bb(WHITE, pawns_[WHITE])),
        fill_south_bb(pawn_attacks_bb(BLACK, pawns_[BLACK]))
    };

    for (Color c : { WHITE, BLACK }) {
        const Bitboard our_pawns   = pawns_[c];
        const Bitboard their_pawns = pawns_[~c];

        // Sets of our pawns that the terms below need, each built for all the
        // pawns at once with a few shifts, so that the loop over the pawns
        // tests a pawn with one AND:
        //   our_files  every square of each file that holds a pawn of ours
        //              (each pawn flooded down and up its file);
        //   isolated   the pawns with no pawn of ours on an adjacent file;
        //   exposed    the pawns with no enemy pawn in front of them on their
        //              file. Each enemy pawn shields the squares of its file
        //              ahead of it, in the direction it moves: a pawn of ours
        //              on one of them has that enemy pawn in front of it;
        //   phalanx    the pawns with a pawn of ours beside them, same rank;
        //   defended   the pawns that a pawn of ours attacks -- that is,
        //              defends, from diagonally behind.
        const Bitboard our_files = fill_north_bb(fill_south_bb(our_pawns));
        const Bitboard isolated  =
            our_pawns & ~(shift_east(our_files) | shift_west(our_files));
        const Bitboard shielded  =
            (c == WHITE) ? fill_south_bb(shift_south(their_pawns))
                         : fill_north_bb(shift_north(their_pawns));
        const Bitboard exposed   = our_pawns & ~shielded;
        const Bitboard phalanx   =
            our_pawns & (shift_east(our_pawns) | shift_west(our_pawns));
        const Bitboard defended  = our_pawns & pawn_attacks_bb(c, our_pawns);

        // --- ISOLATED and DOUBLED: loop over files ---
        for (int f = 0; f < 8; f++) {
            const Bitboard pawns_on_file = our_pawns & file_bb(f);
            if (!pawns_on_file) continue;

            const int count = popcount(pawns_on_file);

            // Doubled: more than one pawn on the file, one penalty per extra.
            if (count > 1)
                term(c, PAWN_STRUCT_START + W_PAWN_DOUBLED_MG, count - 1);

            // Isolated: no friendly pawns on adjacent files; every pawn of
            // the file is isolated.
            if (!(our_pawns & adjacent_files_bb(f)))
                term(c, PAWN_STRUCT_START + W_PAWN_ISOLATED_MG, count);
        }

        // --- PASSED, BACKWARD, PHALANX, DEFENDED: loop over the pawns ---
        Bitboard pawns = our_pawns;
        while (pawns) {
            const Square   sq = pop_lsb(pawns);
            const Bitboard bb = square_bb(sq);

            // The pawn's own relative rank, which indexes the rank tables
            // (PASSED_BONUS, PAWN_PHALANX, PAWN_DEFENDED): White uses its
            // absolute rank, Black mirrors it (7 - rank).
            const int rel_rank = (c == WHITE) ? rank_of(sq) : 7 - rank_of(sq);

            // "Stop square" = the square immediately in front of this pawn,
            // i.e. where it would move if it advanced one square: +8 (one
            // rank up) for White, -8 for Black. A pawn never stands on the
            // last rank, so the stop square is always on the board.
            const Square stop = (c == WHITE) ? Square(sq + 8) : Square(sq - 8);

            // ----- PASSED -----
            // The pawn also goes into passed_, for tempo_and_passers() and
            // for the exposed isolated pawns after this loop.
            const bool passed = is_passed_pawn(sq, c, their_pawns);
            if (passed) {
                passed_[c] |= bb;
                term(c, PASSED_BONUS_START + rel_rank * 2, 1);
            }

            // ----- BACKWARD -----
            // A pawn is backward when it is stuck: it cannot safely advance,
            // and no friendly pawn can come to its defense. Formally:
            //   1. The stop square is attacked by some enemy pawn (any advance
            //      walks into a capture).
            //   2. No friendly pawn could push to defend it: its square is
            //      not in its own side's attack span (no pawn behind on an
            //      adjacent file can ever come up beside it).
            // Passed pawns are excluded -- a passed pawn is an asset even when
            // it fits this definition -- and an isolated pawn is NOT excluded:
            // a pawn can carry both penalties. An exposed backward pawn takes
            // its own pair on top.
            const bool stop_attacked = (pawn_attacks_bb(c, square_bb(stop))
                                        & their_pawns) != 0;
            const bool no_support    = !(bb & attack_span[c]);
            if (stop_attacked && no_support && !passed) {
                term(c, PAWN_STRUCT_START + W_PAWN_BACKWARD_MG, 1);
                if (exposed & bb)
                    term(c, PAWN_STRUCT_START + W_PAWN_BACKWARD_EXPOSED_MG, 1);
            }

            // ----- PHALANX and DEFENDED, by the pawn's rank -----
            if (phalanx & bb)
                term(c, PAWN_PHALANX_START + rel_rank * 2, 1);
            if (defended & bb)
                term(c, PAWN_DEFENDED_START + rel_rank * 2, 1);
        }

        // ----- ISOLATED, EXPOSED -----
        // The exposed isolated pawns, the passed ones left out: passed_
        // holds them all now that the loop has found them, and a passed pawn
        // is always exposed, since no enemy pawn stands in front of it at
        // all. The file loop has penalised these pawns as isolated; this
        // adds the exposure on top.
        const Bitboard isolated_exposed = isolated & exposed & ~passed_[c];
        if (isolated_exposed)
            term(c, PAWN_STRUCT_START + W_PAWN_ISOLATED_EXPOSED_MG,
                 popcount(isolated_exposed));

        // ----- CANDIDATE -----
        // The exposed pawns that are not passed: only enemy pawns on the
        // adjacent files ahead of them (the sentries) stop them. One is a
        // candidate when as many of our pawns or more stand on those files
        // beside it or behind it (the helpers).
        Bitboard candidates = exposed & ~passed_[c];
        while (candidates) {
            const Square   sq       = pop_lsb(candidates);
            const Bitboard adj      = adjacent_files_bb(file_of(sq));
            const Bitboard ahead    = forward_ranks_bb(sq, c);
            const int      helpers  = popcount(our_pawns & adj & ~ahead);
            const int      sentries = popcount(their_pawns & adj & ahead);
            if (helpers < sentries) continue;
            const int rel_rank = (c == WHITE) ? rank_of(sq) : 7 - rank_of(sq);
            term(c, PAWN_CANDIDATE_START + rel_rank * 2, 1);
        }

        // ----- WEAK LEVER -----
        // Our pawns on squares two enemy pawns attack at once, where none of
        // ours defends them.
        const Bitboard weak_levers = our_pawns & ~defended
                                   & pawn_double_attacks_bb(~c, their_pawns);
        if (weak_levers)
            term(c, PAWN_STRUCT_START + W_PAWN_WEAK_LEVER_MG,
                 popcount(weak_levers));

        // ----- ISLAND -----
        // The first rank of our_files marks the files that hold our pawns,
        // file f at bit f. An island starts at such a file when the file to
        // its left (one bit lower) holds none: shifting the marks up by one
        // and masking leaves exactly those first files.
        const Bitboard files   = our_files & RANK_1_BB;
        const int      islands = popcount(files & ~(files << 1));
        if (islands)
            term(c, PAWN_STRUCT_START + W_PAWN_ISLAND_MG, islands);
    }
}

// -----------------------------------------------------------------------------
// Piece sweep: every knight, bishop, rook and queen of one side
// -----------------------------------------------------------------------------
// Each piece's attack set is computed here, and from that one set
// piece_attacks() derives everything that needs it (minor_terms() reads a
// knight's jumps again from its table, to see whether one reaches an
// outpost):
//
// MOBILITY: each knight, bishop, rook and queen scores the weight pair of the
//   number of squares it reaches in its side's mobility area (see
//   piece_sweep() for what the area leaves out). Each kind has its own table,
//   one pair per number of squares, so the fit can make the first squares
//   worth more than the last ones. A pinned piece is counted here like any
//   other; the end of piece_sweep() computes its attack set again and
//   corrects the count.
//
// KING-ZONE ATTACKERS (consumed by the king danger of the OTHER side):
//   whether the piece's attacks reach the enemy king zone, counted per kind,
//   and if they do, how many squares of the zone they reach, summed over the
//   pieces.
//
// ATTACK MAPS (consumed by king_terms() and threats()): the union of the
//   attack sets per kind; and, over every kind and the pawns, the squares the
//   side attacks (`all`) and those it attacks at least twice (`twice`), which
//   piece_sweep() keeps in locals while it runs. A new attack set adds to
//   `twice` the squares that `all` already had.
//
// PIECE TROPISM: rewards having your pieces close to the enemy king -- a
//   positional pressure term complementary to the king danger (the danger
//   penalizes the defender for an attack on the king zone; tropism rewards
//   the attacker for proximity). The Chebyshev distance to the enemy king is
//   bucketed into {1, 2, 3, 4-or-more} (read from TROPISM_TABLE), and each
//   (piece kind, bucket) pair has its own tunable weight. Bucketing keeps the
//   model linear in the weights -- a hard requirement for the fit -- while
//   letting the distance->value relationship be non-linear: the fit can make
//   a queen adjacent to the king worth far more than one three squares out.
//   The 4+ bucket lumps together every piece far enough to exert little
//   pressure.
//
// piece_attacks() returns the piece's mobility count, which the trapped rook
// reads. Kind-specific terms follow in piece_sweep() itself: the bishop
// pair; the rook's files, seventh rank, defence of another rook and trap.
// The outposts and the other terms of the knights and bishops that read the
// pawns around them are counted after the sweep, in minor_terms(). The queen
// has only the shared terms: its placement is handled by the queen PST, and
// its position-driven value is dominated by raw material anyway.
template <typename Recorder>
inline int EvalWalk<Recorder>::piece_attacks(Color us, int kind, Square sq,
                                              Bitboard att, Bitboard mob_area,
                                              Bitboard& all, Bitboard& twice) {
    const Color them = ~us;
    atk_[us][kind] |= att;
    twice |= all & att;
    all   |= att;
    const int mob = popcount(att & mob_area);
    term(us, MOBILITY_SLOT[kind] + mob * 2, 1);
    if (const Bitboard zone = att & king_zone_[them]) {
        zone_hits_[us][kind]++;
        zone_atk_[us] += popcount(zone);
    }
    term(us, TROPISM_SLOT[kind] + TROPISM_TABLE.bucket[king_sq_[them]][sq] * 2, 1);
    return mob;
}

// The pieces that stand alone between our king and an enemy slider that
// moves along that line -- a rook or a queen on the same rank or file, a
// bishop or a queen on the same diagonal --, of either side. One of ours is
// pinned to our king: it can move only along the line. One of the enemy's
// gives check by moving off the line, a discovered check. Pawns are among
// them, of both sides: the mobility correction leaves our pawns out (no
// mobility term counts a pawn), and the king danger takes what it counts
// (king_danger()).
template <typename Recorder>
Bitboard EvalWalk<Recorder>::king_blockers(Color us) const {
    const Color    them   = ~us;
    const Square   king   = king_sq_[us];
    const Bitboard queens = board_.piece_bb(them, QUEEN);

    // The enemy sliders on the king's lines, as if the board were empty.
    Bitboard snipers =
        (rook_attack(king, EMPTY_BB) & (board_.piece_bb(them, ROOK) | queens))
      | (bishop_attack(king, EMPTY_BB) & (board_.piece_bb(them, BISHOP) | queens));

    Bitboard blockers = EMPTY_BB;
    while (snipers) {
        const Bitboard between = between_bb[king][pop_lsb(snipers)] & occ_;
        // Exactly one piece in between: there is one, and clearing its
        // lowest bit leaves nothing. (A slider with nothing in between is
        // giving check now.) A square is on one line from the king, and of
        // two sliders on that line only the nearer can have the square
        // alone in between, so no blocker is found twice.
        if (between && !(between & (between - 1)))
            blockers |= between;
    }
    return blockers;
}

// The most squares a trapped rook reaches, its mobility count: as many as lie
// between the rook and its king with the king on its own square and the rook
// on the corner of the kingside (f1 and g1, for White), or the king on the
// d-file and the rook on the corner of the queenside (b1 and c1).
static constexpr int TRAPPED_ROOK_SQUARES = 2;

template <typename Recorder>
void EvalWalk<Recorder>::piece_sweep(Color us) {
    const Color    them      = ~us;
    const Bitboard our_pawns = pawns_[us];

    // The mobility area: the squares a piece's mobility counts. It leaves
    // out the squares an enemy pawn attacks (a piece that lands there can be
    // taken by a pawn); those of our own pawns that are blocked or still on
    // their second or third rank (the square will not come free soon); and
    // those of our king and queens (defending them does not help: the king
    // cannot be taken, and a queen attacked by a lesser piece must move all
    // the same). The squares of our other pieces count: they may come free,
    // and meanwhile the piece defends them.
    //
    // front_taken: the squares whose next square forward, for us, is
    // occupied -- a pawn of ours on one of them cannot advance.
    const Bitboard front_taken = (us == WHITE) ? shift_south(occ_)
                                               : shift_north(occ_);
    const Bitboard low_ranks   = (us == WHITE) ? (RANK_2_BB | RANK_3_BB)
                                               : (RANK_7_BB | RANK_6_BB);
    const Bitboard mob_area = ~(pawn_atk_[them]
                                | (our_pawns & (front_taken | low_ranks))
                                | board_.piece_bb(us, KING)
                                | board_.piece_bb(us, QUEEN));

    // The two maps of every square we attack, started from our pawns: what
    // they attack, and what two of them attack together (the squares both
    // diagonal shifts reach). Kept in locals while the pieces add to them,
    // stored after the queens.
    Bitboard all   = pawn_atk_[us];
    Bitboard twice = (us == WHITE)
        ? shift_north_east(our_pawns) & shift_north_west(our_pawns)
        : shift_south_east(our_pawns) & shift_south_west(our_pawns);

    // Relative rank of a square for `us`: 0 = own back rank, 7 = the last.
    auto rel_rank = [us](Square sq) {
        return (us == WHITE) ? rank_of(sq) : 7 - rank_of(sq);
    };

    // ----- KNIGHTS: shared terms (the outposts: minor_terms()) -----
    Bitboard knights = board_.piece_bb(us, KNIGHT);
    while (knights) {
        const Square   sq  = pop_lsb(knights);
        const Bitboard att = knight_attack(sq);
        piece_attacks(us, KIND_KNIGHT, sq, att, mob_area, all, twice);
    }

    // ----- BISHOPS: pair + shared terms (the outposts: minor_terms()) -----
    Bitboard bishops = board_.piece_bb(us, BISHOP);

    // Bishop pair: one-shot bonus when both bishops are still on the board.
    // The two bishops together control both color complexes, which the sum
    // of two single-bishop evaluations does not capture.
    if (popcount(bishops) >= 2)
        term(us, BISHOP_PAIR_START + W_BISHOP_PAIR_MG, 1);

    while (bishops) {
        const Square   sq  = pop_lsb(bishops);
        const Bitboard att = bishop_attack(sq, occ_);
        piece_attacks(us, KIND_BISHOP, sq, att, mob_area, all, twice);
    }

    // ----- ROOKS: shared terms + files + 7th rank + defence + trapped -----
    const Bitboard our_rooks = board_.piece_bb(us, ROOK);
    Bitboard rooks = our_rooks;
    while (rooks) {
        const Square   sq  = pop_lsb(rooks);
        const Bitboard att = rook_attack(sq, occ_);
        const int      mob = piece_attacks(us, KIND_ROOK, sq, att, mob_area,
                                           all, twice);

        // Open vs semi-open file. We split the file's pawn population into
        // ours and theirs:
        //   - no pawns of either color  -> open file        -> larger bonus
        //   - only enemy pawns          -> semi-open file   -> smaller bonus
        //   - friendly pawn(s) present  -> closed for us    -> no bonus
        const Bitboard this_file = file_bb(file_of(sq));
        if (!(our_pawns & this_file)) {
            if (!(pawns_[them] & this_file))
                term(us, ROOK_BONUSES_START + W_ROOK_OPEN_FILE_MG, 1);
            else
                term(us, ROOK_BONUSES_START + W_ROOK_SEMI_OPEN_FILE_MG, 1);
        }

        // Rook on the 7th rank (the rank where the enemy starts its pawns):
        // relative rank 6, i.e. absolute rank 7 for White and rank 2 for
        // Black. It scores only with work to do there: enemy pawns on that
        // rank to attack, or the enemy king on its back rank (relative rank
        // 7 for us), which the rook keeps there. The rank's mask: rank 1's,
        // moved up by the rook's rank.
        if (rel_rank(sq) == 6
            && ((pawns_[them] & (RANK_1_BB << (8 * rank_of(sq))))
                || rel_rank(king_sq_[them]) == 7))
            term(us, ROOK_BONUSES_START + W_ROOK_ON_7TH_MG, 1);

        // Rooks that defend each other: the rooks of ours this rook's attack
        // set reaches, along its file (doubled rooks) and along its rank. Two
        // rooks that see each other score twice, once from each.
        if (const Bitboard mates = att & our_rooks) {
            if (const int n = popcount(mates & this_file))
                term(us, ROOK_BONUSES_START + W_ROOK_DEFENDS_FILE_MG, n);
            if (const int n = popcount(mates & ~this_file))
                term(us, ROOK_BONUSES_START + W_ROOK_DEFENDS_RANK_MG, n);
        }

        // Trapped rook: on our back rank, our king on it too and between
        // the rook and the centre -- the king on the e to h files (4 to 7)
        // with the rook further toward h, or on the a to d files (0 to 3)
        // with the rook further toward a --, the rook reaching at most
        // TRAPPED_ROOK_SQUARES squares (its mobility count), and no castling
        // right left to that side. The king shuts the rook's way along the
        // rank, and castling can no longer take it out of the way.
        if (mob <= TRAPPED_ROOK_SQUARES && rel_rank(sq) == 0
            && rel_rank(king_sq_[us]) == 0) {
            const int  kf        = file_of(king_sq_[us]);
            const int  rf        = file_of(sq);
            const bool kingside  = kf >= 4 && rf > kf;
            const bool queenside = kf <= 3 && rf < kf;
            const int  right     = (us == WHITE)
                ? (kingside ? WHITE_KINGSIDE : WHITE_QUEENSIDE)
                : (kingside ? BLACK_KINGSIDE : BLACK_QUEENSIDE);
            if ((kingside || queenside) && !(board_.castling_rights & right))
                term(us, ROOK_BONUSES_START + W_ROOK_TRAPPED_MG, 1);
        }
    }

    // ----- QUEENS: shared terms only -----
    // The queen attacks along both diagonals and ranks/files, so its attack
    // set is the union of the bishop-style and rook-style sets. The two parts
    // are also kept apart, for the squares from which our bishops and rooks
    // would hit a queen (threat_terms()).
    Bitboard queens = board_.piece_bb(us, QUEEN);
    while (queens) {
        const Square   sq   = pop_lsb(queens);
        const Bitboard diag = bishop_attack(sq, occ_);
        const Bitboard line = rook_attack(sq, occ_);
        queen_diag_[us] |= diag;
        queen_line_[us] |= line;
        piece_attacks(us, KIND_QUEEN, sq, diag | line, mob_area, all, twice);
    }
    all_atk_[us]   = all;
    attacked2_[us] = twice;

    // ----- PINNED PIECES: mobility by their legal moves -----
    // A piece pinned to our king can move only along the line of the pin, so
    // its mobility counts only the squares of that line it reaches. The loops
    // above counted it like any other piece; the few pinned ones are
    // corrected here, which keeps the loops free of a test for every piece:
    // the occurrence at the full count is taken back and one at the count
    // along the line is added. Only the mobility changes. The attack maps
    // keep the whole attack set: a pinned piece still controls those squares
    // (the enemy king cannot step onto them). The blockers of our king's
    // lines are kept for the king danger (king_terms()).
    blockers_[us] = king_blockers(us);
    Bitboard pinned = blockers_[us] & board_.by_color[us] & ~our_pawns;
    while (pinned) {
        const Square    sq = pop_lsb(pinned);
        const PieceType pt = type_of(board_.piece_at(sq));
        // The pinned pieces hold no pawns and never our king (an end of the
        // line, not a square between), so the default is the queen.
        Bitboard att;
        switch (pt) {
            case KNIGHT: att = knight_attack(sq);       break;
            case BISHOP: att = bishop_attack(sq, occ_); break;
            case ROOK:   att = rook_attack(sq, occ_);   break;
            default:     att = bishop_attack(sq, occ_) | rook_attack(sq, occ_);
        }
        const int kind  = pt - KNIGHT;
        const int full  = popcount(att & mob_area);
        const int legal = popcount(att & line_bb[king_sq_[us]][sq] & mob_area);
        if (legal != full) {
            term(us, MOBILITY_SLOT[kind] + full * 2, -1);
            term(us, MOBILITY_SLOT[kind] + legal * 2, 1);
        }
    }
}

// -----------------------------------------------------------------------------
// Minor pieces: the outposts, and the pawns around a knight or a bishop
// -----------------------------------------------------------------------------
// The terms of one side's knights and bishops that read the pawns around
// them. They are counted from the pieces' bitboards after the sweep, most of
// them for all the knights or all the bishops of the side at once; two look
// up where a single piece reaches, each in a table: a knight's jumps, for an
// outpost, and a bishop's view along a long diagonal.
//
// OUTPOSTS: the squares on our relative ranks 4 to 6 that no enemy pawn can
//   attack, now or after advancing -- those outside the enemy pawns' attack
//   span --, one mask for both kinds. A knight on one scores the
//   KNIGHT_OUTPOST pair and a bishop POSITIONAL2's bishop outpost: the
//   SUPPORTED tier when a pawn of ours defends the square, the REACHABLE
//   tier when none does.
//
// KNIGHT TO OUTPOST (MINOR_PIECES): a knight that is not on an outpost but
//   can jump to one that a pawn of ours defends, with none of our pieces on
//   it. Once per knight, however many such squares it reaches.
//
// BEHIND, BLOCKS (MINOR_PIECES): a knight or bishop with a pawn of ours on
//   the square in front of it (forward for our side) stands behind that
//   pawn, which shields it from the front; with an enemy pawn there, it
//   blocks the pawn, which cannot advance. A pair for each kind and case,
//   once per piece.
//
// BISHOP PAWNS, FIXED (MINOR_PIECES): a bishop moves on the squares of one
//   colour only, so our pawns on that colour stand in its way, and the
//   squares of the other colour are left to the enemy. Each bishop scores
//   PAWNS once for every pawn of ours on its colour, and FIXED once more for
//   each of those with an enemy pawn on the square in front of it: such a
//   pawn cannot leave the colour except by a capture.
//
// LONG DIAGONAL (MINOR_PIECES): a bishop on one of the two long diagonals
//   that sees both central squares of its diagonal, or stands on one of them
//   and sees the other, with only the pawns counted as blockers: the pieces
//   in between can move away, the pawns stay. No square off the long
//   diagonals has two central squares on its diagonals.
//
// Each side runs as an instance of a template on the colour, as in
// threat_terms(): the direction of a pawn's step and the terms' sign are
// then constants.

// Our relative ranks 4 to 6, [WHITE] and [BLACK]: the ranks of the outposts.
static constexpr Bitboard OUTPOST_RANKS[2] = {
    RANK_4_BB | RANK_5_BB | RANK_6_BB,
    RANK_5_BB | RANK_4_BB | RANK_3_BB
};

// The dark squares: a1, c1, ..., b2, d2, ... A square is dark when its file
// and its rank, counted from 0, add up to an even number.
static constexpr Bitboard DARK_SQUARES = 0xAA55AA55AA55AA55ULL;

// The two long diagonals, a1-h8 and h1-a8, and the four central squares.
static constexpr Bitboard LONG_DIAGONALS =
    0x8040201008040201ULL | 0x0102040810204080ULL;
static constexpr Bitboard CENTER_SQUARES =
    (FILE_D_BB | FILE_E_BB) & (RANK_4_BB | RANK_5_BB);

template <typename Recorder>
template <Color us>
void EvalWalk<Recorder>::minor_terms() {
    const Color    them    = ~us;
    const Bitboard knights = board_.piece_bb(us, KNIGHT);
    const Bitboard bishops = board_.piece_bb(us, BISHOP);
    if (!(knights | bishops))
        return;
    const Bitboard our_pawns   = pawns_[us];
    const Bitboard their_pawns = pawns_[them];

    // The enemy pawns' attack span: the squares they attack from where they
    // stand or from any square in front of them on their files. The outposts
    // are the squares of our ranks 4 to 6 outside it.
    const Bitboard their_span = (us == WHITE)
        ? pawn_attacks_bb(BLACK, fill_south_bb(their_pawns))
        : pawn_attacks_bb(WHITE, fill_north_bb(their_pawns));
    const Bitboard outposts  = OUTPOST_RANKS[us] & ~their_span;
    const Bitboard supported = outposts & pawn_atk_[us];

    // The squares just behind each side's pawns, as we look forward: a
    // knight or bishop on one has that pawn on the square in front of it.
    const Bitboard behind_ours   = (us == WHITE) ? shift_south(our_pawns)
                                                 : shift_north(our_pawns);
    const Bitboard behind_theirs = (us == WHITE) ? shift_south(their_pawns)
                                                 : shift_north(their_pawns);

    if (knights) {
        if (const Bitboard on = knights & outposts) {
            if (const int n = popcount(on & supported))
                term(us, KNIGHT_OUTPOST_START
                         + W_KNIGHT_OUTPOST_SUPPORTED_MG, n);
            if (const int n = popcount(on & ~supported))
                term(us, KNIGHT_OUTPOST_START
                         + W_KNIGHT_OUTPOST_REACHABLE_MG, n);
        }
        if (const Bitboard targets = supported & ~board_.by_color[us]) {
            int n = 0;
            for (Bitboard off = knights & ~outposts; off; )
                n += (knight_attack(pop_lsb(off)) & targets) != 0;
            if (n)
                term(us, MINOR_PIECES_START
                         + W_MINOR_KNIGHT_TO_OUTPOST_MG, n);
        }
        if (const int n = popcount(knights & behind_ours))
            term(us, MINOR_PIECES_START + W_MINOR_KNIGHT_BEHIND_MG, n);
        if (const int n = popcount(knights & behind_theirs))
            term(us, MINOR_PIECES_START + W_MINOR_KNIGHT_BLOCKS_MG, n);
    }

    if (bishops) {
        if (const Bitboard on = bishops & outposts) {
            if (const int n = popcount(on & supported))
                term(us, POSITIONAL2_START + W_POS2_BOUTPOST_SUPP_MG, n);
            if (const int n = popcount(on & ~supported))
                term(us, POSITIONAL2_START + W_POS2_BOUTPOST_REACH_MG, n);
        }
        if (const int n = popcount(bishops & behind_ours))
            term(us, MINOR_PIECES_START + W_MINOR_BISHOP_BEHIND_MG, n);
        if (const int n = popcount(bishops & behind_theirs))
            term(us, MINOR_PIECES_START + W_MINOR_BISHOP_BLOCKS_MG, n);

        // Each bishop counts the pawns on its own colour: the dark bishops
        // those on dark squares, the light bishops the rest. The fixed pawns
        // are ours with an enemy pawn on the square in front: just behind an
        // enemy pawn, as we look forward.
        const Bitboard fixed      = our_pawns & behind_theirs;
        const int      dark       = popcount(bishops & DARK_SQUARES);
        const int      light      = popcount(bishops) - dark;
        const int      pawns_dark = popcount(our_pawns & DARK_SQUARES);
        const int      fixed_dark = popcount(fixed & DARK_SQUARES);
        if (const int n = dark * pawns_dark
                        + light * (popcount(our_pawns) - pawns_dark))
            term(us, MINOR_PIECES_START + W_MINOR_BISHOP_PAWNS_MG, n);
        if (const int n = dark * fixed_dark
                        + light * (popcount(fixed) - fixed_dark))
            term(us, MINOR_PIECES_START + W_MINOR_BISHOP_FIXED_MG, n);

        // A bishop off the long diagonals cannot score, so only those on
        // them look at the centre, through the pawns alone.
        for (Bitboard on = bishops & LONG_DIAGONALS; on; ) {
            const Square   sq   = pop_lsb(on);
            const Bitboard seen = bishop_attack(sq, our_pawns | their_pawns)
                                | square_bb(sq);
            if (popcount(seen & CENTER_SQUARES) == 2)
                term(us, MINOR_PIECES_START
                         + W_MINOR_BISHOP_LONG_DIAGONAL_MG, 1);
        }
    }
}

// -----------------------------------------------------------------------------
// King terms: one king's shelter, storm and danger
// -----------------------------------------------------------------------------
// Two tunable groups score the king of side `us`; both are penalties or
// bonuses for `us`.
//
// PAWN SHELTER / STORM (SHELTER_STORM group). Scores the pawns in front of
// the king: on the king's file and the two files beside it, the pawns on the
// king's rank or ahead of it, for `us`. Two complementary phenomena:
//
//   SHELTER: friendly pawns shield the king. On each of the three files, the
//     friendly pawn NEAREST the king is the shelter for that file; the
//     closer it is, the safer.
//
//   STORM: enemy pawns advancing on the king are a threat. On the same three
//     files, the enemy pawn NEAREST the king leads the storm; the closer it
//     is, the more dangerous. A storm pawn that one of our pawns blocks --
//     ours stands on the square it would advance to -- scores in cells of
//     its own (BLOCKED): it cannot come closer before a capture changes the
//     files.
//
//   Distance is the number of ranks between the pawn and the king, bucketed
//   {1, 2, 3, 4+} -- the same linear-in-weights bucketing as tropism, so the
//   fit can give each ring its own value. The king's own file is scored with
//   its own weights; the two adjacent files share a second set (the king
//   file is the more critical, but distinguishing both adjacent files
//   separately would only add weights for little signal). A file with NO
//   friendly pawn in front maps SHELTER to the 4+ bucket (an open file in
//   front of the king is the worst shelter -- a pawn "infinitely far"). A
//   file with no enemy pawn in front contributes no STORM term. Files off
//   the board edge (king on the a- or h-file) are simply skipped. A pawn
//   behind the king counts for nothing: one of ours no longer covers it, and
//   an enemy one has gone past it.
//
// KING DANGER (KING_DANGER group): the attack on the king, from the maps of
// the piece sweep, through a transform -- see THE KING DANGER below. Only a
// king past the gate has one: two enemy pieces reach its zone, or one does
// and the enemy still has a queen.
//
// THE KING-PAWN CACHE. The shelter and the storm read only the two pawn
// bitboards and the king's square, and add raw poles, so one king's sum of
// them depends on where the pawns stand and where that king stands, and on
// nothing else. Inside a search the same pawns and king square recur across
// most of a subtree, nearly as often as a pawn structure does, so evaluate()
// keeps each king's sum in the king-pawn cache of the EvalContext:
// king_pawns() looks it up under the key of the pawns and that king --
// pawn_hash with the king's own Zobrist number mixed in (see
// KingPawnCacheEntry in eval.h) -- and adds it with one comparison when the
// key is there, and king_pawn_terms() computes the terms when it is not. The
// king danger reads the attack maps, which every piece changes, so it stays
// out of the cache, its open files included. As in the pawn cache, entries
// self-invalidate (a hit needs the full key) and nothing clears them, since
// the weights never change while the engine runs; and only evaluate() uses
// the cache: the trace and the breakdown, which must see every term, always
// run king_pawn_terms().

// The gate of the king danger: the enemy pieces that reach the king zone,
// plus one when the enemy has a queen, must come to this many.
constexpr int KING_DANGER_GATE = 2;

template <typename Recorder>
void EvalWalk<Recorder>::king_terms(Color us, EvalContext* ctx) {
    const Color them = ~us;

    // ----- SHELTER / STORM: the king's file and its two neighbours, from
    // the pawns and the king's square alone (the king-pawn cache, for
    // evaluate()) -----
    king_pawns(us, ctx);

    // ----- KING DANGER, past the gate -----
    const int* hits      = zone_hits_[them];
    const int  attackers = hits[KIND_KNIGHT] + hits[KIND_BISHOP]
                         + hits[KIND_ROOK]   + hits[KIND_QUEEN];
    const int  queen     = board_.piece_bb(them, QUEEN) ? 1 : 0;
    if (attackers + queen >= KING_DANGER_GATE)
        king_danger(us);
}

// One king's shelter and storm, through the king-pawn cache for evaluate()
// (see THE KING-PAWN CACHE above); computed every time for the recorders
// that see every term.
template <typename Recorder>
void EvalWalk<Recorder>::king_pawns(Color us, EvalContext* ctx) {
    if constexpr (Recorder::kSeesTerms) {
        (void)ctx;  // no cache: every term is visited and recorded
        king_pawn_terms(us);
    } else {
        const uint64_t key =
            board_.pawn_hash ^ Zobrist::piece_square[make_piece(us, KING)][king_sq_[us]];
        KingPawnCacheEntry& e =
            ctx->king_pawn_cache[key & uint64_t(EvalContext::KING_PAWN_CACHE_SIZE - 1)];
        if (e.key == key) {
            poles_ += e.poles;
            return;
        }
        // Miss: compute the terms into the running poles, and store their
        // sum -- the difference the computation made -- under this key.
        const int64_t poles_before = poles_;
        king_pawn_terms(us);
        e.key   = key;
        e.poles = poles_ - poles_before;
    }
}

// The shelter and storm terms of the king of side `us`, from the king's file
// and its two neighbours (what each one scores: see the king terms above).
template <typename Recorder>
void EvalWalk<Recorder>::king_pawn_terms(Color us) {
    const Color  them  = ~us;
    const Square ksq   = king_sq_[us];
    const int    kfile = file_of(ksq);
    const int    krank = rank_of(ksq);

    // The pawns that count: on the king's rank or ahead of it, for us --
    // the ranks strictly ahead (forward_ranks_bb()) and the king's own.
    const Bitboard in_front    = forward_ranks_bb(ksq, us) | (RANK_1_BB << (8 * krank));
    const Bitboard own_pawns   = pawns_[us]   & in_front;
    const Bitboard enemy_pawns = pawns_[them] & in_front;

    for (int df = -1; df <= 1; df++) {
        const int f = kfile + df;
        if (f < 0 || f > 7) continue;             // off the board edge
        const bool     king_file = (df == 0);     // else an adjacent file
        const Bitboard file_mask = file_bb(f);

        // SHELTER: the friendly pawn in front nearest the king on this file,
        // the one with the smallest rank gap. No friendly pawn in front ->
        // SS_DIST_NONE -> the 4+ bucket.
        Bitboard own_on_file = own_pawns & file_mask;
        int shelter_gap = SS_DIST_NONE;
        while (own_on_file) {
            const int gap = std::abs(rank_of(pop_lsb(own_on_file)) - krank);
            if (gap < shelter_gap) shelter_gap = gap;
        }
        term(us, SHELTER_STORM_START
                 + (king_file ? W_SS_SHELTER_KFILE_D1_MG : W_SS_SHELTER_AFILE_D1_MG)
                 + shelter_storm_bucket(shelter_gap) * 2, 1);

        // STORM: the enemy pawn in front nearest the king on this file. No
        // enemy pawn in front on this file -> no storm term.
        Bitboard enemy_on_file = enemy_pawns & file_mask;
        int    storm_gap = SS_DIST_NONE;
        Square storm_sq  = NO_SQUARE;
        while (enemy_on_file) {
            const Square sq  = pop_lsb(enemy_on_file);
            const int    gap = std::abs(rank_of(sq) - krank);
            if (gap < storm_gap) {
                storm_gap = gap;
                storm_sq  = sq;
            }
        }
        if (storm_gap != SS_DIST_NONE) {
            // Blocked when one of our pawns stands on the square the storm
            // pawn would advance to, one rank nearer our side: below it for
            // White's king, above it for Black's. An enemy pawn is never on
            // its last rank, so that square is on the board.
            const Square advance = (us == WHITE) ? Square(storm_sq - 8)
                                                 : Square(storm_sq + 8);
            const bool   blocked = (pawns_[us] & square_bb(advance)) != 0;
            const int    first   = blocked
                ? (king_file ? W_SS_BLOCKED_KFILE_D1_MG : W_SS_BLOCKED_AFILE_D1_MG)
                : (king_file ? W_SS_STORM_KFILE_D1_MG   : W_SS_STORM_AFILE_D1_MG);
            term(us, SHELTER_STORM_START + first
                     + shelter_storm_bucket(storm_gap) * 2, 1);
        }
    }
}

// -----------------------------------------------------------------------------
// THE KING DANGER (KING_DANGER group, the SAFETY method)
// -----------------------------------------------------------------------------
// How exposed the king of side `us` is to an attack: two sums of terms, one
// for each phase (what each term counts: see the KING_DANGER offsets in
// eval.h), and the penalty a transform makes of them.
//
// Why a transform. An attack is dangerous when several things come together
// -- pieces at the king, checks they can give safely, no shelter. A sum of
// independent terms, as every other group is, makes each of them worth the
// same whatever the others are; the square of the sum makes each worth the
// more, the more of the others there are. The king safety of 1.6 was a
// linear sum because the fit could only model linear terms (the square of
// 1.5, its weights set by hand, had produced penalties of thousands of
// centipawns); the fit models this transform (the SAFETY method, eval.h).
//
// The gate (king_terms() above). A king that fewer than two enemy pieces
// reach, counting a queen still on the board as one, has no sums: the attack
// lacks the material, whatever its terms would say.
//
// The sums are packed as the poles are (see PACKED WEIGHTS), apart from the
// poles: each term adds count times its weight pair to them, and goes to the
// recorder through danger_term(). They reach the score through the
// transform alone (king_danger_penalty() below): the square of the
// middlegame sum over KING_DANGER_MG_DIVISOR and the endgame sum over
// KING_DANGER_EG_DIVISOR, each when its sum is positive -- a negative sum is
// a safe king, not a bonus. The penalty is subtracted from the side's score
// in the poles, White's with a minus and Black's with a plus, before the
// single blend, so the phase weighs it as it weighs every pole; and the
// recorder learns both sums and the penalty through danger(). In the
// endgame the penalty stays linear: an attack on the king rarely decides
// there.
//
// Everything is read from the maps of the piece sweep and of run(): the
// attackers of the zone and their attacks on it, the attack maps of each
// kind, the squares each side attacks once and twice, and the pieces alone
// on the lines to our king. Only the checks look up more: the diagonals and
// the ranks and files from the king's square.

// The zone attacks are scaled to the zone's size, times KING_ZONE_SCALE /
// its number of squares: 4, 6 or 9 squares, which 36 divides exactly.
constexpr int KING_ZONE_SCALE = 36;

// Our five ranks, [WHITE] and [BLACK], for the flank of our king: 1 to 5
// for White, 8 to 4 for Black.
static constexpr Bitboard KING_CAMP[2] = {
    RANK_1_BB | RANK_2_BB | RANK_3_BB | RANK_4_BB | RANK_5_BB,
    RANK_4_BB | RANK_5_BB | RANK_6_BB | RANK_7_BB | RANK_8_BB
};

// The transform of a king's danger sums into its penalty: the square of the
// middlegame sum over KING_DANGER_MG_DIVISOR and the endgame sum over
// KING_DANGER_EG_DIVISOR, each when the sum is positive and 0 otherwise. The
// operands are positive, so the integer divisions round down. The square is
// taken in 64 bits. The one definition of the transform: the walk applies
// it, and score_from_trace() below.
static inline void king_danger_penalty(int sum_mg, int sum_eg,
                                       int& pen_mg, int& pen_eg) {
    pen_mg = (sum_mg > 0)
           ? int(int64_t(sum_mg) * sum_mg / KING_DANGER_MG_DIVISOR) : 0;
    pen_eg = (sum_eg > 0) ? sum_eg / KING_DANGER_EG_DIVISOR : 0;
}

template <typename Recorder>
void EvalWalk<Recorder>::king_danger(Color us) {
    const Color    them   = ~us;
    const Square   ksq    = king_sq_[us];
    const Bitboard theirs = board_.by_color[them];
    const int*     hits   = zone_hits_[them];

    // The two sums, packed; each term also goes to the recorder. `offset`
    // is the MG offset of the term's pair within the group.
    int64_t sums = 0;
    auto add = [&](int offset, int count) {
        sums += count * packed_weights[unsigned(KING_DANGER_START + offset) / 2];
        rec_.danger_term(us, offset, count);
    };

    add(W_KD_BIAS_MG, 1);

    // The attackers of the zone, by kind, and their attacks on it, scaled to
    // the zone's size. Past the gate there is at least one attacker, so
    // the attacks are never 0.
    for (int kind = 0; kind < NUM_KINDS; kind++)
        if (hits[kind])
            add(KD_ATTACKER_OFFSET[kind], hits[kind]);
    add(W_KD_ZONE_ATTACKS_MG,
        zone_atk_[them] * (KING_ZONE_SCALE / popcount(king_zone_[us])));

    // The weak ring: the squares next to the king that the enemy attacks and
    // that we attack only once -- the king itself, whose attacks are in the
    // map (run()).
    if (const int weak = popcount(all_atk_[them] & king_attack(ksq) & ~attacked2_[us]))
        add(W_KD_WEAK_RING_MG, weak);

    // The checks. The squares from which a piece of each kind would give
    // check, from the king's square: a knight's jumps, the diagonals and the
    // ranks and files as the board stands, both for a queen; those an enemy
    // piece of that kind reaches now. A check from a square that no enemy
    // piece stands on is safe when we do not attack the square, and unsafe
    // when we do; a square an enemy piece stands on is no check at all.
    const Bitboard diagonal = bishop_attack(ksq, occ_);
    const Bitboard straight = rook_attack(ksq, occ_);
    const Bitboard reach[NUM_KINDS] = {
        knight_attack(ksq)    & atk_[them][KIND_KNIGHT],
        diagonal              & atk_[them][KIND_BISHOP],
        straight              & atk_[them][KIND_ROOK],
        (diagonal | straight) & atk_[them][KIND_QUEEN]
    };
    const Bitboard safe = ~all_atk_[us] & ~theirs;
    Bitboard any_reach = EMPTY_BB;
    for (int kind = 0; kind < NUM_KINDS; kind++) {
        if (const int checks = popcount(reach[kind] & safe))
            add(KD_SAFE_CHECK_OFFSET[kind], checks);
        any_reach |= reach[kind];
    }
    if (const int unsafe = popcount(any_reach & all_atk_[us] & ~theirs))
        add(W_KD_UNSAFE_CHECK_MG, unsafe);

    if (!board_.piece_bb(them, QUEEN))
        add(W_KD_NO_QUEEN_MG, 1);

    // The pieces alone on the lines from our king to the enemy sliders
    // (king_blockers()): ours, pawns aside, are pinned; the enemy's would
    // give a discovered check.
    if (const int pinned = popcount(blockers_[us] & board_.by_color[us] & ~pawns_[us]))
        add(W_KD_PINNED_MG, pinned);
    if (const int discovered = popcount(blockers_[us] & theirs))
        add(W_KD_DISCOVERED_MG, discovered);

    // The flank: three files, the king's and its neighbours or the three
    // nearest the edge the king stands on, on our five ranks.
    const int      flank_file = std::min(std::max(file_of(ksq), 1), 6);
    const Bitboard flank      = ((FILE_A_BB | FILE_B_BB | FILE_C_BB) << (flank_file - 1))
                              & KING_CAMP[us];
    if (const int attacked = popcount(all_atk_[them] & flank))
        add(W_KD_FLANK_ATTACKS_MG, attacked);
    if (const int twice = popcount(attacked2_[them] & flank))
        add(W_KD_FLANK_DOUBLE_MG, twice);

    // The defenders: our knights and bishops in the zone.
    if (const int defenders = popcount((board_.piece_bb(us, KNIGHT)
                                      | board_.piece_bb(us, BISHOP)) & king_zone_[us]))
        add(W_KD_DEFENDERS_MG, defenders);

    // The open files: the king's file and its neighbours with no pawn of
    // ours -- open with no pawn at all, semi-open with an enemy one. A file
    // with a pawn of ours scores nothing.
    const int kfile = file_of(ksq);
    for (int f = std::max(kfile - 1, 0); f <= std::min(kfile + 1, 7); f++) {
        const Bitboard file_mask = file_bb(f);
        if (pawns_[us] & file_mask) continue;
        const bool open = !(pawns_[them] & file_mask);
        if (f == kfile)
            add(open ? W_KD_OPEN_KFILE_MG : W_KD_SEMI_KFILE_MG, 1);
        else
            add(open ? W_KD_OPEN_AFILE_MG : W_KD_SEMI_AFILE_MG, 1);
    }

    // The transform, and the penalty to the poles for our side.
    int sum_mg = 0, sum_eg = 0;
    unpack_poles(sums, sum_mg, sum_eg);
    int pen_mg = 0, pen_eg = 0;
    king_danger_penalty(sum_mg, sum_eg, pen_mg, pen_eg);
    const int64_t penalty = pack_poles(pen_mg, pen_eg);
    poles_ += (us == WHITE) ? -penalty : penalty;
    rec_.danger(us, sum_mg, sum_eg, pen_mg, pen_eg);
}

// -----------------------------------------------------------------------------
// Threats (THREAT_BY_PAWN .. THREAT_BY_KING and THREAT_EXTRA groups)
// -----------------------------------------------------------------------------
// What each side attacks, by what, and whether it is held. Everything comes
// from the maps of the piece sweep and of run(); the one lookup made here
// finds the defender of a square, for the overload, and only when two or
// more enemy pieces are candidates. (A sweep of its own for the maps was
// measured when the threats came in, in 1.7, and cost about 10% NPS; reading
// the sweep's maps costs a fraction of that.)
//
// HOLDING A SQUARE. A side holds a square when it attacks it with a pawn, or
// at least once and as often as the other side does, counting up to two
// (held_, built in run()). Counting captures that far, the side that holds a
// square can take back there as often as the other side can take: a piece of
// its own that stands there is held, and an enemy piece that arrives there is
// lost -- the arriving piece's attack on the square was one of its side's,
// and it stops defending the square by moving onto it. What the pieces are
// worth is left out: a piece taken by a cheaper one is lost held or not,
// which the rows below tell apart.
//
// THE ROWS. Each enemy piece we attack, and each enemy pawn we attack that
// the enemy does not hold, scores once: in the row of the cheapest kind of
// piece attacking it -- a pawn, else a minor, else a rook, else a queen, else
// the king -- in the cell of its own kind, held or loose. Once, by the
// cheapest attacker, because that attacker decides what the threat is worth:
// a knight a pawn attacks must move or be lost, however many pieces attack it
// too. A held pawn is no target: nothing is at stake, and a pawn against a
// held pawn is pawn structure. Our king can take only what is loose, so its
// row has no held cells; and an enemy queen next to our king would be giving
// check.
//
// THE EXTRAS (THREAT_EXTRA group):
//   RESTRICTED SQUARES: the squares the enemy attacks -- where its pieces
//     could go -- with no enemy piece on them, that we hold: an enemy piece
//     that went there would be lost. Per square.
//   QUEEN HITS: the squares from which one of our knights would attack an
//     enemy queen, or one of our bishops or rooks would, on the queen's
//     diagonals or on her ranks and files: squares that piece reaches now,
//     with none of our pieces on them, that the enemy does not hold, so our
//     piece would not be lost there. The queen attacks a slider's square, so
//     the enemy fails to hold it only when we attack it twice. Per square,
//     knights and sliders apart.
//   OVERLOAD: an enemy piece that is the only defender of two or more enemy
//     pieces (not pawns) we attack: taking one of them takes the defender
//     away from the other. Per defender. The candidates are the enemy pieces
//     we attack that the enemy attacks exactly once, so each has a single
//     defender, found from its square.
//   PAWN PUSH (as in 1.7): the enemy pieces one of our pawns would attack
//     after advancing one square, to an empty square no enemy pawn attacks.
//
// Each side is one instance of threat_terms(), a template on the side: with
// the color known at compile time, a term's sign and the addresses of the
// side's maps are constants, which saves about 70 instructions per evaluation
// over a function that takes the color as an argument.

// The cell of a victim in the row of a pawn, a minor, a rook or a queen, by
// its piece type and whether it is loose: [piece type][loose]. A held pawn is
// never a target, and neither the king nor an empty square is ever a victim,
// so those entries are never read.
static constexpr int THREAT_CELL[KING + 1][2] = {
    { 0, 0 },                                             // NO_PIECE_TYPE
    { 0, W_THREAT_PAWN_LOOSE_MG },                        // PAWN
    { W_THREAT_MINOR_HELD_MG, W_THREAT_MINOR_LOOSE_MG },  // KNIGHT
    { W_THREAT_MINOR_HELD_MG, W_THREAT_MINOR_LOOSE_MG },  // BISHOP
    { W_THREAT_ROOK_HELD_MG,  W_THREAT_ROOK_LOOSE_MG },   // ROOK
    { W_THREAT_QUEEN_HELD_MG, W_THREAT_QUEEN_LOOSE_MG },  // QUEEN
    { 0, 0 }                                              // KING
};

// The cell of a loose victim in the king's row, by its piece type. A queen
// never gets there (see above) and the king is never a victim.
static constexpr int THREAT_KING_CELL[KING + 1] = {
    0,                            // NO_PIECE_TYPE
    W_THREAT_KING_ON_PAWN_MG,     // PAWN
    W_THREAT_KING_ON_MINOR_MG,    // KNIGHT
    W_THREAT_KING_ON_MINOR_MG,    // BISHOP
    W_THREAT_KING_ON_ROOK_MG,     // ROOK
    0,                            // QUEEN
    0                             // KING
};

template <typename Recorder>
void EvalWalk<Recorder>::threats() {
    threat_terms<WHITE>();
    threat_terms<BLACK>();
}

template <typename Recorder>
template <Color us>
void EvalWalk<Recorder>::threat_terms() {
    const Color    them = ~us;
    const Bitboard hold = held_[them];
    // The enemy's pieces: neither its pawns nor its king.
    const Bitboard pieces = board_.by_color[them]
                          & ~(board_.piece_bb(PAWN) | board_.piece_bb(KING));

    // THE ROWS.
    Bitboard targets = (pieces | (pawns_[them] & ~hold)) & all_atk_[us];
    if (targets) {
        const Bitboard minor_atk = atk_[us][KIND_KNIGHT]
                                 | atk_[us][KIND_BISHOP];
        do {
            const Square    sq    = pop_lsb(targets);
            const Bitboard  bit   = square_bb(sq);
            const PieceType pt    = type_of(board_.piece_at(sq));
            const bool      loose = !(hold & bit);
            const int       cell  = THREAT_CELL[pt][loose];
            // The cheapest kind of piece attacking it picks the row.
            if (bit & pawn_atk_[us])
                term(us, THREAT_BY_PAWN_START + cell, 1);
            else if (bit & minor_atk)
                term(us, THREAT_BY_MINOR_START + cell, 1);
            else if (bit & atk_[us][KIND_ROOK])
                term(us, THREAT_BY_ROOK_START + cell, 1);
            else if (bit & atk_[us][KIND_QUEEN])
                term(us, THREAT_BY_QUEEN_START + cell, 1);
            else if (loose && pt != QUEEN)   // our king alone attacks it
                term(us, THREAT_BY_KING_START + THREAT_KING_CELL[pt], 1);
        } while (targets);
    }

    // RESTRICTED SQUARES.
    term(us, THREAT_EXTRA_START + W_THREAT_RESTRICTED_MG,
         popcount(all_atk_[them] & ~board_.by_color[them] & held_[us]));

    // QUEEN HITS, against every enemy queen (with two, the union of their
    // squares). Both counts are mostly zero, and a term with a count of zero
    // adds nothing, so those are skipped.
    Bitboard queens = board_.piece_bb(them, QUEEN);
    if (queens) {
        const Bitboard safe = ~board_.by_color[us] & ~hold;
        Bitboard knight_squares = EMPTY_BB;
        do
            knight_squares |= knight_attack(pop_lsb(queens));
        while (queens);
        if (const Bitboard hits = knight_squares & atk_[us][KIND_KNIGHT] & safe)
            term(us, THREAT_EXTRA_START + W_THREAT_KNIGHT_HIT_MG,
                 popcount(hits));
        if (const Bitboard hits = ((queen_diag_[them] & atk_[us][KIND_BISHOP])
                                 | (queen_line_[them] & atk_[us][KIND_ROOK]))
                                & safe)
            term(us, THREAT_EXTRA_START + W_THREAT_SLIDER_HIT_MG,
                 popcount(hits));
    }

    // OVERLOAD. The candidates: enemy pieces we attack that the enemy attacks
    // exactly once. Two at least, or no defender can have two of them.
    Bitboard single = pieces & all_atk_[us]
                    & all_atk_[them] & ~attacked2_[them];
    if (single & (single - 1)) {
        const Bitboard knights  = board_.piece_bb(them, KNIGHT);
        const Bitboard diagonal = board_.piece_bb(them, BISHOP)
                                | board_.piece_bb(them, QUEEN);
        const Bitboard straight = board_.piece_bb(them, ROOK)
                                | board_.piece_bb(them, QUEEN);
        const Bitboard king     = board_.piece_bb(them, KING);
        Bitboard seen = EMPTY_BB, overloaded = EMPTY_BB;
        do {
            // The candidate's one defender: the enemy pawn, piece or king
            // that attacks its square. The enemy pawns that attack the square
            // stand where a pawn of ours on it would attack: on the two
            // squares diagonally in front of it, as we look forward.
            const Square   sq       = pop_lsb(single);
            const Bitboard defender = (pawn_attack(us, sq)     & pawns_[them])
                                    | (knight_attack(sq)       & knights)
                                    | (bishop_attack(sq, occ_) & diagonal)
                                    | (rook_attack(sq, occ_)   & straight)
                                    | (king_attack(sq)         & king);
            overloaded |= seen & defender;
            seen       |= defender;
        } while (single);
        if (overloaded)
            term(us, THREAT_EXTRA_START + W_THREAT_OVERLOAD_MG,
                 popcount(overloaded));
    }

    // PAWN PUSH: advance one square to an empty square no enemy pawn attacks,
    // and count the enemy pieces the pawn would attack from there.
    Bitboard pushes = (us == WHITE) ? shift_north(pawns_[us])
                                    : shift_south(pawns_[us]);
    pushes &= ~occ_;
    pushes &= ~pawn_atk_[them];
    term(us, THREAT_EXTRA_START + W_THREAT_PAWN_PUSH_MG,
         popcount(pawn_attacks_bb(us, pushes) & pieces));
}

// -----------------------------------------------------------------------------
// Tempo and the passed pawns in play (POSITIONAL2's tempo, the PASSER_* groups)
// -----------------------------------------------------------------------------
// TEMPO: a bonus for the side to move, the one term that captures who is on
// move. It is credited to the side to move rather than to a colour, so it
// carries the side-to-move sign through the White-minus-Black poles and
// survives the final sign-flip. (POSITIONAL2's other term, the bishop
// outpost, is computed with the minor pieces, in minor_terms().)
//
// THE PASSED PAWNS IN PLAY. The pawn terms score each passed pawn by its rank
// from the pawns alone (PASSED_BONUS); these score what the pieces and the
// kings do to it, each in a table by the passer's relative rank: the further
// the pawn has come, the more each of them can weigh, and the fit sets how
// much. For each passed pawn -- the ones in passed_, found by the pawn terms
// or kept by the pawn cache, so no pawn is tested again here --, with "in
// front" meaning its stop square:
//   - the kings (PASSER_KING): the Chebyshev distance from our king to the
//     square in front, and from the enemy king. A king near the square in
//     front escorts the pawn, or stops it;
//   - the square in front (PASSER_PATH): an enemy piece on it blockades the
//     pawn (BLOCKED); empty, and attacked by no enemy piece or king or held
//     by us (held_, from run()), it lets the pawn step there without being
//     won (SAFE_ADVANCE);
//   - the path (PASSER_PATH): every square from the one in front to the
//     promotion square empty and attacked by no enemy pawn, piece or king,
//     so nothing stands in the way or covers it (SAFE_PATH);
//   - behind (PASSER_ROOK): the first piece behind the pawn on its file, if
//     it is a rook or a queen: ours backs the advance and keeps the pawn
//     defended as it goes (OWN), the enemy's attacks it from behind, and the
//     squares it will cross (ENEMY).
// All masks and lookups, no per-square loops.
template <typename Recorder>
void EvalWalk<Recorder>::tempo_and_passers() {
    term(board_.side_to_move, POSITIONAL2_START + W_POS2_TEMPO_MG, 1);

    for (Color us : { WHITE, BLACK }) {
        const Color    them        = ~us;
        const Bitboard our_heavy   = board_.piece_bb(us, ROOK)
                                   | board_.piece_bb(us, QUEEN);
        const Bitboard their_heavy = board_.piece_bb(them, ROOK)
                                   | board_.piece_bb(them, QUEEN);

        Bitboard passers = passed_[us];
        while (passers) {
            const Square psq = pop_lsb(passers);

            // The pair of the passer's relative rank, in every row below.
            const int rank2 =
                2 * ((us == WHITE) ? rank_of(psq) : 7 - rank_of(psq));

            // The square in front, and the path: from it up to (and
            // including) the promotion square.
            const Square   stop    = (us == WHITE) ? Square(psq + 8)
                                                   : Square(psq - 8);
            const Bitboard stop_bb = square_bb(stop);
            const Bitboard path    = (us == WHITE) ? fill_north_bb(stop_bb)
                                                   : fill_south_bb(stop_bb);

            // ----- PASSER_KING -----
            term(us, PASSER_KING_START + W_PASSER_KING_OWN + rank2,
                 chebyshev_distance(king_sq_[us], stop));
            term(us, PASSER_KING_START + W_PASSER_KING_ENEMY + rank2,
                 chebyshev_distance(king_sq_[them], stop));

            // ----- PASSER_PATH -----
            // An enemy pawn cannot stand in front of a passed pawn, nor attack
            // the square in front: the enemy found there is a piece or the
            // king, and so are its attackers. Where we hold the square, a
            // piece that takes the pawn there is taken back.
            if (stop_bb & board_.by_color[them])
                term(us, PASSER_PATH_START + W_PASSER_BLOCKED + rank2, 1);
            else if (!(stop_bb & occ_)
                     && (!(stop_bb & all_atk_[them]) || (stop_bb & held_[us])))
                term(us, PASSER_PATH_START + W_PASSER_SAFE_ADVANCE + rank2, 1);
            if (!(path & (occ_ | all_atk_[them])))
                term(us, PASSER_PATH_START + W_PASSER_SAFE_PATH + rank2, 1);

            // ----- PASSER_ROOK -----
            // A rook on the passer's square would attack along its file up to
            // the first piece each way; without the path, what is left ends at
            // the first piece behind the pawn, if there is one.
            const Bitboard behind =
                rook_attack(psq, occ_) & file_bb(file_of(psq)) & ~path;
            if (behind & our_heavy)
                term(us, PASSER_ROOK_START + W_PASSER_ROOK_OWN + rank2, 1);
            else if (behind & their_heavy)
                term(us, PASSER_ROOK_START + W_PASSER_ROOK_ENEMY + rank2, 1);
        }
    }
}

// -----------------------------------------------------------------------------
// THE COMPLEXITY (COMPLEXITY group, the COMPLEXITY method)
// -----------------------------------------------------------------------------
// How much the endgame value of the position is likely to count: one sum for
// the position, of terms that belong to neither side (what each term counts:
// see the COMPLEXITY offsets in eval.h), and the adjustment of the endgame
// pole that a transform makes of it.
//
// Why a transform. Every other term belongs to a side: it adds to, or takes
// from, that side's score. A pawn more on the board, or the last piece
// traded off, helps neither side as such, but changes how likely the side
// ahead, whichever it is, is to win: more pawns, and pawn endings, tend to
// make it likelier. The fit sets by how much. So the sum takes the sign of
// the endgame value before it is added: a positive sum makes the value's
// magnitude larger, whichever side it favours, and a negative one smaller.
// A negative sum never takes more than the whole value: it can bring the
// value to 0, never past it, since the complexity says how much an
// advantage counts, not who has it. A NORMAL group, whose terms add up
// whatever the score, can do neither.
//
// The endgame value is the endgame pole -- every term of every other group
// in it, the king danger's penalties too -- plus material: the score the
// position would have at phase 0, before the mopup and the endgame scale,
// the score the complexity is about. The adjustment goes to the endgame
// pole, before the single blend, so the phase weighs it as it weighs the
// pole: in full when no piece is left to set the phase, not at all when all
// of them are. Only the endgame weights of the group are read; its
// middlegame weights stay 0. The adjustment comes before the mopup decision
// and the endgame scale, which read the score it makes.
//
// Everything is read from run()'s facts and the board: the pawns, and
// whether any knight, bishop, rook or queen is left.

// The two halves of the board, for FLANKS: the queenside, files a to d, and
// the kingside, files e to h.
static constexpr Bitboard QUEENSIDE =
    FILE_A_BB | FILE_B_BB | FILE_C_BB | FILE_D_BB;
static constexpr Bitboard KINGSIDE =
    FILE_E_BB | FILE_F_BB | FILE_G_BB | FILE_H_BB;

// The complexity's sum: each count of the group, COMPLEXITY_SLOTS / 2 of
// them, times the endgame weight of its pair in `weights`. The one
// definition of the sum: the walk takes it over eval_weights[], and
// score_from_trace() below over the weights it is given.
static inline int complexity_sum(const int* counts, const int* weights) {
    int sum = 0;
    for (int p = 0; p < COMPLEXITY_SLOTS / 2; p++)
        sum += counts[p] * weights[COMPLEXITY_START + 2 * p + 1];
    return sum;
}

// The transform of the complexity: the adjustment to the endgame pole of a
// position whose endgame value is `value` and whose sum is `sum` -- the sum,
// with the sign of the value, but never more than the whole value taken
// away: sign(value) * max(sum, -|value|). A value of 0 has no sign, and
// takes 0. The one definition of the transform: the walk applies it, and
// score_from_trace() below.
static inline int complexity_adjustment(int value, int sum) {
    if (value > 0) return std::max(sum, -value);
    if (value < 0) return -std::max(sum, value);
    return 0;
}

// The complexity of the position, for finish(): `eg` is the endgame total
// of the poles, with every other term in it. Returns the adjustment, which
// finish() adds to it.
template <typename Recorder>
int EvalWalk<Recorder>::complexity(int eg) {
    const Bitboard pawns       = pawns_[WHITE] | pawns_[BLACK];
    const Bitboard pieces      = occ_ & ~(pawns | board_.piece_bb(KING));
    const bool     both_flanks = (pawns & QUEENSIDE) && (pawns & KINGSIDE);

    int counts[COMPLEXITY_SLOTS / 2];
    counts[W_CX_BIAS_MG / 2]        = 1;
    counts[W_CX_PAWNS_MG / 2]       = popcount(pawns);
    counts[W_CX_FLANKS_MG / 2]      = both_flanks ? 1 : 0;
    counts[W_CX_PAWN_ENDING_MG / 2] = pieces ? 0 : 1;

    const int value  = eg + material_;
    const int sum    = complexity_sum(counts, eval_weights);
    const int adjust = complexity_adjustment(value, sum);
    rec_.complexity(counts, value, sum, adjust);
    return adjust;
}

// -----------------------------------------------------------------------------
// finish: complexity, blend, material, mopup, KPK, endgame scale, side to move
// -----------------------------------------------------------------------------
template <typename Recorder>
Score EvalWalk<Recorder>::finish(int phase) {
    // The two poles out of their packed total (see PACKED WEIGHTS: exact),
    // the complexity's adjustment of the endgame pole (THE COMPLEXITY
    // above), then the single tapered blend, plus the exact material term.
    // This is the same expression score_from_trace() and
    // score_from_breakdown() apply, so every path produces the same integer
    // for every position. The only division of the poles that rounds; it
    // truncates toward zero.
    int mg = 0;
    int eg = 0;
    unpack_poles(poles_, mg, eg);
    eg += complexity(eg);
    Score score = Score((mg * phase + eg * (256 - phase)) / 256) + material_;

    // Mopup: only in pawnless endings where one side has a decisive material
    // edge and can force mate (see the mopup notes above). The stronger side
    // is read off the sign of the score so far.
    Score       mopup  = 0;
    MopupStatus status = MopupStatus::APPLIED;
    if (board_.piece_bb(PAWN) != 0) {
        status = MopupStatus::PAWNS_ON_BOARD;
    } else if (std::abs(score) < MOPUP_THRESHOLD) {
        status = MopupStatus::BELOW_THRESHOLD;
    } else {
        const Color strong = (score > 0) ? WHITE : BLACK;
        if (cannot_force_mate(board_, strong))
            status = MopupStatus::CANNOT_FORCE_MATE;
        else
            mopup = mopup_bonus(board_, strong);
    }
    score += mopup;
    rec_.mopup(mopup, status);

    // King and pawn against king: the bitbase (kpk.h) knows the result. A
    // won position gets KPK_WIN_BONUS for the side with the pawn and no
    // scale below; a drawn one takes the scale SCALE_KPK_DRAWN, whatever the
    // score says. Phase 0 leaves only kings and pawns on the board, so one
    // pawn makes it king and pawn against king.
    const Bitboard pawns      = board_.piece_bb(PAWN);
    Score          kpk        = 0;
    KpkStatus      kpk_status = KpkStatus::NOT_KPK;
    if (phase == 0 && popcount(pawns) == 1) {
        const Color strong = (board_.piece_bb(WHITE, PAWN) != 0) ? WHITE
                                                                 : BLACK;
        if (KPK::wins(strong, board_.side_to_move, king_sq_[strong],
                      king_sq_[~strong], lsb(pawns))) {
            kpk_status = KpkStatus::WIN;
            kpk        = (strong == WHITE) ? KPK_WIN_BONUS : -KPK_WIN_BONUS;
        } else {
            kpk_status = KpkStatus::DRAW;
        }
    }
    score += kpk;
    rec_.kpk(kpk, kpk_status);

    // Endgame scaling: shrink the score toward zero when the material
    // signature says the position cannot be converted. Multiplicative and
    // never zero, so the ordering between "keep the piece" and "lose it"
    // survives (see SCALE_* in eval.h). The strong side is read off the
    // sign of the score, the same way the mopup decision picks it. A king
    // and pawn against king takes the bitbase's factor instead: none for a
    // win, SCALE_KPK_DRAWN for a draw.
    const int scale = (kpk_status == KpkStatus::WIN)  ? SCALE_NORMAL
                    : (kpk_status == KpkStatus::DRAW) ? SCALE_KPK_DRAWN
                    : endgame_scale(board_, (score > 0) ? WHITE : BLACK);
    rec_.scale(scale);
    if (scale != SCALE_NORMAL)
        score = Score(score * scale / SCALE_NORMAL);

    // Final sign-flip: the search expects "good for the side to move".
    return (board_.side_to_move == WHITE) ? score : -score;
}

// =============================================================================
// PUBLIC ENTRY POINTS
// =============================================================================

// The search's evaluation: the walk with nothing recorded, the pawn
// structure and each king's shelter and storm taken from (and stored in) the
// caller's context. In the hot path -- millions of calls per second -- so
// every section works on bitboards, with no allocations and no virtual
// dispatch.
Score evaluate(const Board& board, EvalContext& ctx) {
    NoRecorder rec;
    EvalWalk<NoRecorder> walk(board, rec);
    return walk.run(&ctx);
}

// The coefficient trace: the walk with the counting recorder. The trace is
// zeroed first so the recorder can simply add; endgame_scale starts at
// SCALE_NORMAL and is overwritten by the walk with the factor it applies.
void trace_evaluate(const Board& board, EvalTrace& trace) {
    for (int i = 0; i < NUM_WEIGHTS; i++) trace.coefficients[i] = 0;
    for (Color c : { WHITE, BLACK })
        for (int p = 0; p < KING_DANGER_SLOTS / 2; p++) trace.king_danger[c][p] = 0;
    for (int p = 0; p < COMPLEXITY_SLOTS / 2; p++) trace.complexity[p] = 0;
    trace.phase_mg         = 0;
    trace.additional_score = 0;
    trace.material         = 0;
    trace.endgame_scale    = SCALE_NORMAL;

    TraceRecorder rec{ trace };
    EvalWalk<TraceRecorder> walk(board, rec);
    walk.run(nullptr);  // the score itself is not needed: the trace is the output
}

// The two poles a trace adds up to under a weight set, before the
// complexity: the MG slots' counts times their weights summed into
// mg_total, the EG slots' into eg_total, and each king's danger penalty
// taken from its side -- the king's sums over its counts, through the
// transform the walk applies (king_danger_penalty()). The first step of
// score_from_trace(), and, with the material, the endgame value of
// endgame_value_from_trace().
//
// Layout reminder: in every group, MG slots are at even local offsets and EG
// slots at odd local offsets. Because group base indices are all even (see
// WEIGHT_GROUPS in eval.h), absolute even indices are MG and absolute odd
// indices are EG. We rely on that here. The KING_DANGER and COMPLEXITY
// slots of coefficients[] are 0, so the first loop adds nothing for them.
static void trace_poles(const EvalTrace& trace, const int* weights,
                        int& mg_total, int& eg_total) {
    mg_total = 0;
    eg_total = 0;
    for (int i = 0; i < NUM_WEIGHTS; i += 2) {
        mg_total += trace.coefficients[i + 0] * weights[i + 0];
        eg_total += trace.coefficients[i + 1] * weights[i + 1];
    }
    // Each king's danger. A king the gate kept out has every count at 0, so
    // its sums and its penalty are 0.
    for (Color c : { WHITE, BLACK }) {
        int sum_mg = 0, sum_eg = 0;
        for (int p = 0; p < KING_DANGER_SLOTS / 2; p++) {
            sum_mg += trace.king_danger[c][p] * weights[KING_DANGER_START + 2 * p];
            sum_eg += trace.king_danger[c][p] * weights[KING_DANGER_START + 2 * p + 1];
        }
        int pen_mg = 0, pen_eg = 0;
        king_danger_penalty(sum_mg, sum_eg, pen_mg, pen_eg);
        mg_total += (c == WHITE) ? -pen_mg : pen_mg;
        eg_total += (c == WHITE) ? -pen_eg : pen_eg;
    }
}

// score_from_trace: reconstructs the score evaluate() would produce, given a
// trace and a weight set. The weight set is parameterised so external tooling
// can plug in alternate weights (the whole point of tracing).
//
// Takes the two poles of the trace (trace_poles() above), adjusts the
// endgame pole by the complexity -- the trace's counts times the endgame
// weights, through the transform the walk applies, on the endgame value
// (complexity_sum(), complexity_adjustment()) --, applies the phase blend,
// adds the additional_score, applies the recorded endgame scale, and finally
// flips sign for Black to match evaluate()'s side-to-move convention.
Score score_from_trace(const EvalTrace& trace,
                       const int*       weights,
                       Color            side_to_move) {
    int mg_total = 0;
    int eg_total = 0;
    trace_poles(trace, weights, mg_total, eg_total);
    const int sum = complexity_sum(trace.complexity, weights);
    eg_total += complexity_adjustment(eg_total + trace.material, sum);
    Score blended = Score((mg_total * trace.phase_mg
                         + eg_total * (256 - trace.phase_mg)) / 256);
    Score from_white = blended + trace.additional_score;
    if (trace.endgame_scale != SCALE_NORMAL)
        from_white = Score(from_white * trace.endgame_scale / SCALE_NORMAL);
    return (side_to_move == WHITE) ? from_white : -from_white;
}

// endgame_value_from_trace: the value the complexity's transform adjusts, as
// score_from_trace() computes it on its way: the endgame pole of the trace
// (trace_poles() above) plus its material, White's view.
int endgame_value_from_trace(const EvalTrace& trace, const int* weights) {
    int mg_total = 0;
    int eg_total = 0;
    trace_poles(trace, weights, mg_total, eg_total);
    return eg_total + trace.material;
}

// The "eval" breakdown: the walk with the per-group, per-side recorder.
// `out` is reset to all zeros first (mopup 0, status APPLIED, material and
// poles 0) so the recorder can simply add; the walk then sets the phase, the
// complexity, the mopup decision and the scale factor.
void breakdown_evaluate(const Board& board, EvalBreakdown& out) {
    out = EvalBreakdown{};
    BreakdownRecorder rec{ out };
    EvalWalk<BreakdownRecorder> walk(board, rec);
    walk.run(nullptr);  // the printout recomputes the total from `out`
}

// score_from_breakdown: the total a breakdown adds up to, by evaluate()'s
// own expression -- the White-minus-Black group poles summed and blended
// once, plus the exact material, mopup and KPK terms, then the endgame scale
// and the side-to-move sign. The COMPLEXITY row holds the adjustment the walk
// made to the endgame pole, so the sum of the rows has it. Computed from the
// recorded values only, so the "eval" command's check compares two
// independent numbers: this one, and evaluate() through the caches of its
// context.
Score score_from_breakdown(const EvalBreakdown& b, Color side_to_move) {
    int mg_total = 0;
    int eg_total = 0;
    for (int g = 0; g < NUM_WEIGHT_GROUPS; g++) {
        mg_total += b.mg[g][WHITE] - b.mg[g][BLACK];
        eg_total += b.eg[g][WHITE] - b.eg[g][BLACK];
    }
    Score from_white = Score((mg_total * b.phase_mg
                            + eg_total * (256 - b.phase_mg)) / 256)
                     + (b.material[WHITE] - b.material[BLACK])
                     + b.mopup + b.kpk;
    if (b.endgame_scale != SCALE_NORMAL)
        from_white = Score(from_white * b.endgame_scale / SCALE_NORMAL);
    return (side_to_move == WHITE) ? from_white : -from_white;
}
