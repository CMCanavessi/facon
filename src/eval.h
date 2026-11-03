// =============================================================================
// Last modified: 2026-10-07 14:05
// eval.h -- Position evaluation
//
// Returns a score in centipawns (100 = one pawn advantage) from the
// perspective of the side to move. Positive = good for the mover.
//
// Facon 1.0 -- Oxido
//   - Material count
//   - Piece-square tables (PST): bonus/penalty per piece per square
//
// Facon 1.1 -- Herrumbre
//   - King safety: penalty for enemy pieces attacking the king zone
//
// Facon 1.2 -- Rojo Vivo
//   - Mopup evaluation: in pawnless endings with a decisive material
//     advantage, reward pushing the losing king toward a corner and
//     closing the distance between kings. Without this the engine can
//     hold a winning advantage but fail to convert -- wandering without
//     a plan. Applied only when no pawns remain and the material
//     advantage exceeds MOPUP_THRESHOLD.
//
// Facon 1.3 -- Yunque
//   - Pawn structure: isolated, doubled, backward, passed, connected pawns.
//     All terms computed via bitboard operations. Constants below.
//   - Insufficient material guard: mopup_eval() now returns 0 for K+B vs K
//     and K+N vs K (theoretical draws). Without this, K+B (330cp) exceeded
//     the MOPUP_THRESHOLD (300cp) and activated corner-chasing in drawn
//     endings.
//
// Facon 1.4 -- Hoja
//   - Positional evaluation: mobility, open/semi-open files, rook on 7th,
//     bishop pair, knight outposts. All computed in positional_eval() via
//     bitboard operations, called once per evaluate().
//
// Facon 1.5 -- Espiga
//   - evaluate_verbose(): debug helper that prints a per-component breakdown
//     of evaluate() to stdout. Used by the UCI "eval" command. Not in the
//     search hot path -- runs once per command invocation.
//   - Knight outpost refactor: replaced the single KNIGHT_OUTPOST constant
//     (flat 20cp) with two graduated bonuses:
//       KNIGHT_OUTPOST_REACHABLE (10cp): square is safe from pawn attack
//         but not defended by a friendly pawn.
//       KNIGHT_OUTPOST_SUPPORTED (25cp): square is safe AND supported by
//         a friendly pawn (firmly anchored).
//     The previous flat bonus did not distinguish the two cases.
//
// Facon 1.6 -- Temple
//   - Piece-square tables refactored to fully tapered form. All non-king
//     PSTs (pawn, knight, bishop, rook, queen) are now split into separate
//     middlegame (MG) and endgame (EG) tables interpolated by game_phase,
//     matching the shape already used by the king PST. Initial values for
//     each MG/EG pair are identical to the previous monolithic table, so
//     behavior is mathematically preserved. The structural change opens
//     these terms for later positional refinement.
//   - Comment audit pass: comments across this file (and its companion
//     eval.cpp) revised for completeness and didactic clarity. Material
//     values now reference the Kaufman convention they follow; positional
//     constants explain their expected ranges; PSTs document the chess
//     intuition behind each table's shape. Non-ASCII punctuation removed
//     for portability. No functional changes.
//   - Pawn structure refactored to tapered form. The five named constants
//     (PAWN_ISOLATED, PAWN_DOUBLED, PAWN_BACKWARD, PAWN_CONNECTED, and the
//     per-rank PASSED_BONUS table in eval.cpp) are now each split into MG
//     and EG variants. The pawn_structure() function accumulates two running
//     totals (one for each phase) and blends them at the end via the same
//     game_phase weight used by the PSTs. Initial values: every MG equals
//     its corresponding EG, so behavior is preserved exactly. Future tuning
//     will pull them apart -- typically EG values for passed pawns and
//     connected pawns rise relative to MG, while doubled-pawn penalties
//     soften in the endgame.
//   - Positional evaluation refactored to tapered form. The ten positional
//     constants (mobility per piece type, rook open/semi-open file and 7th
//     rank, bishop pair, knight outposts) are each split into MG and EG
//     variants. positional_eval() now takes phase_mg, accumulates running
//     mg/eg totals across all terms and both sides, and blends them with a
//     single integer division at the end (same "blend-of-difference"
//     convention used for pawn structure). Initial values: every MG equals
//     its corresponding EG, so behavior is preserved exactly. With this
//     change the full eval (PSTs, pawn structure, positional terms) is
//     uniformly tapered -- king safety remains the single exception, and
//     is handled separately for reasons documented in eval.cpp.
//   - Material + PST loop refactored to "blend-of-totals" (Option B). The
//     main loop in evaluate() now accumulates two running scores -- mg_score
//     and eg_score -- by summing material (which is phase-independent) and
//     the raw MG / EG entries of each piece's PST (read separately via
//     pst_mg_value() / pst_eg_value()), then blends them once at the end.
//     Previously the loop blended each piece individually via pst_value()
//     and summed the results, which mixed Option A (per-piece blend) with
//     the Option B blends used by pawn_structure() and positional_eval().
//     Unifying everything on Option B leaves the entire eval -- material,
//     PSTs, pawn structure, positional terms -- with a single phase blend
//     and a single integer division per evaluation, which is the shape
//     evaluation-tuning tooling expects to consume.
//     Bench signature changes by a small amount: the king PST has MG != EG
//     entries (the table inverts between phases by design, since the king
//     wants the corner in the middlegame and the centre in the endgame),
//     so reordering its blend changes integer truncation by up to ~1 cp
//     per position. Non-king PSTs all have MG == EG in 1.6's initial
//     state, so they contribute zero to the signature change. The signature
//     shift is expected and is documented per release rule 3.4.
//   - Tunable weights centralized into a single mutable array. All weights
//     that the planned tuning workflow will adjust -- pawn structure
//     constants, passed-pawn bonuses by rank, mobility per piece type, rook
//     placement bonuses, the bishop pair bonus, knight outposts, and every
//     entry of every piece-square table (MG and EG) -- now live in
//     `int eval_weights[NUM_WEIGHTS]` in eval.cpp, accessed through a set
//     of group-base offsets declared as an enum in this header. The
//     individual named constants (PAWN_ISOLATED_MG, MOBILITY_KNIGHT_MG,
//     etc.) and the per-piece PST arrays (PST_PAWN_MG[64] etc.) no longer
//     exist; their values now live as initial entries of `eval_weights[]`.
//     Material values, mopup constants, king-safety constants, and the
//     game-phase tables remain as constexpr / static data because none of
//     them are tuned (mopup and king safety are out of the tuning scope by
//     design; material values are stable enough not to need tuning at this
//     strength). Bench signature is preserved bit-for-bit -- this is a pure
//     storage refactor, the arithmetic of evaluate() is unchanged.
//   - Eval trace mode added. trace_evaluate() and the EvalTrace struct
//     produce, for a given position, the vector of per-weight coefficients
//     (white_count - black_count for each entry in eval_weights[]) plus the
//     "additional score" for terms that lie outside the tunable array
//     (material and mopup; king safety lived here too until it became a
//     tunable group later in the 1.6 cycle). The contract is:
//
//         evaluate(board) ==
//             dot(trace.coefficients, eval_weights) + trace.additional_score
//
//     which in 1.6 held to within 3 cp of blend rounding (evaluate()
//     applied the tapered blend in four places, the reconstruction in one;
//     integer division does not distribute over addition).
//     trace_evaluate() is a parallel implementation of
//     evaluate() that counts feature occurrences instead of multiplying
//     them by weights. It is exposed through the UCI "trace" command
//     (operates on the current position, takes no arguments) for
//     inspection. Not used in the search hot path -- adds no cost to
//     normal play. The function exists so that external evaluation tooling
//     that consumes per-position coefficient vectors can verify, position
//     by position, that its own extraction matches the engine's evaluation.
//   - Weight-group offsets converted from `enum` to `constexpr int`. The
//     group-base offsets (PAWN_STRUCT_START etc.) and per-group offsets
//     (W_PAWN_ISOLATED_MG etc.) used to be scoped enums. Because they are
//     summed together in index arithmetic (GROUP_START + offset), and they
//     were different enum types, C++20 flagged the additions as deprecated
//     (-Wdeprecated-enum-enum-conversion). Plain integer constants remove
//     the warning and generate identical code. No behavioural change; bench
//     signature is preserved bit-for-bit.
//   - SHELTER_STORM group added (32 slots at offset 868): pawn shelter (the
//     friendly pawns sheltering each king, by distance bucket) and pawn storm
//     (enemy pawns advancing on the king's files). Tapered and tunable; see
//     the W_SS_* offsets below.
//   - KING_SAFETY_V2 group added (16 slots at offset 900): open/semi-open
//     files toward each king (king's file weighted apart from the adjacent
//     files) and safe checks (squares an enemy can check from without being
//     captured, per piece type). Tapered and tunable; see the W_KSV2_* offsets.
//   - POSITIONAL2 group added (offset 916): tempo (side-to-move bonus), bishop
//     outpost (reachable and pawn-supported tiers) and passed-pawn refinement
//     (king proximity, blockade by an enemy minor/major, free path, and pawn
//     protection). Each feature was added and validated individually. Tapered
//     and tunable; see the W_POS2_* offsets below.
//
// Facon 1.7 -- Filo
//   - evaluate() unified to a single tapered blend mirroring the EvalTrace
//     decomposition (see eval.cpp). The evaluate() == score_from_trace()
//     contract documented below now holds bit-for-bit as written; in 1.6 it
//     held to within 3 cp of blend rounding because evaluate() blended in
//     four places while the reconstruction blends once.
//   - Comment corrections in the 1.6 notes above: additional_score holds
//     material and mopup (king safety left it during the 1.6 cycle), and
//     the trace command operates on the current position and takes no FEN.
//   - Weight-layout map corrected for the shelter/storm block: 2 file
//     categories (king file / adjacent share one set), not 3 files -- the
//     geometry scans three files but the weights collapse them into two
//     categories, giving the 32 slots the offsets always declared.
//   - Threat group added to eval_weights[] (THREAT_START, 12 slots): pawn
//     attacks on minors and majors, minor attacks on majors, rook attacks
//     on the queen, hanging enemy pieces, and threatening pawn pushes.
//
// Facon 1.8 -- Cabo
//   - evaluate() takes an EvalContext: the state the evaluation keeps from
//     one call to the next -- the pawn-structure cache, which used to be a
//     static table inside eval.cpp. The caller owns the context (the
//     search holds one, the UCI layer another for its debug commands), so
//     no two threads ever share a cache: every thread that evaluates brings
//     its own context.
//   - The pawn cache keeps its two poles as int32 instead of int16. The
//     entry was already 16 bytes (its 8-byte key aligns it to 8), so the
//     wider fields cost no memory, and the range question disappears for
//     any weight set: a static_assert pins the size.
//   - WEIGHT_GROUPS: one table that describes every group of eval_weights[]
//     (name, first slot, size, the piece of a piece-square table, a label),
//     checked at compile time to tile the array exactly. The "eval" rows,
//     the "trace" labels and the calibration tool's output all read it; the
//     tool used to carry two hand-written copies of the layout.
//   - EvalBreakdown, breakdown_evaluate() and score_from_breakdown() replace
//     evaluate_verbose(). The "eval" command is printed by the UCI layer from
//     a per-group, per-side record of the same walk evaluate() runs, so its
//     total can no longer leave out a term, and it reports the endgame scale.
//   - trace_evaluate() never touches a cache any more, so it is safe to call
//     from several threads at once without any special build setting.
//   - Comment corrections: the layout has 946 slots (the THREAT group was
//     missing from the old map, now replaced by the table); additional_score
//     holds material and mopup, exact and unblended; king safety is in
//     eval_weights[] (the "not in the array" list still named its 1.5
//     constants); stale names of helpers and offsets brought up to date.
//   - PST_START_OF moved here from eval.cpp, next to a new function,
//     pst_slot(): the one place that maps a piece on a square to its
//     piece-square slot. The board needs it too: Board keeps each side's
//     material and piece-square sums current as pieces move (Board::psq,
//     board.h), and evaluate() reads those sums instead of visiting every
//     piece. The sums are right only for the eval_weights[] values they
//     were added up with; the note at the declaration of eval_weights[]
//     below says why that always holds.
// =============================================================================

#pragma once

#include "types.h"
#include "board.h"
#include <cstdint>   // uint64_t, int32_t in PawnCacheEntry

// =============================================================================
// MATERIAL VALUES (in centipawns)
// =============================================================================
// One pawn = 100 cp. The other values follow the well-known Kaufman scale
// (Larry Kaufman's empirical study of grandmaster games), which is also the
// starting point most modern engines use before tuning:
//
//   Pawn   = 100 cp  (reference unit, by definition)
//   Knight = 320 cp  (slightly less than a bishop in most positions)
//   Bishop = 330 cp  (slight edge over knight; the bishop pair adds more
//                     on top via the BISHOP_PAIR weights)
//   Rook   = 500 cp  (a rook is worth about 5 pawns)
//   Queen  = 900 cp  (close to two rooks but more flexible)
//   King   = 0 cp    (cannot be captured in legal play, so material value
//                     is meaningless; only its PST contribution matters)

constexpr Score PAWN_VALUE   = 100;
constexpr Score KNIGHT_VALUE = 320;
constexpr Score BISHOP_VALUE = 330;
constexpr Score ROOK_VALUE   = 500;
constexpr Score QUEEN_VALUE  = 900;
constexpr Score KING_VALUE   = 0;    // King has no material value (never captured)

// Array indexed by PieceType for convenient lookup.
// Size is 7: NO_PIECE_TYPE at index 0, then PAWN..KING at indices 1..6.
// (See types.h for the PieceType enum definition.)
constexpr Score PIECE_VALUE[7] = {
    0,             // NO_PIECE_TYPE (index 0, never queried in practice)
    PAWN_VALUE,    // index 1
    KNIGHT_VALUE,  // index 2
    BISHOP_VALUE,  // index 3
    ROOK_VALUE,    // index 4
    QUEEN_VALUE,   // index 5
    KING_VALUE     // index 6
};

// =============================================================================
// TUNABLE EVALUATION WEIGHTS
// =============================================================================
// All weights that the tuning workflow adjusts live in a single mutable array
// `eval_weights[NUM_WEIGHTS]` (defined in eval.cpp). The array is split into
// named groups; the constants below store the base index of each group. To
// read a specific weight, callers compute the absolute index as
// `GROUP_START + offset_within_group`.
//
// Why a flat array instead of named constants. The offline weight-fitting
// process consumes weights as a single contiguous vector that it can modify
// in place at each iteration. Mapping every named constant to a slot of one
// shared array is what makes that loop possible. The cost of this design is
// that reading a weight is slightly more verbose at the call site
// ("eval_weights[MOBILITY_START + W_MOBILITY_KNIGHT_MG]" instead of
// "MOBILITY_KNIGHT_MG"); the gain is that the engine and the fitting process
// agree on exactly one source of truth for every value.
//
// Why offsets rather than one name per individual weight. The scalar groups
// do name every slot (W_PAWN_ISOLATED_MG, W_KS_COUNT_1_EG, ...), but the six
// piece-square tables hold 768 slots between them, which are indexed by
// square instead. The fitting process's data structures are naturally
// grouped too, so matching the engine's layout to that grouping keeps the
// mapping between engine and fitting process trivial.
//
// Every group stores (MG, EG) pairs: the middlegame weight at an even slot,
// the endgame weight right after it. All group bases are even, so even
// absolute indices are MG and odd ones EG; score_from_trace() relies on it.
//
// What is NOT in eval_weights:
//   - PIECE_VALUE[] (material values): stable enough not to need tuning at
//     this strength level; kept as constexpr above. The fitted material
//     deltas are folded into the piece-square tables instead.
//   - MOPUP_*: mopup is out of the tuning scope by design (it is a tactical
//     guidance term for already-decided endings, not a positional weight).
//   - SCALE_*: the endgame scale factors encode which material signatures
//     can be converted -- structural knowledge, not weights.
//   - PHASE_VALUE[] and TOTAL_PHASE (eval.cpp): tapering machinery, not
//     weights.
//
// The layout -- where each group starts, how many slots it has and what it
// holds -- is written once, in the WEIGHT_GROUPS table further down, and
// checked against these constants at compile time. The comments on each
// group's offsets below explain what its slots mean.

// Group base offsets into eval_weights[]. These were an `enum` until 1.6;
// they are now plain `constexpr int` constants because they participate in
// integer arithmetic (GROUP_START + offset) together with the per-group
// offset constants below. Mixing two different enum types in one arithmetic
// expression is deprecated in C++20 (-Wdeprecated-enum-enum-conversion);
// plain integer constants avoid that entirely while producing identical code.
constexpr int PAWN_STRUCT_START    =   0;
constexpr int PASSED_BONUS_START   =  16;
constexpr int MOBILITY_START       =  32;
constexpr int ROOK_BONUSES_START   =  40;
constexpr int BISHOP_PAIR_START    =  46;
constexpr int KNIGHT_OUTPOST_START =  48;
constexpr int PST_PAWN_START       =  52;
constexpr int PST_KNIGHT_START     = 180;
constexpr int PST_BISHOP_START     = 308;
constexpr int PST_ROOK_START       = 436;
constexpr int PST_QUEEN_START      = 564;
constexpr int PST_KING_START       = 692;
// King-safety group, appended after the PSTs so every pre-existing offset is
// unchanged (the 820 weights below KING_SAFETY_START keep their positions;
// only 16 new slots are added at the end). See the W_KS_* offsets below and
// the king-safety section of the evaluation walk in eval.cpp for what each
// slot means.
constexpr int KING_SAFETY_START    = 820;
// Piece-tropism group, appended after king safety (again, no pre-existing
// offset moves). 4 piece types * 4 distance buckets * 2 phases = 32 slots.
// See the W_TROP_* offsets below and the piece sweep of the evaluation walk.
constexpr int TROPISM_START        = 836;
// Pawn shelter/storm group, appended after tropism (no pre-existing offset
// moves). 2 file categories (king file, adjacent file) * 4 distance buckets
// * 2 phenomena (own-pawn shelter, enemy-pawn storm) * 2 phases = 32 slots.
// See the W_SS_* offsets below and the king section of the evaluation walk.
constexpr int SHELTER_STORM_START  = 868;
// King-safety v2 group, appended after shelter/storm. Two new families folded
// into king safety: open/semi-open files toward the king (4 weights) and safe
// checks by piece type (4 weights). 8 logical terms * 2 phases = 16 slots.
// See the W_KSV2_* offsets below and the king section of the evaluation walk.
constexpr int KING_SAFETY_V2_START = 900;
// Positional batch (1.6), appended at the end to avoid renumbering earlier
// offsets. Features are added one at a time (or in small thematic groups),
// each validated by self-play before inclusion; only gainers stay. Currently:
// tempo (1 pair) + bishop outpost (2 pairs) + passed-pawn refinement
// (king proximity own/enemy, blockade minor/major, free path, protected; 6 pairs).
constexpr int POSITIONAL2_START    = 916;
// Threat group (1.7), appended at the end so no pre-existing offset moves.
// Six threat families, each tapered: pawn attacks on a minor and on a major,
// minor attacks on a major, rook attacks on the queen, enemy pieces attacked
// and undefended, and safe pawn pushes that would create a threat.
// 6 terms * 2 phases = 12 slots. See the W_THREAT_* offsets below and the
// threat section of the evaluation walk in eval.cpp.
constexpr int THREAT_START         = 934;
constexpr int NUM_WEIGHTS          = 946;

// Offsets within the PAWN_STRUCT group.
// Use as: eval_weights[PAWN_STRUCT_START + W_PAWN_ISOLATED_MG], etc.
constexpr int W_PAWN_ISOLATED_MG  = 0;
constexpr int W_PAWN_ISOLATED_EG  = 1;
constexpr int W_PAWN_DOUBLED_MG   = 2;
constexpr int W_PAWN_DOUBLED_EG   = 3;
constexpr int W_PAWN_BACKWARD_MG  = 4;
constexpr int W_PAWN_BACKWARD_EG  = 5;
constexpr int W_PAWN_CONNECTED_MG = 6;
constexpr int W_PAWN_CONNECTED_EG = 7;
// slots 8..15 reserved (alignment to 16 / future expansion)

// Offsets within the MOBILITY group.
// Use as: eval_weights[MOBILITY_START + W_MOBILITY_KNIGHT_MG], etc.
constexpr int W_MOBILITY_KNIGHT_MG = 0;
constexpr int W_MOBILITY_KNIGHT_EG = 1;
constexpr int W_MOBILITY_BISHOP_MG = 2;
constexpr int W_MOBILITY_BISHOP_EG = 3;
constexpr int W_MOBILITY_ROOK_MG   = 4;
constexpr int W_MOBILITY_ROOK_EG   = 5;
constexpr int W_MOBILITY_QUEEN_MG  = 6;
constexpr int W_MOBILITY_QUEEN_EG  = 7;

// Offsets within the ROOK_BONUSES group.
constexpr int W_ROOK_OPEN_FILE_MG      = 0;
constexpr int W_ROOK_OPEN_FILE_EG      = 1;
constexpr int W_ROOK_SEMI_OPEN_FILE_MG = 2;
constexpr int W_ROOK_SEMI_OPEN_FILE_EG = 3;
constexpr int W_ROOK_ON_7TH_MG         = 4;
constexpr int W_ROOK_ON_7TH_EG         = 5;

// Offsets within the BISHOP_PAIR group.
constexpr int W_BISHOP_PAIR_MG = 0;
constexpr int W_BISHOP_PAIR_EG = 1;

// Offsets within the KNIGHT_OUTPOST group.
constexpr int W_KNIGHT_OUTPOST_REACHABLE_MG = 0;
constexpr int W_KNIGHT_OUTPOST_REACHABLE_EG = 1;
constexpr int W_KNIGHT_OUTPOST_SUPPORTED_MG = 2;
constexpr int W_KNIGHT_OUTPOST_SUPPORTED_EG = 3;

// Offsets within the KING_SAFETY group.
// Use as: eval_weights[KING_SAFETY_START + W_KS_ATTACKER_KNIGHT_MG], etc.
//
// King safety is expressed as a SUM OF LINEAR TERMS so it can be fitted from game data
// (the fitting process optimises a strictly linear model; a quadratic penalty cannot be
// fit directly). Two complementary families of terms:
//
//   (a) Per-attacker-type weight: one weight per enemy piece type that
//       attacks the defender's king zone. Replaces the old hand-set
//       KING_ATTACK_WEIGHT[] table.
//
//   (b) Attacker-count buckets: one weight per distinct count of attacking
//       pieces (1, 2, 3, 4-or-more). Each bucket is a binary feature
//       ("exactly N attackers present" -> 1), which keeps the model linear
//       while letting the fit make three attackers cost far more than three
//       times one attacker. This recovers the non-linearity the old quadratic
//       captured, but with a structural ceiling (the 4+ bucket) instead of an
//       unbounded square -- so the runaway penalties that sank the 1.5
//       attempt (thousands of cp) cannot occur by construction.
//
// The total king-safety contribution for one king is therefore:
//   sum over attacking pieces of attacker_weight[piece_type]
//   + count_bucket_weight[min(num_attackers, 4)]      (only when >= 1)
//
// All weights are tapered (MG, EG). King safety naturally matters in the
// middlegame and fades in the endgame; rather than hard-coding that with an
// early return, the EG weights are simply free to tune toward ~0, and the
// phase blend in score_from_trace / evaluate handles the fade.
constexpr int W_KS_ATTACKER_KNIGHT_MG = 0;
constexpr int W_KS_ATTACKER_KNIGHT_EG = 1;
constexpr int W_KS_ATTACKER_BISHOP_MG = 2;
constexpr int W_KS_ATTACKER_BISHOP_EG = 3;
constexpr int W_KS_ATTACKER_ROOK_MG   = 4;
constexpr int W_KS_ATTACKER_ROOK_EG   = 5;
constexpr int W_KS_ATTACKER_QUEEN_MG  = 6;
constexpr int W_KS_ATTACKER_QUEEN_EG  = 7;
// Attacker-count buckets. Index by min(num_attackers, 4); a count of 0 has no
// slot (no attackers -> no king-safety penalty), so bucket 1 is the first.
constexpr int W_KS_COUNT_1_MG     =  8;
constexpr int W_KS_COUNT_1_EG     =  9;
constexpr int W_KS_COUNT_2_MG     = 10;
constexpr int W_KS_COUNT_2_EG     = 11;
constexpr int W_KS_COUNT_3_MG     = 12;
constexpr int W_KS_COUNT_3_EG     = 13;
constexpr int W_KS_COUNT_4PLUS_MG = 14;
constexpr int W_KS_COUNT_4PLUS_EG = 15;

// Offsets within the TROPISM group.
// Use as: eval_weights[TROPISM_START + W_TROP_KNIGHT_D1_MG], etc.
//
// Piece tropism rewards having your pieces close to the enemy king. For each
// of your knights, bishops, rooks and queens, the Chebyshev distance to the
// enemy king is bucketed into {1, 2, 3, 4-or-more}, and that (piece, bucket)
// weight is added. Bucketing (rather than a single linear distance term) lets
// the fit assign an independent value to each ring around the king, so the
// distance->value relationship can be non-linear (e.g. a knight adjacent to
// the king worth far more than one three squares away). Distance 4+ shares one
// bucket -- a piece that far rarely exerts king pressure.
//
// Layout: per piece type, four (MG, EG) bucket pairs in ascending distance.
// All tapered; the fit is free to push the EG side toward 0 if king pressure
// is mainly a middlegame concern, with the phase blend handling the fade.
constexpr int W_TROP_KNIGHT_D1_MG = 0;
constexpr int W_TROP_KNIGHT_D1_EG = 1;
constexpr int W_TROP_KNIGHT_D2_MG = 2;
constexpr int W_TROP_KNIGHT_D2_EG = 3;
constexpr int W_TROP_KNIGHT_D3_MG = 4;
constexpr int W_TROP_KNIGHT_D3_EG = 5;
constexpr int W_TROP_KNIGHT_D4_MG = 6;   // distance 4 or more
constexpr int W_TROP_KNIGHT_D4_EG = 7;
constexpr int W_TROP_BISHOP_D1_MG = 8;
constexpr int W_TROP_BISHOP_D1_EG = 9;
constexpr int W_TROP_BISHOP_D2_MG = 10;
constexpr int W_TROP_BISHOP_D2_EG = 11;
constexpr int W_TROP_BISHOP_D3_MG = 12;
constexpr int W_TROP_BISHOP_D3_EG = 13;
constexpr int W_TROP_BISHOP_D4_MG = 14;
constexpr int W_TROP_BISHOP_D4_EG = 15;
constexpr int W_TROP_ROOK_D1_MG   = 16;
constexpr int W_TROP_ROOK_D1_EG   = 17;
constexpr int W_TROP_ROOK_D2_MG   = 18;
constexpr int W_TROP_ROOK_D2_EG   = 19;
constexpr int W_TROP_ROOK_D3_MG   = 20;
constexpr int W_TROP_ROOK_D3_EG   = 21;
constexpr int W_TROP_ROOK_D4_MG   = 22;
constexpr int W_TROP_ROOK_D4_EG   = 23;
constexpr int W_TROP_QUEEN_D1_MG  = 24;
constexpr int W_TROP_QUEEN_D1_EG  = 25;
constexpr int W_TROP_QUEEN_D2_MG  = 26;
constexpr int W_TROP_QUEEN_D2_EG  = 27;
constexpr int W_TROP_QUEEN_D3_MG  = 28;
constexpr int W_TROP_QUEEN_D3_EG  = 29;
constexpr int W_TROP_QUEEN_D4_MG  = 30;
constexpr int W_TROP_QUEEN_D4_EG  = 31;

// Offsets within the SHELTER_STORM group.
// Use as: eval_weights[SHELTER_STORM_START + W_SS_SHELTER_KFILE_D1_MG], etc.
//
// Pawn shelter/storm scores the pawns in front of each king. Two phenomena,
// kept as separate tunable families:
//
//   SHELTER (own pawns): for each of the three files around the king (the
//     king's own file and the two adjacent files), the friendly pawn nearest
//     the king shelters it. The nearer that pawn, the better the shelter.
//     Distance is the rank gap between the pawn and the king, bucketed into
//     {1, 2, 3, 4+}. A file with NO friendly pawn maps to the 4+ bucket -- an
//     open file in front of the king is the worst shelter, modelled as a pawn
//     infinitely far away (no extra "missing" slot needed).
//
//   STORM (enemy pawns): for the same three files, the enemy pawn most
//     advanced toward our king leads the storm. The nearer that pawn, the
//     greater the threat. Same {1, 2, 3, 4+} distance buckets. A file with no
//     enemy pawn contributes nothing (no storm on that file).
//
// File category: the king's own file is more critical than the adjacent
// files, so it has its own weights; the two adjacent files share one set.
// That gives 2 categories x 4 buckets x 2 phenomena = 16 logical terms, each
// a (MG, EG) pair = 32 slots.
//
// All tapered. Both kings are scored; evaluate() adds White's contribution
// and subtracts Black's, folding the raw MG/EG into the single end blend, so
// evaluate() and score_from_trace() stay bit-identical. The king section of
// the evaluation walk in eval.cpp computes the term once, for evaluate(), the
// trace and the breakdown alike.
//
// Layout: SHELTER first (king-file buckets, then adjacent-file buckets), then
// STORM (same order).
constexpr int W_SS_SHELTER_KFILE_D1_MG = 0;
constexpr int W_SS_SHELTER_KFILE_D1_EG = 1;
constexpr int W_SS_SHELTER_KFILE_D2_MG = 2;
constexpr int W_SS_SHELTER_KFILE_D2_EG = 3;
constexpr int W_SS_SHELTER_KFILE_D3_MG = 4;
constexpr int W_SS_SHELTER_KFILE_D3_EG = 5;
constexpr int W_SS_SHELTER_KFILE_D4_MG = 6;   // distance 4+ or no friendly pawn
constexpr int W_SS_SHELTER_KFILE_D4_EG = 7;
constexpr int W_SS_SHELTER_AFILE_D1_MG = 8;
constexpr int W_SS_SHELTER_AFILE_D1_EG = 9;
constexpr int W_SS_SHELTER_AFILE_D2_MG = 10;
constexpr int W_SS_SHELTER_AFILE_D2_EG = 11;
constexpr int W_SS_SHELTER_AFILE_D3_MG = 12;
constexpr int W_SS_SHELTER_AFILE_D3_EG = 13;
constexpr int W_SS_SHELTER_AFILE_D4_MG = 14;  // distance 4+ or no friendly pawn
constexpr int W_SS_SHELTER_AFILE_D4_EG = 15;
constexpr int W_SS_STORM_KFILE_D1_MG   = 16;
constexpr int W_SS_STORM_KFILE_D1_EG   = 17;
constexpr int W_SS_STORM_KFILE_D2_MG   = 18;
constexpr int W_SS_STORM_KFILE_D2_EG   = 19;
constexpr int W_SS_STORM_KFILE_D3_MG   = 20;
constexpr int W_SS_STORM_KFILE_D3_EG   = 21;
constexpr int W_SS_STORM_KFILE_D4_MG   = 22;  // distance 4+ (no enemy pawn = no term)
constexpr int W_SS_STORM_KFILE_D4_EG   = 23;
constexpr int W_SS_STORM_AFILE_D1_MG   = 24;
constexpr int W_SS_STORM_AFILE_D1_EG   = 25;
constexpr int W_SS_STORM_AFILE_D2_MG   = 26;
constexpr int W_SS_STORM_AFILE_D2_EG   = 27;
constexpr int W_SS_STORM_AFILE_D3_MG   = 28;
constexpr int W_SS_STORM_AFILE_D3_EG   = 29;
constexpr int W_SS_STORM_AFILE_D4_MG   = 30;  // distance 4+ (no enemy pawn = no term)
constexpr int W_SS_STORM_AFILE_D4_EG   = 31;

// Offsets within the KING_SAFETY_V2 group.
// Use as: eval_weights[KING_SAFETY_V2_START + W_KSV2_OPENFILE_KING_MG], etc.
//
// Two families fold into king safety here, both scored per king and tapered:
//
//   OPEN FILES toward the king: a file with no pawns at all (fully open) or no
//     friendly pawns (semi-open) lets enemy rooks/queens bear down on the king.
//     For the king's file and the two adjacent files, classify each as open or
//     semi-open (a file with a friendly pawn is closed and scores nothing). The
//     king's file is more critical than the adjacent files, so it has its own
//     pair of weights. 2 states (open, semi-open) x 2 file categories (king,
//     adjacent) = 4 logical terms.
//
//   SAFE CHECKS: squares from which an enemy piece could deliver check WITHOUT
//     being captured -- i.e. a checking square the enemy actually attacks that
//     is NOT defended by the king's side. The defender's full attack map
//     (built once by the piece sweep of the evaluation walk) decides "safe".
//     One weight per checking piece type (knight, bishop, rook, queen); a
//     queen safe-check is the most dangerous. 4 logical terms.
//
// 8 logical terms total, each a (MG, EG) pair = 16 slots. Weights are penalties
// (expected negative for the defender); evaluate() adds White's contribution
// and subtracts Black's, folding the raw MG/EG into the single end blend so
// evaluate() and score_from_trace() stay bit-identical. The king section of the
// evaluation walk in eval.cpp computes both families once for every consumer.
constexpr int W_KSV2_OPENFILE_KING_MG  = 0;   // fully-open file on the king's file
constexpr int W_KSV2_OPENFILE_KING_EG  = 1;
constexpr int W_KSV2_OPENFILE_ADJ_MG   = 2;   // fully-open file on an adjacent file
constexpr int W_KSV2_OPENFILE_ADJ_EG   = 3;
constexpr int W_KSV2_SEMIFILE_KING_MG  = 4;   // semi-open (no friendly pawn) king's file
constexpr int W_KSV2_SEMIFILE_KING_EG  = 5;
constexpr int W_KSV2_SEMIFILE_ADJ_MG   = 6;   // semi-open adjacent file
constexpr int W_KSV2_SEMIFILE_ADJ_EG   = 7;
constexpr int W_KSV2_SAFECHECK_N_MG    = 8;   // safe knight check available
constexpr int W_KSV2_SAFECHECK_N_EG    = 9;
constexpr int W_KSV2_SAFECHECK_B_MG    = 10;  // safe bishop check
constexpr int W_KSV2_SAFECHECK_B_EG    = 11;
constexpr int W_KSV2_SAFECHECK_R_MG    = 12;  // safe rook check
constexpr int W_KSV2_SAFECHECK_R_EG    = 13;
constexpr int W_KSV2_SAFECHECK_Q_MG    = 14;  // safe queen check
constexpr int W_KSV2_SAFECHECK_Q_EG    = 15;

// Offsets within the POSITIONAL2 group (1.6 positional batch, built up one
// feature at a time). Use as eval_weights[POSITIONAL2_START + W_POS2_*].
//   TEMPO: bonus for the side to move. Added per the side to move (not per
//     colour), so it breaks the usual White-minus-Black symmetry; evaluate()
//     adds it once with the right sign, which survives the final sign-flip.
constexpr int W_POS2_TEMPO_MG = 0;
constexpr int W_POS2_TEMPO_EG = 1;
//   BISHOP OUTPOST: same shape as the knight outpost -- a bishop on an
//     advanced square (relative ranks 4-6) safe from enemy pawns now and in
//     the future (reachable), more if also defended by a friendly pawn
//     (supported).
constexpr int W_POS2_BOUTPOST_REACH_MG = 2;
constexpr int W_POS2_BOUTPOST_REACH_EG = 3;
constexpr int W_POS2_BOUTPOST_SUPP_MG  = 4;
constexpr int W_POS2_BOUTPOST_SUPP_EG  = 5;
//   PASSED-PAWN KING PROXIMITY: for each friendly passed pawn, the Chebyshev
//     distance from each king to the pawn. own_king_dist is summed over our
//     passers (weight expected negative: our king far from our passer is bad);
//     enemy_king_dist likewise (weight expected positive: enemy king far is
//     good for us). Tapered -- matters in the endgame, ~0 in the middlegame.
constexpr int W_POS2_PASSER_OWN_KDIST_MG   = 6;
constexpr int W_POS2_PASSER_OWN_KDIST_EG   = 7;
constexpr int W_POS2_PASSER_ENEMY_KDIST_MG = 8;
constexpr int W_POS2_PASSER_ENEMY_KDIST_EG = 9;
//   PASSED-PAWN REFINEMENT (continued): blockade, free path, protected.
//     blocked_minor/major: an enemy piece sits on the pawn's stop square,
//       neutralizing it (penalty to the passer's side; a minor blockades more
//       efficiently than a major). free_path: every square ahead to promotion
//       is empty (bonus). protected: a friendly pawn defends the passer (bonus).
constexpr int W_POS2_PASSER_BLOCKED_MINOR_MG = 10;
constexpr int W_POS2_PASSER_BLOCKED_MINOR_EG = 11;
constexpr int W_POS2_PASSER_BLOCKED_MAJOR_MG = 12;
constexpr int W_POS2_PASSER_BLOCKED_MAJOR_EG = 13;
constexpr int W_POS2_PASSER_FREE_PATH_MG     = 14;
constexpr int W_POS2_PASSER_FREE_PATH_EG     = 15;
constexpr int W_POS2_PASSER_PROTECTED_MG     = 16;
constexpr int W_POS2_PASSER_PROTECTED_EG     = 17;

// Offsets within the THREAT group (1.7).
// Use as eval_weights[THREAT_START + W_THREAT_*].
//
// Threats are counted by ATTACKER TYPE and VICTIM CLASS rather than as one
// generic "attacked piece" term, because their meanings differ: a pawn
// attacking a knight usually wins a tempo or material outright, while a
// rook attacking a queen mostly gains time. Each family gets its own
// tunable weight pair.
constexpr int W_THREAT_PAWN_ON_MINOR_MG  =  0;
constexpr int W_THREAT_PAWN_ON_MINOR_EG  =  1;
constexpr int W_THREAT_PAWN_ON_MAJOR_MG  =  2;
constexpr int W_THREAT_PAWN_ON_MAJOR_EG  =  3;
constexpr int W_THREAT_MINOR_ON_MAJOR_MG =  4;
constexpr int W_THREAT_MINOR_ON_MAJOR_EG =  5;
constexpr int W_THREAT_ROOK_ON_QUEEN_MG  =  6;
constexpr int W_THREAT_ROOK_ON_QUEEN_EG  =  7;
constexpr int W_THREAT_HANGING_MG        =  8;
constexpr int W_THREAT_HANGING_EG        =  9;
constexpr int W_THREAT_PAWN_PUSH_MG      = 10;
constexpr int W_THREAT_PAWN_PUSH_EG      = 11;

// =============================================================================
// WEIGHT GROUPS -- the layout of eval_weights[], written once
// =============================================================================
// One row per group, in array order. Everything that has to know where a
// group lives or what to call it reads this table instead of keeping its own
// copy:
//   - the "eval" command prints one row per group (uci.cpp);
//   - the "trace" command labels each coefficient with its group (uci.cpp);
//   - the calibration tool prints its parameters group by group, folds the
//     fitted material into the groups that are piece-square tables, and
//     emits the paste-ready eval_weights[] initialiser with one banner per
//     group -- the banners in eval.cpp are exactly what it emits.
// A copy that lives elsewhere goes stale the day a group is added; that is
// how the calibration tool once printed the threat weights under the
// positional2 label.
struct WeightGroup {
    const char* name;       // identifier, also used in banners, rows and labels
    int         start;      // first slot in eval_weights[] (an MG slot, so even)
    int         size;       // number of slots: (MG, EG) pairs, so even
    PieceType   pst_piece;  // piece of a piece-square table; NO_PIECE_TYPE otherwise
    const char* label;      // what the group holds, in one line
};

inline constexpr WeightGroup WEIGHT_GROUPS[] = {
    { "PAWN_STRUCT",    PAWN_STRUCT_START,     16, NO_PIECE_TYPE,
      "isolated, doubled, backward, connected; slots 8..15 reserved" },
    { "PASSED_BONUS",   PASSED_BONUS_START,    16, NO_PIECE_TYPE,
      "passed pawn by relative rank; ranks 0 and 7 unreachable, kept at 0" },
    { "MOBILITY",       MOBILITY_START,         8, NO_PIECE_TYPE,
      "safe squares per knight, bishop, rook, queen" },
    { "ROOK_BONUSES",   ROOK_BONUSES_START,     6, NO_PIECE_TYPE,
      "rook on an open file, a semi-open file, the seventh rank" },
    { "BISHOP_PAIR",    BISHOP_PAIR_START,      2, NO_PIECE_TYPE,
      "both bishops on the board" },
    { "KNIGHT_OUTPOST", KNIGHT_OUTPOST_START,   4, NO_PIECE_TYPE,
      "knight outpost, reachable and pawn-supported tiers" },
    { "PST_PAWN",       PST_PAWN_START,       128, PAWN,
      "pawn square table, material folded in" },
    { "PST_KNIGHT",     PST_KNIGHT_START,     128, KNIGHT,
      "knight square table, material folded in" },
    { "PST_BISHOP",     PST_BISHOP_START,     128, BISHOP,
      "bishop square table, material folded in" },
    { "PST_ROOK",       PST_ROOK_START,       128, ROOK,
      "rook square table, material folded in" },
    { "PST_QUEEN",      PST_QUEEN_START,      128, QUEEN,
      "queen square table, material folded in" },
    { "PST_KING",       PST_KING_START,       128, KING,
      "king square table, no material fold (king value 0)" },
    { "KING_SAFETY",    KING_SAFETY_START,     16, NO_PIECE_TYPE,
      "king-zone attackers by type; attacker-count buckets 1, 2, 3, 4+" },
    { "TROPISM",        TROPISM_START,         32, NO_PIECE_TYPE,
      "N, B, R, Q distance to the enemy king; buckets 1, 2, 3, 4+" },
    { "SHELTER_STORM",  SHELTER_STORM_START,   32, NO_PIECE_TYPE,
      "own-pawn shelter and enemy-pawn storm by file and distance" },
    { "KING_SAFETY_V2", KING_SAFETY_V2_START,  16, NO_PIECE_TYPE,
      "open and semi-open files at the king; safe checks by type" },
    { "POSITIONAL2",    POSITIONAL2_START,     18, NO_PIECE_TYPE,
      "tempo; bishop outpost; passer king distance, blockade, path, guard" },
    { "THREAT",         THREAT_START,          12, NO_PIECE_TYPE,
      "pawn on minor/major, minor on major, rook on queen, hanging, push" },
};

// Number of rows in WEIGHT_GROUPS (the division counts array elements).
inline constexpr int NUM_WEIGHT_GROUPS =
    int(sizeof(WEIGHT_GROUPS) / sizeof(WEIGHT_GROUPS[0]));

// True when the groups tile eval_weights[] exactly: the first starts at slot
// 0, each starts where the previous one ends, every size is a positive even
// number (whole MG/EG pairs), and the last ends at NUM_WEIGHTS. A group
// appended without its row, a size typed wrong, or a NUM_WEIGHTS left behind
// all fail here.
constexpr bool weight_groups_tile_the_array() {
    int next = 0;
    for (int g = 0; g < NUM_WEIGHT_GROUPS; g++) {
        const WeightGroup& w = WEIGHT_GROUPS[g];
        if (w.start != next || w.size <= 0 || w.size % 2 != 0) return false;
        next += w.size;
    }
    return next == NUM_WEIGHTS;
}

// Compile-time checks: evaluated by the compiler, they generate no code and
// can never fire in a running engine -- a layout that breaks them simply
// does not build.
static_assert(weight_groups_tile_the_array(),
              "WEIGHT_GROUPS must tile eval_weights[] exactly, in array order");
static_assert(NUM_WEIGHTS % 2 == 0,
              "eval_weights[] holds (MG, EG) pairs");

// Index into WEIGHT_GROUPS of the group that owns `slot` (any slot of the
// group, MG or EG), or -1 for a slot outside eval_weights[]. A linear scan
// of a handful of rows: meant for the debug commands, not the search.
constexpr int weight_group_of(int slot) {
    if (slot < 0) return -1;
    for (int g = 0; g < NUM_WEIGHT_GROUPS; g++)
        if (slot < WEIGHT_GROUPS[g].start + WEIGHT_GROUPS[g].size) return g;
    return -1;
}

// Endgame scale factors (1.7). The final evaluation is multiplied by
// scale / SCALE_NORMAL when the material signature says the position is
// drawish. These are NOT tuned weights: they are structural knowledge
// about which material combinations can be converted.
//
// Deliberately, none of them is ZERO. A hard override to 0 was tried in
// 1.5 and cost about 30 Elo through the search. The likeliest reason is
// loss of gradient: with an exact 0 the engine cannot tell "keep the
// bishop" from "give the bishop away" -- both evaluate identically -- so
// it will shed material for nothing, and the evaluation jumps
// discontinuously the moment the last pawn comes off. A small non-zero
// factor says "this is a draw" just as clearly (KB vs K drops from ~+330
// to ~+10, far below anything that would make the engine decline a draw)
// while keeping the ordering between "still have the piece" and "do not".
constexpr int SCALE_NORMAL  = 128;  // no scaling
constexpr int SCALE_OCB     = 48;   // opposite-coloured bishops
constexpr int SCALE_DRAWISH = 32;   // rook vs minor, pawnless
constexpr int SCALE_DRAWN   = 4;    // the strong side cannot force mate

// Passed-pawn bonus is read as eval_weights[PASSED_BONUS_START + rank*2 + 0]
// for the MG value and eval_weights[PASSED_BONUS_START + rank*2 + 1] for EG.
// Ranks are relative to the pawn's owner (0..7): the pawn-structure section
// of the evaluation walk mirrors Black's rank (7 - rank) before indexing.

// =============================================================================
// PIECE-SQUARE TABLE SLOTS
// =============================================================================
// Each piece-square table is a block of 64 squares * (MG, EG) in
// eval_weights[], interleaved: square `idx` of a table that starts at slot
// `start` has its MG weight at start + idx * 2 and its EG weight right after.
// PST_START_OF[pt] is `start` for each piece type, indexed by PieceType.
//
// The mirror for Black. All tables are written from White's perspective. To
// look up a Black piece we mirror its square vertically so it indexes the
// same conceptual position on the table:
//
//   black_idx = sq ^ 56
//
// XOR with 56 = 0b00111000 flips the three rank bits of the square index.
// Example: a black rook on a8 (sq=56). 56 ^ 56 = 0, so it reads the a1 entry
// of the rook table, the same entry a white rook on a1 reads. Both rooks are
// on their starting square; the table value is the same. Likewise b8 ^ 56 =
// b1, h5 ^ 56 = h4, etc.
//
// Two places look these slots up, both through pst_slot() below: the piece
// helpers in board.cpp, which keep each side's running sums (Board::psq), and
// the evaluation walk in eval.cpp, which records each piece's term for the
// trace and the "eval" breakdown. One function, so the board's running sums
// and the walk's count from scratch always read the same entries.
inline constexpr int PST_START_OF[7] = {
    0,                    // NO_PIECE_TYPE: no table, never read
    PST_PAWN_START,       // PAWN
    PST_KNIGHT_START,     // KNIGHT
    PST_BISHOP_START,     // BISHOP
    PST_ROOK_START,       // ROOK
    PST_QUEEN_START,      // QUEEN
    PST_KING_START        // KING
};

// True when PST_START_OF agrees with the WEIGHT_GROUPS rows that are
// piece-square tables: same first slot, and 64 squares * 2 phases = 128
// slots. Checked at compile time below, so the two can never disagree.
constexpr bool pst_slots_match_weight_groups() {
    for (int g = 0; g < NUM_WEIGHT_GROUPS; g++) {
        const WeightGroup& w = WEIGHT_GROUPS[g];
        if (w.pst_piece == NO_PIECE_TYPE) continue;
        if (PST_START_OF[w.pst_piece] != w.start || w.size != 64 * 2) return false;
    }
    return true;
}
static_assert(pst_slots_match_weight_groups(),
              "PST_START_OF must match the piece-square rows of WEIGHT_GROUPS");

// MG slot in eval_weights[] of a piece of color `c` and type `pt` standing on
// square `s`; its EG weight is the slot right after. A Black piece reads the
// mirrored square (see above). The board calls this for every piece it
// places, lifts or moves, so it is kept to a few integer operations: the
// mirror, one table read, one multiply-add.
inline int pst_slot(Color c, PieceType pt, Square s) {
    const int idx = (c == WHITE) ? int(s) : (int(s) ^ 56);
    return PST_START_OF[pt] + idx * 2;
}

// The array itself is defined and initialised in eval.cpp. Nothing writes it
// while the engine runs -- no UCI option or command changes a weight, and the
// calibration tool fits its own copy of the parameters -- and two things rely
// on that: the pawn cache in eval.cpp, whose entries are never cleared, and
// the material and piece-square sums every Board keeps (Board::psq), which
// are right only for the values they were added up with.
extern int eval_weights[NUM_WEIGHTS];

// =============================================================================
// MOPUP EVALUATION CONSTANTS
// =============================================================================
// Used in pawnless endings to guide the winning king toward the losing king
// and push the losing king toward a corner. Without this term the engine
// can hold a clearly winning material advantage but fail to convert -- the
// PSTs alone are not sharp enough to drive an endgame mate.

// Minimum material advantage (in centipawns) required to activate mopup.
// Set at 300 cp: just under the value of a minor piece. Below this we
// consider the position too close to a possible draw to start chasing the
// enemy king. The exact value is conservative; there is also an explicit
// insufficient-material guard (cannot_force_mate() in eval.cpp) for the
// specific drawn material combinations that exceed this threshold (KB vs K,
// KN vs K, KNN vs K, KBB-same-color vs K).
constexpr Score MOPUP_THRESHOLD = 300;

// Reward per unit of center distance of the losing king (0=center, 6=corner).
// Encourages driving the losing king toward the edge and into corners,
// where it has fewer escape squares and is easier to checkmate.
// Maximum contribution: 10 * 6 = 60 cp.
constexpr int MOPUP_CORNER_WEIGHT = 10;

// Reward per unit of king proximity, applied as (14 - manhattan_distance).
// The kings can never sit on adjacent squares (it would be self-check), so
// the closest they can legally be is 2 squares apart -- making the maximum
// realistic value 12, not 14. The 14 - dist form just keeps the sign positive.
// Encourages the winning king to close in on the losing king.
// Maximum contribution (in practice): 5 * 12 = 60 cp.
constexpr int MOPUP_PROXIMITY_WEIGHT = 5;

// =============================================================================
// EVALUATION CONTEXT
// =============================================================================
// The state the evaluation keeps from one call to the next: the
// pawn-structure cache. It lives here, on the evaluation side, because the
// calibration tool links eval.cpp without the search.
//
// Ownership: one context per thread that calls evaluate(). The search owns
// one (search.h) and the UCI layer another, for the fidelity checks of its
// debug commands (uci.h), so the cache is never shared between threads and
// needs no locking. A context is large (256 KB): keep it in static or heap
// storage, never as a local variable on a thread's stack.
//
// The contents are written and read only by eval.cpp; callers just hold the
// object and pass it to evaluate().

// One entry of the pawn-structure cache. The cached values are the raw
// White-minus-Black middlegame and endgame poles of the pawn-structure terms
// (see the pawn-structure section of eval.cpp), which depend on pawn
// placement alone -- exactly what Board::pawn_hash keys.
//
// Size: the 8-byte key aligns the entry to 8 bytes, so it occupies 16 bytes
// whether the poles are int16 or int32. They are int32: the wider fields cost
// nothing and hold the same int the computation produces, whatever the
// weights, so a cached value can never differ from a computed one.
struct PawnCacheEntry {
    uint64_t key;  // pawn_hash of the cached structure; 0 = empty slot
    int32_t  mg;   // raw middlegame pole
    int32_t  eg;   // raw endgame pole
};
static_assert(sizeof(PawnCacheEntry) == 16,
              "PawnCacheEntry is expected to occupy exactly 16 bytes");

struct EvalContext {
    // 2^14 entries * 16 bytes = 256 KB. A power of two, so the index of a
    // structure is its key masked with PAWN_CACHE_SIZE - 1.
    static constexpr int PAWN_CACHE_BITS = 14;
    static constexpr int PAWN_CACHE_SIZE = 1 << PAWN_CACHE_BITS;

    // Starts zeroed: key 0 marks an empty slot. That is also the genuine key
    // of a pawnless position, whose pawn terms are exactly (0, 0) -- the
    // value an empty slot holds -- so the collision is exact, not lucky.
    PawnCacheEntry pawn_cache[PAWN_CACHE_SIZE] = {};
};

// =============================================================================
// EVALUATION FUNCTION
// =============================================================================

// Evaluate the position and return a score in centipawns from the perspective
// of board.side_to_move. Positive = good for the side to move, negative = bad
// for the side to move. The score combines material, piece-square tables,
// king safety, pawn structure, positional factors, threats, and (in pawnless
// winning endings) the mopup term, scaled down for drawish material. Called
// from search at every leaf and at internal nodes that need static
// evaluation; runs in the hot path. `ctx` is the calling thread's evaluation
// context (see EvalContext above).
Score evaluate(const Board& board, EvalContext& ctx);

// =============================================================================
// EVAL TRACE
// =============================================================================
// EvalTrace captures, for a single position, the contribution of every
// tunable feature in a form that external optimisation tooling can consume.
//
// Concept. The evaluation function can be written as
//
//     score = blend( sum_mg(coef_i * weight_i), sum_eg(coef_i * weight_i) )
//           + additional_terms
//
// where each entry of `eval_weights[]` is one slot of a phase pair (MG at
// even indices, EG at odd indices), and `coef_i` is the signed count of how
// many times that slot was added (white contributions counted as positive,
// black contributions as negative). The `additional_terms` cover material
// and mopup, which lie outside the tunable array by design.
//
// trace_evaluate() fills out the per-slot count vector `coefficients[]`,
// the phase_mg the blend used, the `additional_score` scalar and the
// endgame scale factor. With these and a copy of `eval_weights[]`, any
// external consumer can reconstruct the score evaluate() produced, and --
// more importantly -- can recompute the score under a hypothetical
// alternate weight set without re-running the full evaluate() machinery:
//
//     mg_total  = sum over MG slots of  coefficients[i] * alt_weights[i]
//     eg_total  = sum over EG slots of  coefficients[i] * alt_weights[i]
//     blended   = (mg_total * phase_mg + eg_total * (256 - phase_mg)) / 256
//     score     = (blended + additional_score) * endgame_scale / SCALE_NORMAL
//
// (the scaling only when endgame_scale != SCALE_NORMAL; negate for Black to
// match evaluate()'s side-to-move convention.)
//
// This is what an iterative optimiser needs to do at every step.
//
// Contract (bit-exact). For every legal position:
//
//     evaluate(board, ctx) ==
//         score_from_trace(trace, eval_weights, board.side_to_move)
//
// where `trace` is filled by trace_evaluate(board, trace). trace_evaluate()
// runs the same walk evaluate() runs, so the two cannot disagree about what
// a term is; the UCI "trace" command still checks the contract at runtime on
// the current position, which exercises the pawn cache (evaluate() uses it,
// the trace does not) and this reconstruction formula.
//
// Layout of `coefficients`. Indices match `eval_weights[]` slot for slot,
// so coefficients[i] is the count for weights[i]. The MG / EG roles of
// adjacent slots are part of the array layout (see the WEIGHT_GROUPS table
// above) and are the same for both arrays.

struct EvalTrace {
    // One slot per entry in eval_weights[]. For each weight, this stores
    // the signed contribution count for that weight in the traced position:
    // positive when the feature appears net for White, negative for Black.
    int coefficients[NUM_WEIGHTS];

    // The phase blend weight used when the trace was generated. The
    // coefficients are stored unblended (raw counts); the consumer applies
    // the blend at reconstruction time. Range 0..256, same convention as
    // game_phase() internally.
    int phase_mg;

    // Score contribution from the terms that are NOT in eval_weights[]:
    // material and mopup. Exact integers, outside the blend -- nothing in it
    // is blended. From White's perspective: positive if it helps White. The
    // final sign-flip for side to move is the caller's responsibility, just
    // as it is in evaluate().
    Score additional_score;

    // Endgame scale factor in effect for this position (SCALE_NORMAL when
    // no drawish signature matched). Recorded here rather than recomputed
    // by the consumer so score_from_trace() needs no board. Like the mopup
    // contribution above, it is decided at trace time using the live
    // weights; a consumer plugging in a different weight set inherits that
    // decision, which is the same approximation mopup already makes.
    int endgame_scale;
};

// Fill `trace` with the coefficient vector and additional-score contribution
// for `board`. Runs the same walk as evaluate(), with a recorder that counts
// how many times each weight is added instead of only adding it. Never
// touches a cache, so several threads may call it at once (the calibration
// tool does). Not in the search hot path; called from the UCI "trace" command
// and from external tooling that links against Facon.
void trace_evaluate(const Board& board, EvalTrace& trace);

// Compute the score implied by a (coefficients, phase, additional, scale)
// trace under a given weight set. Returns the same value evaluate() would
// return for the position the trace came from, when called with `weights`
// equal to `eval_weights`. Provided as a building block so tooling that loads
// its own alternate weight set can reuse the engine's blending logic exactly.
//
// Convention: result is from `side_to_move`'s perspective, just like
// evaluate(). The trace itself does not know the side to move; the caller
// passes it as a parameter.
Score score_from_trace(const EvalTrace& trace,
                       const int*       weights,
                       Color            side_to_move);

// =============================================================================
// EVAL BREAKDOWN (the "eval" debug command)
// =============================================================================
// A per-group, per-side record of one evaluation, filled by the same walk
// evaluate() runs. The UCI "eval" command prints it (uci.cpp) and compares
// score_from_breakdown() with evaluate() -- the breakdown has no arithmetic
// of its own that could leave a term out.

// Why the mopup term did, or did not, enter the score. Decided by the walk,
// which is where the decision is taken, and recorded for the printout.
enum class MopupStatus {
    APPLIED,            // the bonus is part of the score
    PAWNS_ON_BOARD,     // mopup only plays in pawnless endings
    BELOW_THRESHOLD,    // |score so far| is below MOPUP_THRESHOLD
    CANNOT_FORCE_MATE   // the stronger side's material cannot force mate
};

struct EvalBreakdown {
    // The phase blend weight of the position (0..256, as in EvalTrace).
    int phase_mg;

    // Raw middlegame and endgame poles of every weight group, per side:
    // [group][WHITE] and [group][BLACK], indexed like WEIGHT_GROUPS. Each
    // side's values are from that side's own point of view (positive = good
    // for that side); White's contribution to the score is
    // mg[g][WHITE] - mg[g][BLACK] (and likewise for eg), blended once.
    int mg[NUM_WEIGHT_GROUPS][2];
    int eg[NUM_WEIGHT_GROUPS][2];

    // PIECE_VALUE sum of each side's pieces, [WHITE] and [BLACK].
    Score material[2];

    // The mopup bonus from White's perspective (0 unless APPLIED), and why.
    Score       mopup;
    MopupStatus mopup_status;

    // Endgame scale factor in effect (SCALE_NORMAL when none applies).
    int endgame_scale;
};

// Fill `out` with the breakdown of `board`. Like trace_evaluate(), it never
// touches a cache. Not in the search hot path.
void breakdown_evaluate(const Board& board, EvalBreakdown& out);

// The score a breakdown adds up to, from `side_to_move`'s perspective:
// the summed group poles blended once, plus material and mopup, scaled, then
// signed for the side to move -- the expression evaluate() applies, so the
// "eval" command can check its own total against evaluate().
Score score_from_breakdown(const EvalBreakdown& breakdown, Color side_to_move);
