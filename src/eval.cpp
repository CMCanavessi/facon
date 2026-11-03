// =============================================================================
// Last modified: 2026-10-07 14:05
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
//   - Pawn structure (isolated, doubled, backward, passed, connected)
//   - Positional terms (mobility, open files, rook on 7th, bishop pair,
//     knight and bishop outposts)
//   - Piece tropism (tunable per-piece bonus for proximity to the enemy king,
//     bucketed by Chebyshev distance)
//   - King safety: attackers on the king zone (per-attacker-type weights plus
//     attacker-count buckets), pawn shelter and storm, open files toward the
//     king and safe checks
//   - Threats (what is attacked, and by what)
//   - Tempo and passed-pawn refinements
//   - Mopup term (drives toward mate in pawnless winning endings)
//   - Endgame scaling (shrinks drawish material signatures toward zero)
//
// Output convention: positive = good for the side to move, negative = bad.
// All values are in centipawns (100 = one pawn). Game phase is tracked on
// a 0..256 scale, with 256 = full middlegame material and 0 = pure endgame
// (only kings on the board); see game_phase() below.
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
// =============================================================================

#include "eval.h"
#include "bitboard.h"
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
// IMPORTANT: this is not `const`. The whole point of centralising the weights
// is that they can be mutated in place during tuning. Read-only callers (the
// evaluation walk) treat the array as read-only by convention; only the tuning
// driver writes to it.
//
// Notation. Every group stores (MG, EG) pairs, so each row reads mg, eg, mg,
// eg, ... with two spaces between one pair and the next. A piece-square table
// takes eight rows of eight squares: the first row is rank 1 (a1..h1) and the
// last is rank 8, from White's perspective (index 0 = a1, index 63 = h8).
// Black pieces are mirrored vertically (sq ^ 56) before indexing; see the
// piece-square section below.
//
// Material folded into the piece-square tables. The fit modelled material as
// five parameters of its own, while PIECE_VALUE stays fixed at
// 100/320/330/500/900; the fitted material was then folded into the tables,
// each entry holding fitted_material + fitted_entry - PIECE_VALUE (per
// phase), so the evaluation reproduces what the fit optimised. That is why
// the queen table runs from about +90 to +230 in MG and +300 to +490 in EG,
// and the rook table's EG entries all sit above +130: the fit valued those
// pieces above their fixed PIECE_VALUE, and the difference lives in the
// table. The king table carries no fold (the king's material value is 0).
//
// All values are in centipawns (100 cp = one pawn). Negative entries are
// penalties for the side that owns the feature; positive entries are bonuses.

int eval_weights[NUM_WEIGHTS] = {
// ---- PAWN_STRUCT (offsets 0..15): isolated, doubled, backward, connected; slots 8..15 reserved ----
      -10,   -9,     -4,  -21,      1,   -5,     12,    9,      0,    0,      0,    0,      0,    0,      0,    0,
// ---- PASSED_BONUS (offsets 16..31): passed pawn by relative rank; ranks 0 and 7 unreachable, kept at 0 ----
        0,    0,    -26,  -37,    -38,  -22,    -37,   16,    -10,   56,    -10,  132,     27,  173,      0,    0,
// ---- MOBILITY (offsets 32..39): safe squares per knight, bishop, rook, queen ----
        7,    4,      7,    5,      3,    4,      4,    1,
// ---- ROOK_BONUSES (offsets 40..45): rook on an open file, a semi-open file, the seventh rank ----
       36,    3,     14,   13,     -3,   36,
// ---- BISHOP_PAIR (offsets 46..47): both bishops on the board ----
       24,   72,
// ---- KNIGHT_OUTPOST (offsets 48..51): knight outpost, reachable and pawn-supported tiers ----
       19,  -14,     38,   19,
// ---- PST_PAWN (offsets 52..179): pawn square table, material folded in ----
      -20,   13,    -20,   13,    -20,   13,    -20,   13,    -20,   13,    -20,   13,    -20,   13,    -20,   13,
      -42,   33,    -36,   30,    -28,   23,    -36,   18,    -20,   31,     -9,   22,      1,   12,    -35,   11,
      -50,   29,    -43,   25,    -35,   18,    -32,   20,    -21,   19,    -25,   18,    -14,   11,    -29,    9,
      -40,   36,    -41,   35,    -25,   19,    -14,   11,    -10,   10,    -12,   15,    -23,   22,    -28,   15,
      -34,   55,    -24,   44,    -20,   29,    -16,   13,      6,   10,     -3,   20,     -9,   33,    -23,   30,
       -9,   76,    -19,   82,     13,   45,     20,   11,     34,    5,     55,   27,     26,   62,    -13,   65,
       25,   97,     31,   87,     15,   98,     52,   48,     30,   51,     21,   67,    -47,  101,    -71,  115,
      -20,   13,    -20,   13,    -20,   13,    -20,   13,    -20,   13,    -20,   13,    -20,   13,    -20,   13,
// ---- PST_KNIGHT (offsets 180..307): knight square table, material folded in ----
        0,    8,     38,    3,     44,   25,     61,   26,     65,   27,     71,   15,     43,   12,     39,    1,
       35,   13,     48,   28,     62,   37,     78,   34,     80,   33,     77,   32,     73,   16,     68,   24,
       41,   23,     66,   38,     72,   45,     84,   57,    100,   54,     84,   39,     89,   33,     67,   26,
       52,   43,     72,   51,     86,   64,     92,   62,    101,   68,    100,   57,    103,   46,     76,   31,
       56,   55,     73,   59,     90,   67,     86,   74,     82,   78,    110,   65,     85,   64,     84,   44,
       39,   49,     58,   55,     60,   69,     69,   74,     77,   73,     92,   51,     56,   52,     39,   41,
       34,   30,     56,   42,     57,   50,     67,   52,     57,   44,     77,   41,     37,   44,     46,   12,
      -92,  -47,    -60,   18,    -30,   46,     11,   33,     38,   41,    -27,   19,    -71,   28,    -56,  -68,
// ---- PST_BISHOP (offsets 308..435): bishop square table, material folded in ----
       78,   -2,     98,   22,     75,    8,     75,   16,     82,   13,     72,   21,     91,    4,    104,  -26,
       84,   13,     89,    6,    101,    7,     80,   20,     92,   20,    100,   14,    111,   12,     94,   -7,
       68,   15,     96,   27,     93,   28,     90,   32,     93,   39,     97,   30,     96,   21,     96,    6,
       71,   19,     62,   30,     80,   34,    105,   29,     99,   30,     82,   33,     78,   32,     92,    5,
       52,   32,     88,   32,     71,   33,     81,   46,     82,   37,     81,   40,     84,   35,     51,   40,
       59,   40,     60,   33,     55,   39,     44,   37,     45,   40,     77,   44,     63,   41,     48,   48,
       50,   22,     53,   32,     55,   33,     34,   45,     18,   40,     40,   39,     20,   42,     15,   32,
       43,   30,     20,   37,     20,   35,    -33,   50,    -39,   53,    -18,   34,     26,   32,      3,   19,
// ---- PST_ROOK (offsets 436..563): rook square table, material folded in ----
       20,  155,     26,  153,     31,  159,     40,  150,     46,  143,     41,  147,     43,  143,     27,  139,
        8,  154,     13,  160,     27,  159,     31,  156,     36,  149,     42,  144,     61,  134,     22,  139,
        5,  167,     10,  167,     17,  164,     20,  164,     30,  158,     32,  154,     64,  137,     38,  139,
        4,  179,      9,  180,     18,  178,     26,  175,     23,  174,     16,  175,     42,  166,     23,  165,
       11,  191,     32,  184,     30,  191,     20,  190,     19,  181,     36,  175,     39,  181,     23,  177,
       10,  191,     41,  186,     33,  190,     17,  190,     33,  185,     44,  180,     81,  174,     35,  174,
       22,  157,     23,  167,     39,  169,     39,  164,      3,  172,     52,  158,     48,  152,     64,  143,
       29,  186,     32,  187,     26,  196,     17,  193,     12,  193,     35,  192,     38,  193,     50,  186,
// ---- PST_QUEEN (offsets 564..691): queen square table, material folded in ----
      190,  351,    199,  349,    206,  355,    206,  366,    210,  351,    196,  353,    206,  338,    202,  333,
      202,  353,    202,  363,    206,  369,    212,  371,    211,  376,    219,  353,    227,  323,    234,  300,
      195,  364,    200,  396,    199,  407,    196,  404,    201,  410,    208,  400,    223,  382,    216,  371,
      194,  382,    192,  410,    194,  415,    203,  421,    204,  406,    203,  409,    214,  400,    218,  395,
      184,  399,    197,  407,    197,  407,    173,  424,    173,  426,    194,  409,    196,  419,    197,  401,
      189,  394,    183,  403,    178,  429,    161,  433,    154,  443,    182,  424,    193,  397,    183,  403,
      174,  397,    162,  417,    164,  442,    127,  459,     90,  486,    157,  433,    146,  444,    202,  408,
      147,  405,    165,  398,    181,  415,    191,  408,    160,  415,    165,  419,    223,  358,    164,  399,
// ---- PST_KING (offsets 692..819): king square table, no material fold (king value 0) ----
       12,  -80,     37,  -56,     29,  -33,    -38,  -12,     11,  -37,    -28,  -20,     17,  -49,     20,  -92,
       36,  -56,      3,  -20,      7,   -9,    -10,   -2,    -15,    1,     -8,   -8,     12,  -24,     17,  -50,
      -36,  -40,     -2,  -15,    -30,    3,    -23,   12,    -17,    9,    -32,    4,    -17,  -11,    -52,  -27,
      -54,  -38,    -25,  -10,    -43,   13,    -83,   29,    -75,   27,    -47,   11,    -66,    2,   -136,  -10,
      -41,  -26,     -9,   -1,    -36,   21,    -85,   36,    -82,   33,    -60,   28,    -61,   16,   -136,    5,
      -73,  -12,     76,    1,     18,   20,    -20,   33,     31,   32,     87,   19,     25,   21,    -17,   -5,
      -66,  -16,     18,    9,      4,   18,    110,   -2,     44,   13,     34,   30,     45,   22,    -30,    1,
      107, -112,    119,  -62,    110,  -43,     -3,   -1,     24,  -20,    -12,   -6,     44,  -16,    180, -132,
// ---- KING_SAFETY (offsets 820..835): king-zone attackers by type; attacker-count buckets 1, 2, 3, 4+ ----
       -9,    8,    -32,   -7,    -35,   11,    -20,  -20,     26,    1,     20,    1,    -20,   -6,   -121,   51,
// ---- TROPISM (offsets 836..867): N, B, R, Q distance to the enemy king; buckets 1, 2, 3, 4+ ----
      -10,   32,    -10,   41,    -35,   62,    -69,   63,    -41,   24,    -28,   46,    -53,   56,    -72,   71,
      -22,   84,    -30,   83,    -58,   92,    -83,  102,      8,    0,    -29,  139,    -89,  144,   -120,  129,
// ---- SHELTER_STORM (offsets 868..899): own-pawn shelter and enemy-pawn storm by file and distance ----
       24,   -4,     11,    2,     -1,   -5,    -10,    2,     14,    1,      1,    6,     -2,   -1,     -3,   -3,
       79,   10,    -10,  -20,     14,  -15,     22,  -19,      1,   28,    -22,  -12,     -4,  -15,     11,  -16,
// ---- KING_SAFETY_V2 (offsets 900..915): open and semi-open files at the king; safe checks by type ----
      -41,  -11,    -19,   -7,    -18,   21,    -19,   23,   -106,   -5,    -39,  -22,   -102,    8,    -40,  -74,
// ---- POSITIONAL2 (offsets 916..933): tempo; bishop outpost; passer king distance, blockade, path, guard ----
       33,   30,     10,   -4,     41,    9,      5,  -10,      2,   13,    -13,  -52,      1,  -14,    -20,   27,
       14,    7,
// ---- THREAT (offsets 934..945): pawn on minor/major, minor on major, rook on queen, hanging, push ----
       70,   28,     83,   -7,     61,    9,     72,   -2,     23,   22,     22,    5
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
    // Clamp: under-promotions can create more queens than the starting position
    // had, pushing the raw count above TOTAL_PHASE. Cap it so the scaled
    // result stays within 0..256.
    phase = std::min(phase, TOTAL_PHASE);
    // Scale 0..TOTAL_PHASE linearly to 0..256, with rounding (+ TOTAL_PHASE/2).
    return (phase * 256 + TOTAL_PHASE / 2) / TOTAL_PHASE;
}

// =============================================================================
// GEOMETRY HELPERS
// =============================================================================

// Chebyshev distance between two squares: max(|file diff|, |rank diff|), i.e.
// the number of king moves between them. Range 0..7. Used by tropism (piece
// to enemy king) and by the passed-pawn king distances.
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
static inline int tropism_bucket(int dist) {
    if (dist <= 1) return 0;
    if (dist == 2) return 1;
    if (dist == 3) return 2;
    return 3;  // 4 or more
}

// Shelter/storm bucket: a rank gap (>=1 in practice) to bucket 0..3 for
// {1, 2, 3, 4+}. A gap of 0 cannot occur (a pawn never shares the king's
// square); "no pawn on the file" is passed as SS_DIST_NONE, a gap larger than
// the board, which also lands in the 4+ bucket.
static constexpr int SS_DIST_NONE = 99;
static inline int shelter_storm_bucket(int gap) {
    if (gap <= 1) return 0;
    if (gap == 2) return 1;
    if (gap == 3) return 2;
    return 3;  // 4 or more, including SS_DIST_NONE
}

// King-safety count bucket: maps an attacker count (>= 1) to its bucket's MG
// offset within the KING_SAFETY group. Counts of 4 or more share the 4+
// bucket. The caller ensures count >= 1 (no attackers, no bucket).
static inline int count_bucket_offset(int count) {
    switch (count) {
        case 1:  return W_KS_COUNT_1_MG;
        case 2:  return W_KS_COUNT_2_MG;
        case 3:  return W_KS_COUNT_3_MG;
        default: return W_KS_COUNT_4PLUS_MG;  // 4 or more
    }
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
// promotion edge -- no per-rank loops. The one definition of "passed", used
// by the pawn structure and by the passed-pawn refinements alike.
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
// outposts use it to find the enemy pawns that could ever attack a square.
static inline Bitboard adjacent_files_bb(int f) {
    Bitboard adj = 0;
    if (f > 0) adj |= FILE_A_BB << (f - 1);
    if (f < 7) adj |= FILE_A_BB << (f + 1);
    return adj;
}

// Squares strictly ahead of `sq` from the point of view of side `us`: every
// rank above it for White, every rank below it for Black. Only enemy pawns
// there can ever attack `sq`, since pawns capture diagonally forward -- an
// enemy pawn behind or beside the square has already passed it. Used by the
// knight and bishop outposts.
//
//   White: ranks STRICTLY > rank_of(sq). For a square on rank 8 (rank_of = 7)
//     the shift would be 1ULL << 64, undefined behaviour, so the mask is an
//     explicit 0 there (no rank lies above rank 8). Knights do reach rank 8
//     in endgames, so the guard is real, not theoretical.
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
//      Range: 0..14. A score of 14 means the kings are adjacent.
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
//                        without visiting its terms one by one: the
//                        pawn-structure poles from the EvalContext cache,
//                        and material and the piece-square terms from the
//                        board's running sums (Board::psq).
//   phase(p)             the phase weight of the position (0..256).
//   term(us, slot, n)    a tuned term: n occurrences, credited to side `us`,
//                        of the (MG, EG) weight pair whose MG slot is `slot`.
//                        `n` is the count for that side alone; the walk
//                        applies the White-minus-Black sign itself.
//   material(us, v)      PIECE_VALUE v of one piece of side `us`.
//   mopup(v, status)     the mopup bonus (White's view, 0 when not applied)
//                        and the reason it was or was not applied.
//   scale(f)             the endgame scale factor applied to the score.

// evaluate(): records nothing. Every call compiles to nothing, so the walk
// it drives is the bare score computation.
struct NoRecorder {
    static constexpr bool kSeesTerms = false;
    void phase(int) {}
    void term(Color, int, int) {}
    void material(Color, Score) {}
    void mopup(Score, MopupStatus) {}
    void scale(int) {}
};

// trace_evaluate(): counts, per eval_weights[] slot, how many times the walk
// added it, White counts positive and Black counts negative. Every tuned
// term contributes the same count to its MG and its EG slot (a feature
// occurs once, whatever the phase); the blend between the two happens only
// when the score is reconstructed. Material and mopup, which are not in
// eval_weights[], go to additional_score.
struct TraceRecorder {
    static constexpr bool kSeesTerms = true;
    EvalTrace& trace;

    void phase(int p) { trace.phase_mg = p; }
    void term(Color us, int slot, int count) {
        const int n = (us == WHITE) ? count : -count;
        trace.coefficients[slot]     += n;
        trace.coefficients[slot + 1] += n;
    }
    void material(Color us, Score v) {
        trace.additional_score += (us == WHITE) ? v : -v;
    }
    void mopup(Score v, MopupStatus) { trace.additional_score += v; }
    void scale(int f) { trace.endgame_scale = f; }
};

// breakdown_evaluate(): keeps, per weight group and per side, the raw MG and
// EG poles the walk added -- count * weight, each side's own contribution
// from its own point of view. The group of a slot comes from the
// WEIGHT_GROUPS table (a short linear scan per term: a debug command can
// afford it).
struct BreakdownRecorder {
    static constexpr bool kSeesTerms = true;
    EvalBreakdown& out;

    void phase(int p) { out.phase_mg = p; }
    void term(Color us, int slot, int count) {
        const int g = weight_group_of(slot);
        out.mg[g][us] += count * eval_weights[slot];
        out.eg[g][us] += count * eval_weights[slot + 1];
    }
    void material(Color us, Score v) { out.material[us] += v; }
    void mopup(Score v, MopupStatus status) {
        out.mopup        = v;
        out.mopup_status = status;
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
// Accumulators. mg_ and eg_ hold the running White-minus-Black totals of
// every TUNED term at its raw middlegame and endgame poles. material_ holds
// the non-tuned, phase-independent material exactly, outside the blend. At
// the end one blend collapses the poles -- the only integer division of the
// evaluation, and the same expression score_from_trace() applies -- then
// mopup and the endgame scale are applied and the sign is set for the side
// to move.
//
// Every tuned term the walk visits goes through term(): it adds the weight
// pair to the poles and tells the recorder. evaluate() also adds two blocks
// already summed, without visiting their terms: the pawn structure from the
// cache, and material and the piece-square terms from the board's running
// sums (see kSeesTerms above). Integer addition is associative and
// commutative and the totals stay far from overflow, so neither the order in
// which the sections add their terms nor adding a block as one pre-summed
// number changes the result.
//
// Order of the walk, and where each weight group is computed:
//   1. phase                    game_phase()
//   2. material_and_psts()      material; PST_PAWN .. PST_KING (the board's
//                               running sums for evaluate())
//   3. pawn_structure()         PAWN_STRUCT, PASSED_BONUS (cached for evaluate())
//   4. piece_sweep(us), twice   MOBILITY, KNIGHT_OUTPOST, BISHOP_PAIR,
//                               ROOK_BONUSES, TROPISM, POSITIONAL2's bishop
//                               outpost; builds the attack maps and counts
//                               the attackers of each king zone
//   5. attack maps completed    pawns + pieces + king, per side
//   6. king_terms(us), twice    KING_SAFETY, SHELTER_STORM, KING_SAFETY_V2
//   7. threats()                THREAT
//   8. tempo_and_passers()      POSITIONAL2's tempo and passed-pawn refinements
//   9. finish()                 one blend + material, mopup, scale, sign
//
// Each knight, bishop, rook and queen has its attack set computed once, in
// step 4; steps 6 and 7 only read the maps built there.

// Index of a piece kind in the per-kind arrays below: PieceType - KNIGHT,
// so knight 0, bishop 1, rook 2, queen 3. Pawns and kings have their own
// handling and no index here.
constexpr int KIND_KNIGHT = 0;
constexpr int KIND_BISHOP = 1;
constexpr int KIND_ROOK   = 2;
constexpr int KIND_QUEEN  = 3;
constexpr int NUM_KINDS   = 4;

// The MG slot of each kind's weight in the groups that have one weight per
// kind, indexed by KIND_*. Written out from the named offsets (not computed
// from the kind index) so a layout change in eval.h cannot silently shift
// them.
static constexpr int MOBILITY_SLOT[NUM_KINDS] = {
    MOBILITY_START + W_MOBILITY_KNIGHT_MG,
    MOBILITY_START + W_MOBILITY_BISHOP_MG,
    MOBILITY_START + W_MOBILITY_ROOK_MG,
    MOBILITY_START + W_MOBILITY_QUEEN_MG
};
// First (distance-1) slot of each kind's four tropism buckets; bucket b is
// at + b * 2, since the buckets are consecutive (MG, EG) pairs.
static constexpr int TROPISM_SLOT[NUM_KINDS] = {
    TROPISM_START + W_TROP_KNIGHT_D1_MG,
    TROPISM_START + W_TROP_BISHOP_D1_MG,
    TROPISM_START + W_TROP_ROOK_D1_MG,
    TROPISM_START + W_TROP_QUEEN_D1_MG
};
static constexpr int KS_ATTACKER_SLOT[NUM_KINDS] = {
    KING_SAFETY_START + W_KS_ATTACKER_KNIGHT_MG,
    KING_SAFETY_START + W_KS_ATTACKER_BISHOP_MG,
    KING_SAFETY_START + W_KS_ATTACKER_ROOK_MG,
    KING_SAFETY_START + W_KS_ATTACKER_QUEEN_MG
};
static constexpr int SAFE_CHECK_SLOT[NUM_KINDS] = {
    KING_SAFETY_V2_START + W_KSV2_SAFECHECK_N_MG,
    KING_SAFETY_V2_START + W_KSV2_SAFECHECK_B_MG,
    KING_SAFETY_V2_START + W_KSV2_SAFECHECK_R_MG,
    KING_SAFETY_V2_START + W_KSV2_SAFECHECK_Q_MG
};

template <typename Recorder>
class EvalWalk {
public:
    EvalWalk(const Board& board, Recorder& rec) : board_(board), rec_(rec) {}

    // Runs the whole evaluation and returns the score from the side to
    // move's perspective. `ctx` is only used when the recorder lets the walk
    // take the pawn cache (Recorder::kSeesTerms false); the other recorders
    // pass nullptr.
    Score run(EvalContext* ctx);

private:
    const Board& board_;
    Recorder&    rec_;

    // The running poles and the exact material term (see above).
    int   mg_       = 0;
    int   eg_       = 0;
    Score material_ = 0;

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
    // zone; all_atk_[side] (completed in run()) is every square the side
    // attacks -- pawns, pieces and king.
    Bitboard atk_[2][NUM_KINDS]       = {};
    int      zone_hits_[2][NUM_KINDS] = {};
    Bitboard all_atk_[2]              = {};

    void  term(Color us, int slot, int count);
    void  material_and_psts();
    void  pawn_structure(EvalContext* ctx);
    void  pawn_terms();
    void  piece_attacks(Color us, int kind, Square sq, Bitboard att,
                        Bitboard mob_area);
    void  piece_sweep(Color us);
    void  king_terms(Color us);
    void  threats();
    void  tempo_and_passers();
    Score finish(int phase);
};

// -----------------------------------------------------------------------------
// term: one tuned term
// -----------------------------------------------------------------------------
// `count` occurrences of the weight pair whose MG slot is `slot`, credited to
// side `us`. White's terms add to the poles and Black's subtract, which keeps
// the poles White-minus-Black. The EG weight is always the slot after the MG
// weight (see the layout notes in eval.h).
template <typename Recorder>
inline void EvalWalk<Recorder>::term(Color us, int slot, int count) {
    const int n = (us == WHITE) ? count : -count;
    mg_ += n * eval_weights[slot];
    eg_ += n * eval_weights[slot + 1];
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

    // Everything each side attacks: the same set Board::attacked_by() builds,
    // assembled here from the maps the sweep already has.
    for (Color c : { WHITE, BLACK }) {
        all_atk_[c] = pawn_atk_[c]
                    | atk_[c][KIND_KNIGHT] | atk_[c][KIND_BISHOP]
                    | atk_[c][KIND_ROOK]   | atk_[c][KIND_QUEEN]
                    | king_attack(king_sq_[c]);
    }

    king_terms(WHITE);
    king_terms(BLACK);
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
        mg_       += w.mg - b.mg;
        eg_       += w.eg - b.eg;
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
// Five terms, all from bitboard operations, each tapered:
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
// CONNECTED: a pawn diagonally supported by a friendly pawn. Connected pawns
//   are mobile and mutually defending -- harder to attack than isolated ones.
//   Small bonus per connected pawn.
//
// Both sides run the same code; Black uses the same logic with north/south
// swapped (shift direction inverted).
//
// THE PAWN CACHE. These terms read exactly two things from the board -- the
// two pawn bitboards -- and add raw poles, not a blended score, so not even
// the game phase changes them. Their sum depends on pawn placement alone,
// which is exactly what Board::pawn_hash keys. Pawn structure changes rarely
// inside a search, so the same key recurs across most of a subtree, and the
// cache in the EvalContext turns a full recomputation into one 64-bit
// comparison for the large majority of evaluate() calls.
//
// Entries self-invalidate: a hit requires the full 64-bit key to match, so a
// slot holding a different structure simply misses and is overwritten. There
// is deliberately no clear() -- nothing in a running engine can change what a
// given pawn structure evaluates to, since eval_weights are fixed at runtime.
// The empty-slot sentinel, key 0, is also the genuine key of a pawnless
// position, and the collision is exact: with no pawns every term iterates
// zero times and the poles are (0, 0), what a zeroed slot holds. The bench
// covers it (position 10 is KBN vs K), so the fingerprint would move if this
// ever stopped being true.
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
            mg_ += e.mg;
            eg_ += e.eg;
            return;
        }
        // Miss: compute the terms into the running poles, and store their
        // sum -- the difference the computation made -- under this key.
        const int mg_before = mg_;
        const int eg_before = eg_;
        pawn_terms();
        e.key = board_.pawn_hash;
        e.mg  = int32_t(mg_ - mg_before);
        e.eg  = int32_t(eg_ - eg_before);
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

        // --- PASSED, BACKWARD, CONNECTED: loop over individual pawns ---
        Bitboard pawns = our_pawns;
        while (pawns) {
            const Square sq = pop_lsb(pawns);

            // "Stop square" = the square immediately in front of this pawn,
            // i.e. where it would move if it advanced one square: +8 (one
            // rank up) for White, -8 for Black. A pawn never stands on the
            // last rank, so the stop square is always on the board.
            const Square stop = (c == WHITE) ? Square(sq + 8) : Square(sq - 8);

            // ----- PASSED -----
            // The PASSED_BONUS row is indexed by the pawn's own relative
            // rank: White uses its absolute rank, Black mirrors (7 - rank).
            const bool passed = is_passed_pawn(sq, c, their_pawns);
            if (passed) {
                const int bonus_rank = (c == WHITE) ? rank_of(sq) : 7 - rank_of(sq);
                term(c, PASSED_BONUS_START + bonus_rank * 2, 1);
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
            // a pawn can carry both penalties.
            const bool stop_attacked = (pawn_attacks_bb(c, square_bb(stop))
                                        & their_pawns) != 0;
            const bool no_support    = !(square_bb(sq) & attack_span[c]);
            if (stop_attacked && no_support && !passed)
                term(c, PAWN_STRUCT_START + W_PAWN_BACKWARD_MG, 1);

            // ----- CONNECTED -----
            // A pawn is connected when a friendly pawn diagonally defends its
            // square. Trick: the squares from which a friendly pawn would
            // attack `sq` are exactly the squares that an enemy pawn standing
            // on `sq` would attack. So pawn_attacks_bb(~c, square_bb(sq))
            // gives those would-be defender squares; AND with our pawns tells
            // us if any friendly pawn actually sits there.
            if (pawn_attacks_bb(~c, square_bb(sq)) & our_pawns)
                term(c, PAWN_STRUCT_START + W_PAWN_CONNECTED_MG, 1);
        }
    }
}

// -----------------------------------------------------------------------------
// Piece sweep: every knight, bishop, rook and queen of one side, once
// -----------------------------------------------------------------------------
// Each piece's attack set is computed here and nowhere else. From that one
// set, piece_attacks() derives everything that needs it:
//
// MOBILITY: each minor and major piece scores a weight per safe square it
//   can reach. "Safe" excludes squares occupied by our own pieces and squares
//   attacked by enemy pawns (which would let an enemy pawn capture anything
//   that lands there). Each piece kind has its own weight pair.
//
// KING-ZONE ATTACKERS (consumed by king_terms() of the OTHER side): whether
//   the piece's attacks reach the enemy king zone, counted per kind.
//
// ATTACK MAPS (consumed by king_terms() and threats()): the union of the
//   attack sets per kind.
//
// PIECE TROPISM: rewards having your pieces close to the enemy king -- a
//   positional pressure term complementary to king safety (king safety
//   penalizes the defender for attackers on the king zone; tropism rewards
//   the attacker for proximity). The Chebyshev distance to the enemy king is
//   bucketed into {1, 2, 3, 4-or-more}, and each (piece kind, bucket) pair
//   has its own tunable weight. Bucketing keeps the model linear in the
//   weights -- a hard requirement for the fit -- while letting the
//   distance->value relationship be non-linear: the fit can make a queen
//   adjacent to the king worth far more than one three squares out. The 4+
//   bucket lumps together every piece far enough to exert little pressure.
//
// Kind-specific terms follow in piece_sweep() itself: the knight and bishop
// outposts, the bishop pair, the rook's files and seventh rank. The queen has
// only the shared terms: its placement is handled by the queen PST, and its
// position-driven value is dominated by raw material anyway.
template <typename Recorder>
inline void EvalWalk<Recorder>::piece_attacks(Color us, int kind, Square sq,
                                              Bitboard att, Bitboard mob_area) {
    const Color them = ~us;
    atk_[us][kind] |= att;
    term(us, MOBILITY_SLOT[kind], popcount(att & mob_area));
    if (att & king_zone_[them])
        zone_hits_[us][kind]++;
    term(us, TROPISM_SLOT[kind]
             + tropism_bucket(chebyshev_distance(sq, king_sq_[them])) * 2, 1);
}

template <typename Recorder>
void EvalWalk<Recorder>::piece_sweep(Color us) {
    const Color    them      = ~us;
    const Bitboard our_pawns = pawns_[us];

    // Squares available for mobility: not occupied by own pieces and not
    // attacked by enemy pawns (unsafe squares are penalized implicitly by
    // excluding them from the mobility count).
    const Bitboard mob_area = ~board_.by_color[us] & ~pawn_atk_[them];

    // Relative rank of a square for `us`: 0 = own back rank, 7 = the last.
    auto rel_rank = [us](Square sq) {
        return (us == WHITE) ? rank_of(sq) : 7 - rank_of(sq);
    };

    // ----- KNIGHTS: shared terms + outposts -----
    Bitboard knights = board_.piece_bb(us, KNIGHT);
    while (knights) {
        const Square   sq  = pop_lsb(knights);
        const Bitboard att = knight_attack(sq);
        piece_attacks(us, KIND_KNIGHT, sq, att, mob_area);

        // Knight outpost: on relative ranks 4-6 (advanced enemy territory),
        // not attackable by any enemy pawn now or in the future, with a
        // graduated bonus depending on whether a friendly pawn supports
        // (defends) the square. Only enemy pawns on an adjacent file and
        // strictly ahead of the square could ever attack it.
        const int rr = rel_rank(sq);
        if (rr >= 3 && rr <= 5) {
            const Bitboard enemy_pawns_adj = pawns_[them] & adjacent_files_bb(file_of(sq));
            if (!(enemy_pawns_adj & forward_ranks_bb(sq, us))) {
                // The square is safe from pawn attack. Now check if a friendly
                // pawn supports it (defends it from capture by an enemy minor).
                //
                // Trick: the squares from which a friendly pawn would defend
                // `sq` are exactly the squares that an enemy pawn would attack
                // from `sq`. pawn_attack(~us, sq) gives those squares; AND with
                // our pawns tells whether any friendly pawn sits there.
                //
                // Example: white knight on e5. Friendly pawns defending e5 sit
                // on d4 and f4. Equivalently, a black pawn on e5 would attack
                // d4 and f4, so pawn_attack(BLACK, e5) returns {d4, f4}.
                if (our_pawns & pawn_attack(~us, sq))
                    term(us, KNIGHT_OUTPOST_START + W_KNIGHT_OUTPOST_SUPPORTED_MG, 1);
                else
                    term(us, KNIGHT_OUTPOST_START + W_KNIGHT_OUTPOST_REACHABLE_MG, 1);
            }
        }
    }

    // ----- BISHOPS: pair + shared terms + outposts -----
    Bitboard bishops = board_.piece_bb(us, BISHOP);

    // Bishop pair: one-shot bonus when both bishops are still on the board.
    // The two bishops together control both color complexes, which the sum
    // of two single-bishop evaluations does not capture.
    if (popcount(bishops) >= 2)
        term(us, BISHOP_PAIR_START + W_BISHOP_PAIR_MG, 1);

    while (bishops) {
        const Square   sq  = pop_lsb(bishops);
        const Bitboard att = bishop_attack(sq, occ_);
        piece_attacks(us, KIND_BISHOP, sq, att, mob_area);

        // Bishop outpost (POSITIONAL2 group): the knight outpost's geometry
        // -- relative ranks 4-6, no enemy pawn on an adjacent file ahead of
        // it -- with its own pair of tiers, larger when a friendly pawn
        // supports the square (same support trick as above).
        const int rr = rel_rank(sq);
        if (rr >= 3 && rr <= 5) {
            const Bitboard enemy_pawns_adj = pawns_[them] & adjacent_files_bb(file_of(sq));
            if (!(enemy_pawns_adj & forward_ranks_bb(sq, us))) {
                if (our_pawns & pawn_attack(~us, sq))
                    term(us, POSITIONAL2_START + W_POS2_BOUTPOST_SUPP_MG, 1);
                else
                    term(us, POSITIONAL2_START + W_POS2_BOUTPOST_REACH_MG, 1);
            }
        }
    }

    // ----- ROOKS: shared terms + files + 7th rank -----
    Bitboard rooks = board_.piece_bb(us, ROOK);
    while (rooks) {
        const Square   sq  = pop_lsb(rooks);
        const Bitboard att = rook_attack(sq, occ_);
        piece_attacks(us, KIND_ROOK, sq, att, mob_area);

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
        // Black.
        if (rel_rank(sq) == 6)
            term(us, ROOK_BONUSES_START + W_ROOK_ON_7TH_MG, 1);
    }

    // ----- QUEENS: shared terms only -----
    // The queen attacks along both diagonals and ranks/files, so its attack
    // set is the union of the bishop-style and rook-style sets.
    Bitboard queens = board_.piece_bb(us, QUEEN);
    while (queens) {
        const Square   sq  = pop_lsb(queens);
        const Bitboard att = bishop_attack(sq, occ_) | rook_attack(sq, occ_);
        piece_attacks(us, KIND_QUEEN, sq, att, mob_area);
    }
}

// -----------------------------------------------------------------------------
// King terms: one king's safety, from the maps of the piece sweep
// -----------------------------------------------------------------------------
// Three tunable groups score the king of side `us`; all are penalties or
// bonuses for `us`, added through term() like everything else.
//
// KING SAFETY (KING_SAFETY group). Penalizes a king that has enemy pieces
// threatening its zone -- the king's square plus the 8 adjacent squares (up
// to 9 squares in total, fewer on an edge or in a corner).
//
//   LINEAR, TUNABLE FORMULATION (Facon 1.6). Earlier versions used a
//   quadratic penalty, penalty = total_weight^2 * SCALE, where each attacking
//   piece type added a hand-set weight to total_weight. The quadratic
//   captured a real effect -- two or three coordinating attackers are far
//   more dangerous than one -- but it could not be fitted, because the
//   fitting process optimises a strictly linear model (a w^2 term has a
//   weight-dependent gradient the fit does not compute). Hand-setting those
//   constants is exactly what failed at this strength level previously.
//
//   The penalty is now a sum of linear terms, each with its own weight:
//
//     (a) Per-attacker-type weight: for every enemy piece that attacks the
//         king zone, add that piece type's weight (knight, bishop, rook,
//         queen).
//
//     (b) Attacker-count bucket: add one weight chosen by how many distinct
//         pieces attack the zone -- bucket 1, 2, 3, or 4-or-more. Each bucket
//         is selected by the count, so the fit can make three attackers
//         cost much more than three times one attacker, recovering the
//         non-linear "coordination" effect. Crucially the 4+ bucket is a hard
//         ceiling: there is no way to produce the unbounded penalties that
//         the old quadratic could (the 1.5 attempt generated thousands of cp
//         and lost rating). A count of 0 contributes nothing.
//
//   A queen is counted as a SINGLE attacker (one piece, one entry in the
//   count) whose extra danger is expressed by its large per-type weight in
//   (a). Both families are tapered (MG, EG): king safety is a middlegame
//   concern, and rather than an endgame early-return, the EG weights are free
//   to tune toward ~0 while the phase blend fades the term out.
//
//   The attackers were counted by the other side's piece sweep, from the same
//   attack sets that gave their mobility. The weights are stored negative (a
//   penalty), and term() credits them to `us`: a White king under attack
//   lowers White's score, a Black one raises White's.
//
// PAWN SHELTER / STORM (SHELTER_STORM group). Scores the pawns in front of
// the king. Two complementary phenomena:
//
//   SHELTER: friendly pawns shield the king. For each of the three files
//     around the king (king file + two adjacent), the friendly pawn NEAREST
//     the king is the shelter for that file; the closer it is, the safer.
//
//   STORM: enemy pawns advancing on the king are a threat. For the same
//     three files, the enemy pawn MOST ADVANCED toward our king leads the
//     storm; the closer it is, the more dangerous.
//
//   Distance is the rank gap between the relevant pawn and the king,
//   bucketed {1, 2, 3, 4+} -- the same linear-in-weights bucketing as
//   tropism, so the fit can give each ring its own value. The king's own
//   file is scored with its own weights; the two adjacent files share a
//   second set (the king file is the more critical, but distinguishing both
//   adjacent files separately would only add weights for little signal). A
//   file with NO friendly pawn maps SHELTER to the 4+ bucket (an open file in
//   front of the king is the worst shelter -- a pawn "infinitely far"). A
//   file with no enemy pawn contributes no STORM term. Files off the board
//   edge (king on the a- or h-file) are simply skipped. The gap is measured
//   in absolute ranks, so a pawn behind the king counts like one in front.
//
// OPEN FILES and SAFE CHECKS (KING_SAFETY_V2 group).
//
//   OPEN FILES: a fully-open file (no pawns) or a semi-open file (no
//     friendly pawns) running through the king's file or an adjacent file
//     lets enemy rooks/queens attack the king. Each of the three files is
//     classified open / semi-open / closed; closed scores nothing. The king's
//     file has its own weights, the two adjacent files share a set.
//
//   SAFE CHECKS: a square from which an enemy piece could give check WITHOUT
//     being captured -- a checking square the enemy actually attacks that
//     the defender does NOT cover. The defender's full attack map decides
//     safety. One penalty per checking piece type for which such a square
//     exists; a safe queen check is gravest.
//
// The three groups coexist and are independent: king safety counts piece
// attackers on the zone, shelter/storm is the pawn-structure component, and
// the open files and safe checks are the lines into the king.
template <typename Recorder>
void EvalWalk<Recorder>::king_terms(Color us) {
    const Color  them  = ~us;
    const Square ksq   = king_sq_[us];
    const int    kfile = file_of(ksq);
    const int    krank = rank_of(ksq);

    // ----- KING SAFETY: enemy pieces reaching our king zone -----
    const int* hits = zone_hits_[them];
    const int  total = hits[KIND_KNIGHT] + hits[KIND_BISHOP]
                     + hits[KIND_ROOK]   + hits[KIND_QUEEN];
    // No attackers: no penalty in either phase (also the common case).
    if (total > 0) {
        // (a) Per-attacker-type weights, one per attacking piece.
        for (int kind = 0; kind < NUM_KINDS; kind++)
            term(us, KS_ATTACKER_SLOT[kind], hits[kind]);
        // (b) Attacker-count bucket, a single one chosen by the total.
        term(us, KING_SAFETY_START + count_bucket_offset(total), 1);
    }

    // ----- SHELTER / STORM and OPEN FILES: the king's file and its two
    // neighbours -----
    for (int df = -1; df <= 1; df++) {
        const int f = kfile + df;
        if (f < 0 || f > 7) continue;             // off the board edge
        const bool     king_file = (df == 0);     // else an adjacent file
        const Bitboard file_mask = file_bb(f);

        // SHELTER: friendly pawn nearest the king on this file, measured by
        // the smallest rank gap. Taking the minimum |rank - krank| handles
        // both colours symmetrically. No friendly pawn -> SS_DIST_NONE ->
        // the 4+ bucket.
        Bitboard own_on_file = pawns_[us] & file_mask;
        int shelter_gap = SS_DIST_NONE;
        while (own_on_file) {
            const int gap = std::abs(rank_of(pop_lsb(own_on_file)) - krank);
            if (gap < shelter_gap) shelter_gap = gap;
        }
        term(us, SHELTER_STORM_START
                 + (king_file ? W_SS_SHELTER_KFILE_D1_MG : W_SS_SHELTER_AFILE_D1_MG)
                 + shelter_storm_bucket(shelter_gap) * 2, 1);

        // STORM: enemy pawn most advanced toward our king on this file, i.e.
        // the enemy pawn with the smallest rank gap to the king. No enemy
        // pawn on this file -> no storm term.
        Bitboard enemy_on_file = pawns_[them] & file_mask;
        int storm_gap = SS_DIST_NONE;
        while (enemy_on_file) {
            const int gap = std::abs(rank_of(pop_lsb(enemy_on_file)) - krank);
            if (gap < storm_gap) storm_gap = gap;
        }
        if (storm_gap != SS_DIST_NONE)
            term(us, SHELTER_STORM_START
                     + (king_file ? W_SS_STORM_KFILE_D1_MG : W_SS_STORM_AFILE_D1_MG)
                     + shelter_storm_bucket(storm_gap) * 2, 1);

        // OPEN FILES: no pawn at all -> open; enemy pawns only -> semi-open;
        // a friendly pawn on the file -> closed, no term.
        const bool no_friendly = !(pawns_[us]   & file_mask);
        const bool no_enemy    = !(pawns_[them] & file_mask);
        if (no_friendly && no_enemy)
            term(us, KING_SAFETY_V2_START
                     + (king_file ? W_KSV2_OPENFILE_KING_MG : W_KSV2_OPENFILE_ADJ_MG), 1);
        else if (no_friendly)
            term(us, KING_SAFETY_V2_START
                     + (king_file ? W_KSV2_SEMIFILE_KING_MG : W_KSV2_SEMIFILE_ADJ_MG), 1);
    }

    // ----- SAFE CHECKS: checking squares the enemy reaches and we do not
    // cover -----
    // A square is safe for the enemy when our side does not attack it (our
    // full attack map, pawns and king included) and no enemy piece already
    // stands on it (a piece cannot move onto its own side's piece). Empty
    // squares and squares holding one of our pieces both qualify: the enemy
    // piece can move there to give check.
    const Bitboard safe = ~all_atk_[us] & ~board_.all_pieces(them);

    // Checking-square templates from the king's square: where a piece of each
    // kind must stand to check this king. A queen checks from both the
    // bishop-style and the rook-style squares.
    const Bitboard knight_checks = knight_attack(ksq);
    const Bitboard bishop_checks = bishop_attack(ksq, occ_);
    const Bitboard rook_checks   = rook_attack(ksq, occ_);

    // A safe check of a kind exists when a checking square of that kind is
    // reachable by an enemy piece of that kind (its attack map from the
    // sweep) and safe.
    if (knight_checks & atk_[them][KIND_KNIGHT] & safe)
        term(us, SAFE_CHECK_SLOT[KIND_KNIGHT], 1);
    if (bishop_checks & atk_[them][KIND_BISHOP] & safe)
        term(us, SAFE_CHECK_SLOT[KIND_BISHOP], 1);
    if (rook_checks & atk_[them][KIND_ROOK] & safe)
        term(us, SAFE_CHECK_SLOT[KIND_ROOK], 1);
    if ((bishop_checks | rook_checks) & atk_[them][KIND_QUEEN] & safe)
        term(us, SAFE_CHECK_SLOT[KIND_QUEEN], 1);
}

// -----------------------------------------------------------------------------
// Threats (THREAT group)
// -----------------------------------------------------------------------------
// What is attacked, and by what. Broken down by attacker type and victim
// class rather than collapsed into one generic term, because the families
// mean different things: a pawn hitting a knight usually wins material or a
// tempo outright, a rook hitting a queen mostly gains time, and a piece that
// is attacked and undefended is a different problem from one merely attacked.
//
// Everything comes from the attack maps the piece sweep built; no attack set
// is computed here. (A standalone sweep for these maps was measured when the
// threats were introduced and cost about 10% NPS; reading the maps of the
// mobility sweep costs a fraction of that.)
template <typename Recorder>
void EvalWalk<Recorder>::threats() {
    // Per-colour victim sets, built once for both sides' turns below.
    Bitboard minors[2], majors[2], queens[2], loose[2];
    for (Color c : { WHITE, BLACK }) {
        queens[c] = board_.piece_bb(c, QUEEN);
        minors[c] = board_.piece_bb(c, KNIGHT) | board_.piece_bb(c, BISHOP);
        majors[c] = board_.piece_bb(c, ROOK)   | queens[c];
        // Material that can actually hang: no pawns (too cheap to matter as
        // a threat target here) and no king (an attacked king is check).
        loose[c]  = minors[c] | majors[c];
    }

    for (Color us : { WHITE, BLACK }) {
        const Color    them      = ~us;
        const Bitboard minor_atk = atk_[us][KIND_KNIGHT] | atk_[us][KIND_BISHOP];

        // Our pawns hitting an enemy minor, or an enemy major.
        term(us, THREAT_START + W_THREAT_PAWN_ON_MINOR_MG,
             popcount(pawn_atk_[us] & minors[them]));
        term(us, THREAT_START + W_THREAT_PAWN_ON_MAJOR_MG,
             popcount(pawn_atk_[us] & majors[them]));
        // Our minors hitting an enemy major; our rooks hitting an enemy queen.
        term(us, THREAT_START + W_THREAT_MINOR_ON_MAJOR_MG,
             popcount(minor_atk & majors[them]));
        term(us, THREAT_START + W_THREAT_ROOK_ON_QUEEN_MG,
             popcount(atk_[us][KIND_ROOK] & queens[them]));

        // Hanging: enemy minors and majors we attack and they do not defend.
        // Pawns and the king are out by construction of loose[] above.
        term(us, THREAT_START + W_THREAT_HANGING_MG,
             popcount(loose[them] & all_atk_[us] & ~all_atk_[them]));

        // Pawn pushes that would create a threat: advance one square to an
        // empty square no enemy pawn attacks, and count the enemy pieces the
        // pawn would attack from there.
        Bitboard pushes = (us == WHITE) ? shift_north(pawns_[us])
                                        : shift_south(pawns_[us]);
        pushes &= ~occ_;
        pushes &= ~pawn_atk_[them];
        term(us, THREAT_START + W_THREAT_PAWN_PUSH_MG,
             popcount(pawn_attacks_bb(us, pushes) & (minors[them] | majors[them])));
    }
}

// -----------------------------------------------------------------------------
// Tempo and passed-pawn refinements (POSITIONAL2 group)
// -----------------------------------------------------------------------------
// The positional batch of 1.6 was built up one feature at a time, each
// validated by self-play before the next was included. Its bishop outpost is
// computed in the piece sweep; the rest is here.
//
// TEMPO: a bonus for the side to move, the one term that captures who is on
// move. It is credited to the side to move rather than to a colour, so it
// carries the side-to-move sign through the White-minus-Black poles and
// survives the final sign-flip.
//
// PASSED-PAWN REFINEMENT: for each passed pawn,
//   - king proximity: the Chebyshev distance from each king to the pawn,
//     own king and enemy king summed separately (own near is good, enemy
//     near is bad; the fit weights it mostly to the endgame);
//   - blockade: an enemy piece on the stop square neutralizes the pawn, a
//     minor more effectively than a major (only the first match counts);
//   - free path: nothing of either colour on the squares ahead, up to and
//     including the promotion square;
//   - protection: the pawn is defended by a friendly pawn (the defender
//     squares are the ones an enemy pawn on the pawn's square would attack,
//     the same trick as the connected-pawn and outpost tests).
// All masks and fills, no per-square loops.
template <typename Recorder>
void EvalWalk<Recorder>::tempo_and_passers() {
    term(board_.side_to_move, POSITIONAL2_START + W_POS2_TEMPO_MG, 1);

    for (Color us : { WHITE, BLACK }) {
        const Color    them         = ~us;
        const Bitboard enemy_minors = board_.piece_bb(them, KNIGHT) | board_.piece_bb(them, BISHOP);
        const Bitboard enemy_majors = board_.piece_bb(them, ROOK)   | board_.piece_bb(them, QUEEN);

        Bitboard pawns = pawns_[us];
        while (pawns) {
            const Square psq = pop_lsb(pawns);
            if (!is_passed_pawn(psq, us, pawns_[them])) continue;

            term(us, POSITIONAL2_START + W_POS2_PASSER_OWN_KDIST_MG,
                 chebyshev_distance(king_sq_[us], psq));
            term(us, POSITIONAL2_START + W_POS2_PASSER_ENEMY_KDIST_MG,
                 chebyshev_distance(king_sq_[them], psq));

            // Front span: all squares ahead of the pawn up to (and including)
            // the promotion square.
            const Square   stop       = (us == WHITE) ? Square(psq + 8) : Square(psq - 8);
            const Bitboard stop_bb    = square_bb(stop);
            const Bitboard front_span = (us == WHITE) ? fill_north_bb(stop_bb)
                                                      : fill_south_bb(stop_bb);

            // Blockade: enemy piece directly on the stop square.
            if (stop_bb & enemy_minors)
                term(us, POSITIONAL2_START + W_POS2_PASSER_BLOCKED_MINOR_MG, 1);
            else if (stop_bb & enemy_majors)
                term(us, POSITIONAL2_START + W_POS2_PASSER_BLOCKED_MAJOR_MG, 1);
            // Free path: nothing (either colour) on the whole front span.
            if (!(front_span & occ_))
                term(us, POSITIONAL2_START + W_POS2_PASSER_FREE_PATH_MG, 1);
            // Protected: a friendly pawn defends the passer's square.
            if (pawn_attack(them, psq) & pawns_[us])
                term(us, POSITIONAL2_START + W_POS2_PASSER_PROTECTED_MG, 1);
        }
    }
}

// -----------------------------------------------------------------------------
// finish: one blend, material, mopup, endgame scale, side to move
// -----------------------------------------------------------------------------
template <typename Recorder>
Score EvalWalk<Recorder>::finish(int phase) {
    // The single tapered blend, plus the exact material term. This is the
    // same expression score_from_trace() and score_from_breakdown() apply,
    // so every path produces the same integer for every position. The only
    // integer division of the evaluation; it truncates toward zero.
    Score score = Score((mg_ * phase + eg_ * (256 - phase)) / 256) + material_;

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

    // Endgame scaling: shrink the score toward zero when the material
    // signature says the position cannot be converted. Multiplicative and
    // never zero, so the ordering between "keep the piece" and "lose it"
    // survives (see SCALE_* in eval.h). The strong side is read off the
    // sign of the score, the same way the mopup decision picks it.
    const int scale = endgame_scale(board_, (score > 0) ? WHITE : BLACK);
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
// structure taken from (and stored in) the caller's context. In the hot path
// -- millions of calls per second -- so every section works on bitboards,
// with no allocations and no virtual dispatch.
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
    trace.phase_mg         = 0;
    trace.additional_score = 0;
    trace.endgame_scale    = SCALE_NORMAL;

    TraceRecorder rec{ trace };
    EvalWalk<TraceRecorder> walk(board, rec);
    walk.run(nullptr);  // the score itself is not needed: the trace is the output
}

// score_from_trace: reconstructs the score evaluate() would produce, given a
// trace and a weight set. The weight set is parameterised so external tooling
// can plug in alternate weights (the whole point of tracing).
//
// Sums MG slots together, EG slots together, applies the phase blend, adds
// the additional_score, applies the recorded endgame scale, and finally flips
// sign for Black to match evaluate()'s side-to-move convention.
//
// Layout reminder: in every group, MG slots are at even local offsets and EG
// slots at odd local offsets. Because group base indices are all even (see
// WEIGHT_GROUPS in eval.h), absolute even indices are MG and absolute odd
// indices are EG. We rely on that here.
Score score_from_trace(const EvalTrace& trace,
                       const int*       weights,
                       Color            side_to_move) {
    int mg_total = 0;
    int eg_total = 0;
    for (int i = 0; i < NUM_WEIGHTS; i += 2) {
        mg_total += trace.coefficients[i + 0] * weights[i + 0];
        eg_total += trace.coefficients[i + 1] * weights[i + 1];
    }
    Score blended = Score((mg_total * trace.phase_mg
                         + eg_total * (256 - trace.phase_mg)) / 256);
    Score from_white = blended + trace.additional_score;
    if (trace.endgame_scale != SCALE_NORMAL)
        from_white = Score(from_white * trace.endgame_scale / SCALE_NORMAL);
    return (side_to_move == WHITE) ? from_white : -from_white;
}

// The "eval" breakdown: the walk with the per-group, per-side recorder.
// `out` is reset to all zeros first (mopup 0, status APPLIED, material and
// poles 0) so the recorder can simply add; the walk then sets the phase, the
// mopup decision and the scale factor.
void breakdown_evaluate(const Board& board, EvalBreakdown& out) {
    out = EvalBreakdown{};
    BreakdownRecorder rec{ out };
    EvalWalk<BreakdownRecorder> walk(board, rec);
    walk.run(nullptr);  // the printout recomputes the total from `out`
}

// score_from_breakdown: the total a breakdown adds up to, by evaluate()'s
// own expression -- the White-minus-Black group poles summed and blended
// once, plus the exact material and mopup terms, then the endgame scale and
// the side-to-move sign. Computed from the recorded values only, so the
// "eval" command's check compares two independent numbers: this one, and
// evaluate() through the pawn cache.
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
                     + b.mopup;
    if (b.endgame_scale != SCALE_NORMAL)
        from_white = Score(from_white * b.endgame_scale / SCALE_NORMAL);
    return (side_to_move == WHITE) ? from_white : -from_white;
}
