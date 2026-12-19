// =============================================================================
// Last modified: 2026-11-26 11:05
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
//
// Facon 1.9 -- Vaina
//   - Comment correction: the material values are those of the Simplified
//     Evaluation Function, not of Kaufman's scale, which the comment named.
//   - A pawn cache entry keeps the two poles packed in one 64-bit integer,
//     as the evaluation now adds them, and each side's passed pawns: 32
//     bytes instead of 16, so a context takes 512 KB instead of 256 KB.
//   - Mobility by number of squares: the MOBILITY group, one weight pair per
//     piece kind, became four tables, MOBILITY_KNIGHT .. MOBILITY_QUEEN, with
//     one pair for each number of squares a piece reaches, up to
//     MOBILITY_MAX_*. They take 132 slots instead of 8, so every group after
//     them starts 124 slots later and NUM_WEIGHTS went from 946 to 1070. The
//     comments on the later groups no longer say that adding them moved no
//     offset.
//   - Threats by attacker and victim, held or loose: the THREAT group, six
//     families in 12 slots, became six groups. THREAT_BY_PAWN,
//     THREAT_BY_MINOR, THREAT_BY_ROOK and THREAT_BY_QUEEN score each enemy
//     piece we attack by the cheapest kind of piece attacking it, its own
//     kind and whether its side holds its square, in cells whose offsets the
//     four share. THREAT_BY_KING scores what only our king attacks, and
//     THREAT_EXTRA restricted squares, the squares from which a knight or a
//     slider would hit the enemy queen, overloaded defenders and the
//     threatening pawn pushes. 72 slots instead of 12: NUM_WEIGHTS went from
//     1070 to 1130.
//   - EvalContext holds a second cache, of the kings' pawn terms: a king's
//     shelter and storm depend only on where the pawns stand and where that
//     king stands, so evaluate() takes their sum from it, as it takes the
//     pawn structure from the first. 2^14 entries of 16 bytes: a context
//     takes 768 KB instead of 512 KB. The scores are the same.
//   - Weight groups by method: each row of WEIGHT_GROUPS says how its
//     weights enter the score. NORMAL, as every group did until now: each
//     term adds its weights to the poles as they are. SAFETY: each term adds
//     them to a sum of its own, one for each king, which a transform turns
//     into a penalty for that king's side. The trace keeps those counts for
//     each king apart (EvalTrace::king_danger), as the transform needs them,
//     and score_from_trace() applies it.
//   - King danger: KING_DANGER, the SAFETY group, replaces KING_SAFETY and
//     KING_SAFETY_V2. A king's sum gathers the enemy pieces that reach its
//     zone and their attacks on it, the weak squares around it, the safe and
//     the unsafe checks, a missing enemy queen, pins and discovered checks,
//     the attacks on its flank, the defenders in its zone and the open files
//     at it; the sum is taken from two attackers of the zone, or one and an
//     enemy queen, and the penalty is its square over 1024 in the middlegame
//     and the sum over 16 in the endgame. 22 pairs; the open files moved here
//     from KING_SAFETY_V2, and with them out of the king-pawn cache.
//   - Shelter and storm: pawns behind a king no longer count for it, as
//     shelter or as storm: the distance to a pawn was the difference of
//     ranks either way, so the pawns a king had left behind sheltered it.
//     And a storm pawn that one of our pawns blocks has its own weights: 48
//     slots instead of 32.
//   - KING_DANGER takes the place of KING_SAFETY, after PST_KING, and
//     KING_SAFETY_V2 is gone: every group after PST_KING starts elsewhere,
//     and NUM_WEIGHTS went from 1130 to 1158.
//   - Pawn structure: CONNECTED, one pair for every defended pawn, became
//     PAWN_DEFENDED, a pair for each relative rank of the defended pawn, and
//     PAWN_PHALANX scores, by rank too, the pawns that have a pawn of their
//     side beside them. In PAWN_STRUCT, the slots of CONNECTED and three of
//     the four reserved pairs now hold an isolated and a backward pawn
//     exposed on their file, a weak lever and an island (W_PAWN_*); one pair
//     stays reserved.
//   - PAWN_PHALANX and PAWN_DEFENDED follow PASSED_BONUS: every group after
//     it starts 32 slots later, and NUM_WEIGHTS went from 1158 to 1190.
//   - The passed pawns in play: PASSER_KING, PASSER_PATH and PASSER_ROOK
//     (W_PASSER_*), tables by the passer's relative rank, take the place of
//     POSITIONAL2's passed-pawn refinement, which leaves POSITIONAL2 with the
//     tempo and the bishop outpost (6 slots); PAWN_CANDIDATE scores the
//     candidate passers, by rank.
//   - The four groups follow PAWN_DEFENDED: the groups after them start 128
//     slots later up to POSITIONAL2 and 116 from the threats on, and
//     NUM_WEIGHTS went from 1190 to 1306.
//   - The minor pieces: MINOR_PIECES (W_MINOR_*) scores a knight one jump
//     from an outpost that a pawn of its side defends; a knight or bishop
//     with a pawn of its side on the square in front of it, or an enemy
//     pawn, which it blocks; a bishop's own pawns on its colour, and the
//     fixed ones among them; and a bishop on a long diagonal that sees the
//     centre.
//   - The rooks: ROOK_BONUSES' seventh-rank pair scores only a rook with
//     enemy pawns on its rank or the enemy king on its back rank, and three
//     pairs join it: a rook defending a rook of its side, along its file and
//     along its rank, and a rook trapped by its own king (W_ROOK_*).
//   - ROOK_BONUSES takes 12 slots instead of 6, and MINOR_PIECES follows
//     KNIGHT_OUTPOST: BISHOP_PAIR and KNIGHT_OUTPOST start 6 slots later,
//     every group after them 22, and NUM_WEIGHTS went from 1306 to 1328.
//   - The complexity: COMPLEXITY, the one group of a third method,
//     COMPLEXITY, scores how much play a position has left -- the pawns on
//     the board, pawns on both flanks, no pieces but pawns, and a constant
//     -- in one sum of endgame weights for the position, which a transform
//     turns into an adjustment of the endgame pole: the sum is added to the
//     magnitude of the endgame value, or taken from it, but never more than
//     all of it, so the value never changes sign (W_CX_*). The trace keeps
//     the group's counts (EvalTrace::complexity) and the material apart
//     (EvalTrace::material), as the transform needs them, and
//     endgame_value_from_trace() gives the value the transform adjusts; the
//     breakdown keeps the value, the sum and the adjustment. COMPLEXITY
//     follows THREAT_EXTRA, so no group moves, and NUM_WEIGHTS went from
//     1328 to 1336.
//   - King and pawn against king, known exactly: with only the kings and
//     one pawn on the board, the bitbase (kpk.h) says whether the side with
//     the pawn wins. A won position gets KPK_WIN_BONUS for that side and no
//     endgame scale, a drawn one the scale SCALE_KPK_DRAWN; the trace has
//     the bonus in additional_score, and the breakdown keeps it with the
//     verdict (EvalBreakdown::kpk, KpkStatus).
// =============================================================================

#pragma once

#include "types.h"
#include "board.h"
#include <cstdint>   // uint64_t, int64_t in the cache entries

// =============================================================================
// MATERIAL VALUES (in centipawns)
// =============================================================================
// One pawn = 100 cp. The other values are those of the Simplified Evaluation
// Function (Tomasz Michniewski), a starting point many engines use before
// tuning:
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
// ("eval_weights[ROOK_BONUSES_START + W_ROOK_OPEN_FILE_MG]" instead of
// "ROOK_OPEN_FILE_MG"); the gain is that the engine and the fitting process
// agree on exactly one source of truth for every value.
//
// Why offsets rather than one name per individual weight. The scalar groups
// do name every slot (W_PAWN_ISOLATED_MG, W_KD_WEAK_RING_EG, ...), but the six
// piece-square tables hold 768 slots between them, which are indexed by
// square instead, and the four mobility tables 132, indexed by the number of
// squares a piece reaches. The fitting process's data structures are
// naturally grouped too, so matching the engine's layout to that grouping
// keeps the mapping between engine and fitting process trivial.
//
// Every group stores (MG, EG) pairs: the middlegame weight at an even slot,
// the endgame weight right after it. All group bases are even, so even
// absolute indices are MG and odd ones EG; score_from_trace() relies on it.
// Every group but two adds its pairs to the score as they are; KING_DANGER
// adds them to a sum for each king, and COMPLEXITY its endgame weights to one
// sum for the position, each of which reaches the score through a transform
// (see WeightMethod, by the WEIGHT_GROUPS table).
//
// What is NOT in eval_weights:
//   - PIECE_VALUE[] (material values): stable enough not to need tuning at
//     this strength level; kept as constexpr above. The fitted material
//     deltas are folded into the piece-square tables instead.
//   - MOPUP_*: mopup is out of the tuning scope by design (it is a tactical
//     guidance term for already-decided endings, not a positional weight).
//   - SCALE_*: the endgame scale factors encode which material signatures
//     can be converted, and which positions of king and pawn against king
//     the bitbase says are drawn -- structural knowledge, not weights.
//   - KPK_WIN_BONUS: the bonus of a king and pawn against king that the
//     bitbase says is won -- exact knowledge as well.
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
constexpr int PAWN_STRUCT_START     =    0;
constexpr int PASSED_BONUS_START    =   16;
// The two tables of pawns that stand together (1.9), indexed like
// PASSED_BONUS by the pawn's relative rank: a pawn with a pawn of its side
// beside it, and a pawn that a pawn of its side defends. See the note on how
// the rank tables are read, further down, and the pawn structure of the
// evaluation walk.
constexpr int PAWN_PHALANX_START    =   32;
constexpr int PAWN_DEFENDED_START   =   48;
// The candidate passers (1.9), a pawn table read like the two above.
constexpr int PAWN_CANDIDATE_START  =   64;
// The passed pawns in play (1.9): tables by the passer's relative rank, read
// like PASSED_BONUS, two or three rows to a group (the W_PASSER_* offsets
// below): each king's distance to the square in front of the passer; the
// square in front blocked or safe, and the path to promotion safe; a rook or
// queen behind the passer, of its side or of the enemy's.
constexpr int PASSER_KING_START     =   80;
constexpr int PASSER_PATH_START     =  112;
constexpr int PASSER_ROOK_START     =  160;
// The four mobility tables, one per piece kind: one (MG, EG) pair per number
// of squares reached (see the MOBILITY_MAX_* constants below and the piece
// sweep of the evaluation walk).
constexpr int MOBILITY_KNIGHT_START =  192;
constexpr int MOBILITY_BISHOP_START =  210;
constexpr int MOBILITY_ROOK_START   =  238;
constexpr int MOBILITY_QUEEN_START  =  268;
constexpr int ROOK_BONUSES_START    =  324;
constexpr int BISHOP_PAIR_START     =  336;
constexpr int KNIGHT_OUTPOST_START  =  338;
// Minor-piece group (1.9): a knight one move from an outpost, a knight or
// bishop behind a pawn of its side or blocking an enemy pawn, a bishop's own
// pawns on its colour and a bishop on a long diagonal: 8 pairs = 16 slots.
// See the W_MINOR_* offsets below and the minor pieces of the evaluation
// walk in eval.cpp.
constexpr int MINOR_PIECES_START    =  342;
constexpr int PST_PAWN_START        =  358;
constexpr int PST_KNIGHT_START      =  486;
constexpr int PST_BISHOP_START      =  614;
constexpr int PST_ROOK_START        =  742;
constexpr int PST_QUEEN_START       =  870;
constexpr int PST_KING_START        =  998;
// King-danger group (1.9), the one group of the SAFETY method: 22 terms * 2
// phases = 44 slots (KING_DANGER_SLOTS below), whose sum for each king a
// transform turns into a penalty. See the W_KD_* offsets below and the king
// danger of the evaluation walk in eval.cpp.
constexpr int KING_DANGER_START     = 1126;
constexpr int KING_DANGER_SLOTS     =   44;
// Piece-tropism group: 4 piece types * 4 distance buckets * 2 phases = 32
// slots. See the W_TROP_* offsets below and the piece sweep of the
// evaluation walk.
constexpr int TROPISM_START         = 1170;
// Pawn shelter/storm group: 2 file categories (king file, adjacent file) * 4
// distance buckets * 3 kinds of pawn (own-pawn shelter, enemy storm pawn
// free to advance, enemy storm pawn blocked by one of ours) * 2 phases = 48
// slots. See the W_SS_* offsets below and the king terms of the evaluation
// walk.
constexpr int SHELTER_STORM_START   = 1202;
// Positional batch (1.6). Features are added one at a time (or in small
// thematic groups), each validated by self-play before inclusion; only
// gainers stay. Currently: tempo (1 pair) + bishop outpost (2 pairs). Its
// passed-pawn refinement became the PASSER_* groups in 1.9.
constexpr int POSITIONAL2_START     = 1250;
// Threat groups (1.9): what each side attacks, scored by the cheapest kind of
// piece attacking it. A row of 7 pairs for each of pawn, minor, rook and
// queen as that attacker, one of 3 pairs for the king, then 5 pairs of other
// threats. See the W_THREAT_* offsets below and the threat section of the
// evaluation walk in eval.cpp.
constexpr int THREAT_BY_PAWN_START  = 1256;
constexpr int THREAT_BY_MINOR_START = 1270;
constexpr int THREAT_BY_ROOK_START  = 1284;
constexpr int THREAT_BY_QUEEN_START = 1298;
constexpr int THREAT_BY_KING_START  = 1312;
constexpr int THREAT_EXTRA_START    = 1318;
// Complexity group (1.9), the one group of the COMPLEXITY method: 4 terms * 2
// phases = 8 slots (COMPLEXITY_SLOTS below), of which only the endgame
// weights are read: their sum for the position is turned by a transform into
// an adjustment of the endgame pole. See the W_CX_* offsets below and the
// complexity of the evaluation walk in eval.cpp.
constexpr int COMPLEXITY_START      = 1328;
constexpr int COMPLEXITY_SLOTS      =    8;
constexpr int NUM_WEIGHTS           = 1336;

// Offsets within the PAWN_STRUCT group.
// Use as: eval_weights[PAWN_STRUCT_START + W_PAWN_ISOLATED_MG], etc.
// The EXPOSED pairs are added on top of ISOLATED and BACKWARD, for the pawns
// of those two kinds that are not passed and have no enemy pawn in front of
// them on their file.
constexpr int W_PAWN_ISOLATED_MG         =  0;
constexpr int W_PAWN_ISOLATED_EG         =  1;
constexpr int W_PAWN_DOUBLED_MG          =  2;
constexpr int W_PAWN_DOUBLED_EG          =  3;
constexpr int W_PAWN_BACKWARD_MG         =  4;
constexpr int W_PAWN_BACKWARD_EG         =  5;
constexpr int W_PAWN_ISOLATED_EXPOSED_MG =  6;
constexpr int W_PAWN_ISOLATED_EXPOSED_EG =  7;
constexpr int W_PAWN_BACKWARD_EXPOSED_MG =  8;
constexpr int W_PAWN_BACKWARD_EXPOSED_EG =  9;
constexpr int W_PAWN_WEAK_LEVER_MG       = 10;
constexpr int W_PAWN_WEAK_LEVER_EG       = 11;
constexpr int W_PAWN_ISLAND_MG           = 12;
constexpr int W_PAWN_ISLAND_EG           = 13;
// slots 14..15 reserved (future expansion)

// The mobility tables (MOBILITY_KNIGHT .. MOBILITY_QUEEN). A table holds one
// (MG, EG) pair for each number of squares a piece of its kind can reach in
// its side's mobility area, from 0 up to MOBILITY_MAX_* below: the most the
// kind reaches on an empty board (a knight, bishop or queen in the centre, a
// rook anywhere). The pair for n squares has its MG weight at offset n * 2.
// Use as: eval_weights[MOBILITY_ROOK_START + n * 2] (MG), + 1 (EG).
constexpr int MOBILITY_MAX_KNIGHT = 8;
constexpr int MOBILITY_MAX_BISHOP = 13;
constexpr int MOBILITY_MAX_ROOK   = 14;
constexpr int MOBILITY_MAX_QUEEN  = 27;

// Offsets within the ROOK_BONUSES group. Each pair is scored once per rook,
// but DEFENDS_*: once for each rook of its side that the rook defends.
//   OPEN_FILE, SEMI_OPEN_FILE: no pawn on the rook's file, or enemy pawns
//     only.
//   ON_7TH: a rook on its relative seventh rank with enemy pawns on that
//     rank, or the enemy king on its back rank. Until 1.9 any rook there.
//   DEFENDS_FILE, DEFENDS_RANK (1.9): a rook of its side that the rook
//     defends along its file, or along its rank.
//   TRAPPED (1.9): a rook boxed in by its own king on their back rank; see
//     the piece sweep of the evaluation walk in eval.cpp.
constexpr int W_ROOK_OPEN_FILE_MG      = 0;
constexpr int W_ROOK_OPEN_FILE_EG      = 1;
constexpr int W_ROOK_SEMI_OPEN_FILE_MG = 2;
constexpr int W_ROOK_SEMI_OPEN_FILE_EG = 3;
constexpr int W_ROOK_ON_7TH_MG         = 4;
constexpr int W_ROOK_ON_7TH_EG         = 5;
constexpr int W_ROOK_DEFENDS_FILE_MG   = 6;
constexpr int W_ROOK_DEFENDS_FILE_EG   = 7;
constexpr int W_ROOK_DEFENDS_RANK_MG   = 8;
constexpr int W_ROOK_DEFENDS_RANK_EG   = 9;
constexpr int W_ROOK_TRAPPED_MG        = 10;
constexpr int W_ROOK_TRAPPED_EG        = 11;

// Offsets within the BISHOP_PAIR group.
constexpr int W_BISHOP_PAIR_MG = 0;
constexpr int W_BISHOP_PAIR_EG = 1;

// Offsets within the KNIGHT_OUTPOST group: a knight on an outpost that no
// pawn of ours defends (REACHABLE), or that one does (SUPPORTED).
constexpr int W_KNIGHT_OUTPOST_REACHABLE_MG = 0;
constexpr int W_KNIGHT_OUTPOST_REACHABLE_EG = 1;
constexpr int W_KNIGHT_OUTPOST_SUPPORTED_MG = 2;
constexpr int W_KNIGHT_OUTPOST_SUPPORTED_EG = 3;

// Offsets within the MINOR_PIECES group (1.9). Each pair is scored once per
// piece, but the bishop's pawns: once per pawn, for each bishop. "Ours" is
// the piece's side.
//   KNIGHT_TO_OUTPOST: a knight not on an outpost that can jump to one that a
//     pawn of ours defends, with none of our pieces on it.
//   KNIGHT_BEHIND, BISHOP_BEHIND: a pawn of ours on the square in front of
//     the piece.
//   KNIGHT_BLOCKS, BISHOP_BLOCKS: an enemy pawn on the square in front of the
//     piece, which the piece stops.
//   BISHOP_PAWNS: a pawn of ours on a square of the bishop's colour.
//   BISHOP_FIXED: one of those pawns with an enemy pawn on the square in
//     front of it.
//   BISHOP_LONG_DIAGONAL: a bishop on a long diagonal that sees both of its
//     central squares, or stands on one and sees the other, pawns alone
//     counted as blockers.
constexpr int W_MINOR_KNIGHT_TO_OUTPOST_MG    =  0;
constexpr int W_MINOR_KNIGHT_TO_OUTPOST_EG    =  1;
constexpr int W_MINOR_KNIGHT_BEHIND_MG        =  2;
constexpr int W_MINOR_KNIGHT_BEHIND_EG        =  3;
constexpr int W_MINOR_KNIGHT_BLOCKS_MG        =  4;
constexpr int W_MINOR_KNIGHT_BLOCKS_EG        =  5;
constexpr int W_MINOR_BISHOP_BEHIND_MG        =  6;
constexpr int W_MINOR_BISHOP_BEHIND_EG        =  7;
constexpr int W_MINOR_BISHOP_BLOCKS_MG        =  8;
constexpr int W_MINOR_BISHOP_BLOCKS_EG        =  9;
constexpr int W_MINOR_BISHOP_PAWNS_MG         = 10;
constexpr int W_MINOR_BISHOP_PAWNS_EG         = 11;
constexpr int W_MINOR_BISHOP_FIXED_MG         = 12;
constexpr int W_MINOR_BISHOP_FIXED_EG         = 13;
constexpr int W_MINOR_BISHOP_LONG_DIAGONAL_MG = 14;
constexpr int W_MINOR_BISHOP_LONG_DIAGONAL_EG = 15;

// Offsets within the KING_DANGER group, the group of the SAFETY method (see
// WeightMethod, by the WEIGHT_GROUPS table below).
// Use as: eval_weights[KING_DANGER_START + W_KD_SAFE_CHECK_QUEEN_MG], etc.
//
// King danger measures, for each king, how exposed it is to an attack, and
// turns the measure into a penalty that grows faster than the measure: an
// attack is more than the sum of its pieces and its threats, which a sum of
// independent terms cannot express. Each term is a count times a weight
// pair, as in every group, but the products go to sums of the king's own,
// SUM_MG and SUM_EG, not to the score; the transform below turns the sums
// into the penalty.
//
// The gate. A king has sums only when an attack on it has the material for
// it: two enemy knights, bishops, rooks or queens reach its zone -- the
// king's square and its neighbours, 4 to 9 squares --, or one does and the
// enemy still has a queen. Any other king is in no danger, and the group
// adds nothing for it.
//
// The terms, counted for the king of side `us`; a positive weight adds to
// its danger, a negative one takes from it:
//   BIAS              1, always: lets the fit move the sums of every king.
//   ATTACKER_*        the enemy knights, bishops, rooks and queens whose
//                     attacks reach the zone, by kind.
//   ZONE_ATTACKS      the zone squares each of those pieces attacks, summed
//                     over the pieces, times 36 / the zone's number of
//                     squares: times 4 for a zone of 9, 6 for one of 6 on an
//                     edge, 9 for one of 4 in a corner, so that the count
//                     measures the share of the zone under attack (36 is the
//                     least number that all three sizes divide).
//   WEAK_RING         the squares next to the king that the enemy attacks
//                     and that only the king defends.
//   SAFE_CHECK_*      for each kind, the squares from which an enemy piece of
//                     that kind would give check, that one of them reaches
//                     now, that we do not attack and that no enemy piece
//                     stands on: checks it can give without being taken.
//   UNSAFE_CHECK      the checking squares the enemy pieces reach that we do
//                     attack, all kinds together (still with no enemy piece
//                     on them).
//   NO_QUEEN          1 when the enemy has no queen.
//   PINNED            our pieces, pawns aside, pinned to our king.
//   DISCOVERED        the enemy pieces and pawns that stand alone between our
//                     king and an enemy slider on its line: moving off the
//                     line gives check.
//   FLANK_ATTACKS     the squares of the king's flank that the enemy attacks.
//                     The flank is three files, the king's and the two
//                     beside it -- for a king on the a- or the h-file, the
//                     three files nearest that edge --, on our five ranks: 1
//                     to 5 for White, 8 to 4 for Black.
//   FLANK_DOUBLE      the flank squares the enemy attacks twice.
//   DEFENDERS         our knights and bishops in the king zone.
//   OPEN_KFILE,       the king's file with no pawn at all (open), or with no
//   SEMI_KFILE          pawn of ours but an enemy one (semi-open): 0 or 1.
//   OPEN_AFILE,       the same for the files beside the king: 0 to 2 each.
//   SEMI_AFILE
//
// The transform (THE KING DANGER in eval.cpp): with SUM_MG and SUM_EG the
// king's two sums,
//   middlegame penalty = SUM_MG * SUM_MG / KING_DANGER_MG_DIVISOR
//   endgame penalty    = SUM_EG / KING_DANGER_EG_DIVISOR
// each when its sum is positive and 0 otherwise -- a negative sum is a safe
// king, not a bonus --, each rounded down, and subtracted from the king's
// side, as every penalty is, before the single blend. The square makes the
// penalty grow faster than the danger; in the endgame, where an attack on
// the king rarely decides, the penalty stays linear.
constexpr int W_KD_BIAS_MG              =  0;
constexpr int W_KD_BIAS_EG              =  1;
constexpr int W_KD_ATTACKER_KNIGHT_MG   =  2;
constexpr int W_KD_ATTACKER_KNIGHT_EG   =  3;
constexpr int W_KD_ATTACKER_BISHOP_MG   =  4;
constexpr int W_KD_ATTACKER_BISHOP_EG   =  5;
constexpr int W_KD_ATTACKER_ROOK_MG     =  6;
constexpr int W_KD_ATTACKER_ROOK_EG     =  7;
constexpr int W_KD_ATTACKER_QUEEN_MG    =  8;
constexpr int W_KD_ATTACKER_QUEEN_EG    =  9;
constexpr int W_KD_ZONE_ATTACKS_MG      = 10;
constexpr int W_KD_ZONE_ATTACKS_EG      = 11;
constexpr int W_KD_WEAK_RING_MG         = 12;
constexpr int W_KD_WEAK_RING_EG         = 13;
constexpr int W_KD_SAFE_CHECK_KNIGHT_MG = 14;
constexpr int W_KD_SAFE_CHECK_KNIGHT_EG = 15;
constexpr int W_KD_SAFE_CHECK_BISHOP_MG = 16;
constexpr int W_KD_SAFE_CHECK_BISHOP_EG = 17;
constexpr int W_KD_SAFE_CHECK_ROOK_MG   = 18;
constexpr int W_KD_SAFE_CHECK_ROOK_EG   = 19;
constexpr int W_KD_SAFE_CHECK_QUEEN_MG  = 20;
constexpr int W_KD_SAFE_CHECK_QUEEN_EG  = 21;
constexpr int W_KD_UNSAFE_CHECK_MG      = 22;
constexpr int W_KD_UNSAFE_CHECK_EG      = 23;
constexpr int W_KD_NO_QUEEN_MG          = 24;
constexpr int W_KD_NO_QUEEN_EG          = 25;
constexpr int W_KD_PINNED_MG            = 26;
constexpr int W_KD_PINNED_EG            = 27;
constexpr int W_KD_DISCOVERED_MG        = 28;
constexpr int W_KD_DISCOVERED_EG        = 29;
constexpr int W_KD_FLANK_ATTACKS_MG     = 30;
constexpr int W_KD_FLANK_ATTACKS_EG     = 31;
constexpr int W_KD_FLANK_DOUBLE_MG      = 32;
constexpr int W_KD_FLANK_DOUBLE_EG      = 33;
constexpr int W_KD_DEFENDERS_MG         = 34;
constexpr int W_KD_DEFENDERS_EG         = 35;
constexpr int W_KD_OPEN_KFILE_MG        = 36;
constexpr int W_KD_OPEN_KFILE_EG        = 37;
constexpr int W_KD_SEMI_KFILE_MG        = 38;
constexpr int W_KD_SEMI_KFILE_EG        = 39;
constexpr int W_KD_OPEN_AFILE_MG        = 40;
constexpr int W_KD_OPEN_AFILE_EG        = 41;
constexpr int W_KD_SEMI_AFILE_MG        = 42;
constexpr int W_KD_SEMI_AFILE_EG        = 43;
static_assert(W_KD_SEMI_AFILE_EG + 1 == KING_DANGER_SLOTS,
              "the KING_DANGER offsets fill the group's slots");

// The transform's divisors (see above).
constexpr int KING_DANGER_MG_DIVISOR = 1024;
constexpr int KING_DANGER_EG_DIVISOR = 16;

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
// Pawn shelter/storm scores the pawns in front of each king: on the king's
// file and the two files beside it, the pawns on the king's rank or ahead of
// it, for its side (above the king for White, below it for Black). A pawn
// behind the king neither shelters it nor storms it. Three kinds of pawn,
// kept as separate tunable families:
//
//   SHELTER (own pawns): on each of the three files, the friendly pawn
//     nearest the king shelters it. The nearer that pawn, the better the
//     shelter. Distance is the number of ranks between the pawn and the
//     king, bucketed into {1, 2, 3, 4+}; a pawn beside the king, on its
//     rank, is in the first bucket. A file with NO friendly pawn in front
//     maps to the 4+ bucket -- an open file in front of the king is the
//     worst shelter, modelled as a pawn infinitely far away (no extra
//     "missing" slot needed).
//
//   STORM and BLOCKED (enemy pawns): on the same three files, the enemy pawn
//     nearest the king leads the storm. The nearer that pawn, the greater
//     the threat. Same {1, 2, 3, 4+} distance buckets. A storm pawn that one
//     of our pawns blocks -- ours stands on the square the storm pawn would
//     advance to -- cannot advance before a capture changes the files, so it
//     has weights of its own: STORM for a storm pawn free to advance,
//     BLOCKED for a blocked one. A file with no enemy pawn in front
//     contributes nothing.
//
// File category: the king's own file is more critical than the adjacent
// files, so it has its own weights; the two adjacent files share one set.
// That gives 2 categories x 4 buckets x 3 kinds = 24 logical terms, each a
// (MG, EG) pair = 48 slots. One of them never occurs: a blocked storm pawn
// one rank from the king on its own file, whose blocker would have to stand
// on the king's square (W_SS_BLOCKED_KFILE_D1); its weights stay 0.
//
// All tapered. Both kings are scored; evaluate() adds White's contribution
// and subtracts Black's, folding the raw MG/EG into the single end blend, so
// evaluate() and score_from_trace() stay bit-identical. The king terms of
// the evaluation walk in eval.cpp compute the group once, for evaluate(),
// the trace and the breakdown alike.
//
// Layout: SHELTER first (king-file buckets, then adjacent-file buckets), then
// STORM, then BLOCKED (same order).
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
constexpr int W_SS_BLOCKED_KFILE_D1_MG = 32;  // never occurs (see above)
constexpr int W_SS_BLOCKED_KFILE_D1_EG = 33;
constexpr int W_SS_BLOCKED_KFILE_D2_MG = 34;
constexpr int W_SS_BLOCKED_KFILE_D2_EG = 35;
constexpr int W_SS_BLOCKED_KFILE_D3_MG = 36;
constexpr int W_SS_BLOCKED_KFILE_D3_EG = 37;
constexpr int W_SS_BLOCKED_KFILE_D4_MG = 38;
constexpr int W_SS_BLOCKED_KFILE_D4_EG = 39;
constexpr int W_SS_BLOCKED_AFILE_D1_MG = 40;
constexpr int W_SS_BLOCKED_AFILE_D1_EG = 41;
constexpr int W_SS_BLOCKED_AFILE_D2_MG = 42;
constexpr int W_SS_BLOCKED_AFILE_D2_EG = 43;
constexpr int W_SS_BLOCKED_AFILE_D3_MG = 44;
constexpr int W_SS_BLOCKED_AFILE_D3_EG = 45;
constexpr int W_SS_BLOCKED_AFILE_D4_MG = 46;
constexpr int W_SS_BLOCKED_AFILE_D4_EG = 47;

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

// Offsets of the rows within the passed-pawn groups (1.9). Each row is a
// table by the passer's relative rank, read like PASSED_BONUS: the pair of
// rank r at the row's offset + r*2, MG then EG. No passer stands on rank 0
// or 7, so those pairs of every row stay 0. "In front" is the passer's stop
// square, the one it would advance to.
//   PASSER_KING: the Chebyshev distance from our king to the square in front
//     (OWN), and from the enemy king (ENEMY), each in the pair of the
//     passer's rank.
//   PASSER_PATH: an enemy piece on the square in front (BLOCKED); the square
//     in front empty, and either attacked by no enemy piece or king or held
//     by us (SAFE_ADVANCE: see the held squares of the evaluation walk);
//     every square from there to promotion empty and attacked by no enemy
//     piece, pawn or king (SAFE_PATH).
//   PASSER_ROOK: the first piece behind the passer on its file is a rook or a
//     queen of its side (OWN: it supports the advance) or of the enemy's
//     (ENEMY: it attacks the pawn from behind).
constexpr int W_PASSER_KING_OWN     =  0;
constexpr int W_PASSER_KING_ENEMY   = 16;
constexpr int W_PASSER_BLOCKED      =  0;
constexpr int W_PASSER_SAFE_ADVANCE = 16;
constexpr int W_PASSER_SAFE_PATH    = 32;
constexpr int W_PASSER_ROOK_OWN     =  0;
constexpr int W_PASSER_ROOK_ENEMY   = 16;

// Offsets within the threat groups (1.9).
//
// Each enemy piece we attack -- and each enemy pawn we attack that its side
// does not hold -- is scored once, in the row of the cheapest kind of piece
// attacking it: a pawn, else a minor, else a rook, else a queen, else the
// king. Its cell in the row says what it is and whether it is held: its side
// holds its square when it defends the square with a pawn, or at least as
// often as we attack it, counting up to two attacks. A piece attacked by a
// cheaper one is in trouble held or not; a loose one can be taken.
//
// The rows of the pawn, the minor, the rook and the queen share these
// offsets. Use as eval_weights[THREAT_BY_ROOK_START + W_THREAT_MINOR_LOOSE_MG],
// etc. A held pawn has no cell: nothing is at stake, and a pawn against a
// held pawn is pawn structure.
constexpr int W_THREAT_PAWN_LOOSE_MG  =  0;
constexpr int W_THREAT_PAWN_LOOSE_EG  =  1;
constexpr int W_THREAT_MINOR_HELD_MG  =  2;   // minor: a knight or a bishop
constexpr int W_THREAT_MINOR_HELD_EG  =  3;
constexpr int W_THREAT_MINOR_LOOSE_MG =  4;
constexpr int W_THREAT_MINOR_LOOSE_EG =  5;
constexpr int W_THREAT_ROOK_HELD_MG   =  6;
constexpr int W_THREAT_ROOK_HELD_EG   =  7;
constexpr int W_THREAT_ROOK_LOOSE_MG  =  8;
constexpr int W_THREAT_ROOK_LOOSE_EG  =  9;
constexpr int W_THREAT_QUEEN_HELD_MG  = 10;
constexpr int W_THREAT_QUEEN_HELD_EG  = 11;
constexpr int W_THREAT_QUEEN_LOOSE_MG = 12;
constexpr int W_THREAT_QUEEN_LOOSE_EG = 13;

// The king's row: our king can take only what is loose, and an enemy queen
// next to our king would be giving check, so the row has three cells.
// Use as eval_weights[THREAT_BY_KING_START + W_THREAT_KING_ON_PAWN_MG], etc.
constexpr int W_THREAT_KING_ON_PAWN_MG  = 0;
constexpr int W_THREAT_KING_ON_PAWN_EG  = 1;
constexpr int W_THREAT_KING_ON_MINOR_MG = 2;
constexpr int W_THREAT_KING_ON_MINOR_EG = 3;
constexpr int W_THREAT_KING_ON_ROOK_MG  = 4;
constexpr int W_THREAT_KING_ON_ROOK_EG  = 5;

// The THREAT_EXTRA group, each counted for the side that threatens:
//   RESTRICTED: a square the enemy attacks, without an enemy piece on it,
//     that we hold: an enemy piece that moved there would be lost. Per square.
//   KNIGHT_HIT, SLIDER_HIT: a square from which one of our knights -- or one
//     of our bishops or rooks, on the queen's diagonals or on her ranks and
//     files -- would attack an enemy queen: a square that piece reaches now,
//     with none of our pieces on it, that the enemy does not hold. Per
//     square.
//   OVERLOAD: an enemy piece that is the only defender of two or more of the
//     enemy pieces (not pawns) we attack. Per defender.
//   PAWN_PUSH: an enemy piece that one of our pawns would attack after
//     advancing one square, to an empty square no enemy pawn attacks. Per
//     enemy piece.
// Use as eval_weights[THREAT_EXTRA_START + W_THREAT_RESTRICTED_MG], etc.
constexpr int W_THREAT_RESTRICTED_MG = 0;
constexpr int W_THREAT_RESTRICTED_EG = 1;
constexpr int W_THREAT_KNIGHT_HIT_MG = 2;
constexpr int W_THREAT_KNIGHT_HIT_EG = 3;
constexpr int W_THREAT_SLIDER_HIT_MG = 4;
constexpr int W_THREAT_SLIDER_HIT_EG = 5;
constexpr int W_THREAT_OVERLOAD_MG   = 6;
constexpr int W_THREAT_OVERLOAD_EG   = 7;
constexpr int W_THREAT_PAWN_PUSH_MG  = 8;
constexpr int W_THREAT_PAWN_PUSH_EG  = 9;

// Offsets within the COMPLEXITY group, the group of the COMPLEXITY method
// (see WeightMethod, by the WEIGHT_GROUPS table below).
// Use as: eval_weights[COMPLEXITY_START + W_CX_PAWNS_EG], etc.
//
// The complexity adjusts the magnitude of the endgame value by what is left
// on the board to play with: the side ahead in an ending tends to convert
// more often with more pawns, with pawns on both flanks and with no pieces
// left, and less often with few pawns, all on one flank. The terms of each
// side score what that side has; the complexity scores how much the
// difference is likely to count. Each term is a count times a weight, as in
// every group, but only the endgame weight of its pair is read, and the
// products go to one sum for the position, SUM, not to the score; the
// transform below turns SUM into the adjustment. The middlegame weights are
// never read, and stay 0.
//
// The terms, counted for the position, not for a side; a positive weight
// adds to the magnitude of the endgame value, a negative one takes from it:
//   BIAS         1, always: lets the fit move the sum of every position.
//   PAWNS        the pawns on the board, of both sides.
//   FLANKS       1 when pawns, of either side, stand both on the queenside
//                (files a to d) and on the kingside (files e to h).
//   PAWN_ENDING  1 when neither side has a knight, bishop, rook or queen.
//
// The transform (THE COMPLEXITY in eval.cpp): with E the endgame value --
// the endgame pole, every other term in it, plus material, White's view --,
//   adjustment = sign(E) * max(SUM, -|E|)
// added to the endgame pole before the single blend. A positive SUM moves
// the endgame value away from 0, a negative one toward 0 but never past it:
// the value keeps its sign or becomes 0, and a value of 0, which has no
// sign, takes no adjustment. The middlegame pole is left as it is.
constexpr int W_CX_BIAS_MG        = 0;
constexpr int W_CX_BIAS_EG        = 1;
constexpr int W_CX_PAWNS_MG       = 2;
constexpr int W_CX_PAWNS_EG       = 3;
constexpr int W_CX_FLANKS_MG      = 4;
constexpr int W_CX_FLANKS_EG      = 5;
constexpr int W_CX_PAWN_ENDING_MG = 6;
constexpr int W_CX_PAWN_ENDING_EG = 7;
static_assert(W_CX_PAWN_ENDING_EG + 1 == COMPLEXITY_SLOTS,
              "the COMPLEXITY offsets fill the group's slots");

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

// How the weights of a group enter the score.
//   NORMAL  each term adds count * weight to the poles, as it is: the poles
//           are linear in the group's weights, and the trace's count for a
//           slot is White's count minus Black's (EvalTrace::coefficients).
//   SAFETY  each term adds count * weight to a sum of its own, one for each
//           king, and the transform of the group turns each king's sums
//           into a penalty for that king's side (KING_DANGER, above, is the
//           one group of this method). The score is not linear in these
//           weights, and the transform needs each king's sums apart, so the
//           trace keeps the counts of each king (EvalTrace::king_danger),
//           and score_from_trace() applies the transform.
//   COMPLEXITY
//           each term adds count * weight, its endgame weight alone, to one
//           sum for the position, and the transform of the group turns the
//           sum into an adjustment of the endgame pole that depends on the
//           endgame value the other groups and material make (COMPLEXITY,
//           above, is the one group of this method). The trace keeps the
//           counts of the position (EvalTrace::complexity) and its material
//           apart (EvalTrace::material), and score_from_trace() applies the
//           transform.
// The code that applies a transform is written for its group, so two checks
// below tie the column to it: KING_DANGER, and no other group, is SAFETY;
// COMPLEXITY, and no other group, is COMPLEXITY.
enum class WeightMethod { NORMAL, SAFETY, COMPLEXITY };

struct WeightGroup {
    const char* name;       // identifier, also used in banners, rows and labels
    int         start;      // first slot in eval_weights[] (an MG slot, so even)
    int         size;       // number of slots: (MG, EG) pairs, so even
    PieceType   pst_piece;  // piece of a piece-square table; NO_PIECE_TYPE otherwise
    const char* label;      // what the group holds, in one line
    // How the group's weights enter the score: NORMAL unless the row says
    // otherwise.
    WeightMethod method = WeightMethod::NORMAL;
};

inline constexpr WeightGroup WEIGHT_GROUPS[] = {
    { "PAWN_STRUCT",    PAWN_STRUCT_START,     16, NO_PIECE_TYPE,
      "isolated, doubled, backward; exposed isolated/backward; lever; island" },
    { "PASSED_BONUS",   PASSED_BONUS_START,    16, NO_PIECE_TYPE,
      "passed pawn by relative rank; ranks 0 and 7 unreachable, kept at 0" },
    { "PAWN_PHALANX",   PAWN_PHALANX_START,    16, NO_PIECE_TYPE,
      "pawn beside a pawn of its side, by relative rank; 0 and 7 kept at 0" },
    { "PAWN_DEFENDED",  PAWN_DEFENDED_START,   16, NO_PIECE_TYPE,
      "pawn defended by a pawn, by relative rank; 0, 1 and 7 kept at 0" },
    { "PAWN_CANDIDATE", PAWN_CANDIDATE_START,  16, NO_PIECE_TYPE,
      "candidate passer by relative rank; 0, 6 and 7 kept at 0" },
    { "PASSER_KING",    PASSER_KING_START,     32, NO_PIECE_TYPE,
      "passer: own king, enemy king distance to its stop square, by rank" },
    { "PASSER_PATH",    PASSER_PATH_START,     48, NO_PIECE_TYPE,
      "passer: stop square blocked, stop square safe, path safe, by rank" },
    { "PASSER_ROOK",    PASSER_ROOK_START,     32, NO_PIECE_TYPE,
      "passer: rook or queen behind it, its own or the enemy's, by rank" },
    { "MOBILITY_KNIGHT", MOBILITY_KNIGHT_START, 2 * (MOBILITY_MAX_KNIGHT + 1),
      NO_PIECE_TYPE, "knight by number of squares reached, 0 to 8" },
    { "MOBILITY_BISHOP", MOBILITY_BISHOP_START, 2 * (MOBILITY_MAX_BISHOP + 1),
      NO_PIECE_TYPE, "bishop by number of squares reached, 0 to 13" },
    { "MOBILITY_ROOK",   MOBILITY_ROOK_START,   2 * (MOBILITY_MAX_ROOK + 1),
      NO_PIECE_TYPE, "rook by number of squares reached, 0 to 14" },
    { "MOBILITY_QUEEN",  MOBILITY_QUEEN_START,  2 * (MOBILITY_MAX_QUEEN + 1),
      NO_PIECE_TYPE, "queen by number of squares reached, 0 to 27" },
    { "ROOK_BONUSES",   ROOK_BONUSES_START,    12, NO_PIECE_TYPE,
      "rook on open, semi-open file, seventh rank; defending a rook; trapped" },
    { "BISHOP_PAIR",    BISHOP_PAIR_START,      2, NO_PIECE_TYPE,
      "both bishops on the board" },
    { "KNIGHT_OUTPOST", KNIGHT_OUTPOST_START,   4, NO_PIECE_TYPE,
      "knight outpost, reachable and pawn-supported tiers" },
    { "MINOR_PIECES",   MINOR_PIECES_START,    16, NO_PIECE_TYPE,
      "knight to outpost; minor behind/blocking pawn; bishop pawns, diagonal" },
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
    { "KING_DANGER",    KING_DANGER_START,     KING_DANGER_SLOTS, NO_PIECE_TYPE,
      "king zone attackers and attacks, weak ring, checks, pins, flank, files",
      WeightMethod::SAFETY },
    { "TROPISM",        TROPISM_START,         32, NO_PIECE_TYPE,
      "N, B, R, Q distance to the enemy king; buckets 1, 2, 3, 4+" },
    { "SHELTER_STORM",  SHELTER_STORM_START,   48, NO_PIECE_TYPE,
      "pawns in front: shelter, storm free or blocked, by file and distance" },
    { "POSITIONAL2",    POSITIONAL2_START,      6, NO_PIECE_TYPE,
      "tempo; bishop outpost, reachable and pawn-supported" },
    { "THREAT_BY_PAWN",  THREAT_BY_PAWN_START,  14, NO_PIECE_TYPE,
      "cheapest attacker a pawn; loose pawn, held/loose minor, rook, queen" },
    { "THREAT_BY_MINOR", THREAT_BY_MINOR_START, 14, NO_PIECE_TYPE,
      "cheapest attacker a minor; loose pawn, held/loose minor, rook, queen" },
    { "THREAT_BY_ROOK",  THREAT_BY_ROOK_START,  14, NO_PIECE_TYPE,
      "cheapest attacker a rook; loose pawn, held/loose minor, rook, queen" },
    { "THREAT_BY_QUEEN", THREAT_BY_QUEEN_START, 14, NO_PIECE_TYPE,
      "cheapest attacker a queen; loose pawn, held/loose minor, rook, queen" },
    { "THREAT_BY_KING",  THREAT_BY_KING_START,   6, NO_PIECE_TYPE,
      "attacked by our king alone: loose pawn, minor, rook" },
    { "THREAT_EXTRA",    THREAT_EXTRA_START,    10, NO_PIECE_TYPE,
      "restricted squares; queen hits by knights, sliders; overload; push" },
    { "COMPLEXITY",      COMPLEXITY_START,      COMPLEXITY_SLOTS, NO_PIECE_TYPE,
      "bias, pawns, pawns on both flanks, pawn ending; MG slots kept at 0",
      WeightMethod::COMPLEXITY },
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

// True when KING_DANGER is the one group of the SAFETY method. The trace
// keeps the counts of that group alone for each king (EvalTrace), and the
// evaluation applies its transform alone, so a second SAFETY group, or a
// KING_DANGER row of another method, has to fail here until both learn it.
constexpr bool king_danger_is_the_safety_group() {
    for (int g = 0; g < NUM_WEIGHT_GROUPS; g++) {
        const WeightGroup& w = WEIGHT_GROUPS[g];
        const bool safety = (w.method == WeightMethod::SAFETY);
        const bool danger = (w.start == KING_DANGER_START && w.size == KING_DANGER_SLOTS);
        if (safety != danger) return false;
    }
    return true;
}
static_assert(king_danger_is_the_safety_group(),
              "KING_DANGER must be the one group of the SAFETY method");

// True when COMPLEXITY is the one group of the COMPLEXITY method, for the
// same reason: the trace keeps the counts of that group alone for the
// position (EvalTrace), and the evaluation applies its transform alone, so
// a second COMPLEXITY group, or a COMPLEXITY row of another method, has to
// fail here until both learn it.
constexpr bool complexity_is_the_complexity_group() {
    for (int g = 0; g < NUM_WEIGHT_GROUPS; g++) {
        const WeightGroup& w = WEIGHT_GROUPS[g];
        const bool method = (w.method == WeightMethod::COMPLEXITY);
        const bool group  = (w.start == COMPLEXITY_START
                             && w.size == COMPLEXITY_SLOTS);
        if (method != group) return false;
    }
    return true;
}
static_assert(complexity_is_the_complexity_group(),
              "COMPLEXITY must be the one group of the COMPLEXITY method");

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

// A king and pawn against king that the bitbase (kpk.h) says is drawn: the
// factor finish() applies (eval.cpp), in place of endgame_scale()'s. Not 0,
// for the reasons above, and not SCALE_DRAWN's value, so that the "eval"
// command can name each one's reason.
constexpr int SCALE_KPK_DRAWN = 2;

// Passed-pawn bonus is read as eval_weights[PASSED_BONUS_START + rank*2 + 0]
// for the MG value and eval_weights[PASSED_BONUS_START + rank*2 + 1] for EG.
// Ranks are relative to the pawn's owner (0..7): the pawn-structure section
// of the evaluation walk mirrors Black's rank (7 - rank) before indexing.
// PAWN_PHALANX and PAWN_DEFENDED are read the same way, from their own
// starts. No pawn stands on relative rank 0 or 7, so neither table reads
// those pairs, and PAWN_DEFENDED never reads rank 1 either: a pawn there has
// no rank behind it for a defender. Those pairs stay 0. PAWN_CANDIDATE is
// read the same way too; besides ranks 0 and 7 it never reads rank 6, since
// every pawn there is passed: no rank ahead of it can hold an enemy pawn. The
// rows of the PASSER_* groups follow the same rule (see W_PASSER_*).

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
// calibration tool fits its own copy of the parameters -- and three things
// rely on that: the two caches of the evaluation context (EvalContext below),
// whose entries are never cleared; the material and piece-square sums every
// Board keeps (Board::psq), which are right only for the values they were
// added up with; and the packed copy the evaluation adds its terms from, made
// from this array on the first evaluation (eval.cpp).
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
// KING AND PAWN AGAINST KING
// =============================================================================
// The bonus finish() (eval.cpp) adds to a king and pawn against king that
// the bitbase (kpk.h) says is won, for the side with the pawn. Set by hand,
// not tuned (see MOPUP_* above): it lifts the won positions well clear of
// the drawn ones, which SCALE_KPK_DRAWN takes almost to 0, and keeps them
// below the king and queen against king that promoting makes, so that the
// promotion always raises the score.
constexpr Score KPK_WIN_BONUS = 200;

// =============================================================================
// EVALUATION CONTEXT
// =============================================================================
// The state the evaluation keeps from one call to the next: two caches, one
// of pawn structures and one of the kings' pawn terms. It lives here, on the
// evaluation side, because the calibration tool links eval.cpp without the
// search.
//
// Ownership: one context per thread that calls evaluate(). The search owns
// one (search.h) and the UCI layer another, for the fidelity checks of its
// debug commands (uci.h), so the caches are never shared between threads and
// need no locking. A context is large (768 KB): keep it in static or heap
// storage, never as a local variable on a thread's stack.
//
// The contents are written and read only by eval.cpp; callers just hold the
// object and pass it to evaluate().

// One entry of the pawn-structure cache. The cached values are the raw
// White-minus-Black middlegame and endgame poles of the pawn-structure terms
// (see the pawn-structure section of eval.cpp) and each side's passed pawns,
// all of which depend on pawn placement alone -- exactly what
// Board::pawn_hash keys.
//
// The poles are kept packed, as the evaluation adds them (MG + EG * 2^32,
// see PACKED WEIGHTS in eval.cpp): the very integer the computation
// produces, whatever the weights, so a cached value can never differ from a
// computed one. Size: four 8-byte fields, 32 bytes.
struct PawnCacheEntry {
    uint64_t key;        // pawn_hash of the cached structure; 0 = empty slot
    int64_t  poles;      // raw middlegame and endgame poles, packed
    Bitboard passed[2];  // each side's passed pawns, [WHITE] / [BLACK]
};
static_assert(sizeof(PawnCacheEntry) == 32,
              "PawnCacheEntry is expected to occupy exactly 32 bytes");

// One entry of the king-pawn cache. The cached value is the raw
// White-minus-Black middlegame and endgame poles, packed as in the pawn
// cache, of one king's shelter and storm (see the king terms in eval.cpp):
// terms that depend on where the pawns stand and where that king stands,
// and on nothing else. The key is pawn_hash with that king's own
// Zobrist number mixed in -- the piece_square entry of the king on its
// square (board.h) --, so it covers the pawns and the king, and the two
// kings of a position have different keys. Size: two 8-byte fields, 16
// bytes.
struct KingPawnCacheEntry {
    uint64_t key;    // pawn_hash ^ king's piece_square entry; 0 = empty slot
    int64_t  poles;  // raw middlegame and endgame poles, packed
};
static_assert(sizeof(KingPawnCacheEntry) == 16,
              "KingPawnCacheEntry is expected to occupy exactly 16 bytes");

struct EvalContext {
    // 2^14 entries * 32 bytes = 512 KB. A power of two, so the index of a
    // structure is its key masked with PAWN_CACHE_SIZE - 1.
    static constexpr int PAWN_CACHE_BITS = 14;
    static constexpr int PAWN_CACHE_SIZE = 1 << PAWN_CACHE_BITS;

    // 2^14 entries * 16 bytes = 256 KB, indexed the same way by their own
    // key. During a search about nine lookups in ten find their key; half as
    // many entries, or twice as many, move that by about one percentage point.
    static constexpr int KING_PAWN_CACHE_BITS = 14;
    static constexpr int KING_PAWN_CACHE_SIZE = 1 << KING_PAWN_CACHE_BITS;

    // Starts zeroed: key 0 marks an empty slot. That is also the genuine key
    // of a pawnless position, whose pawn terms are exactly (0, 0) with no
    // passed pawns -- the values an empty slot holds -- so the collision is
    // exact, not lucky.
    PawnCacheEntry pawn_cache[PAWN_CACHE_SIZE] = {};

    // Starts zeroed too, key 0 marking an empty slot. Here no position is
    // meant to have key 0: a pawnless one has its king's own number as its
    // key, and none of the 128 king numbers (two colors, 64 squares) is 0;
    // any other position has key 0 only if its pawns' key equals that number
    // -- a collision of Zobrist numbers, the chance every key of the engine
    // takes.
    KingPawnCacheEntry king_pawn_cache[KING_PAWN_CACHE_SIZE] = {};
};

// =============================================================================
// EVALUATION FUNCTION
// =============================================================================

// Evaluate the position and return a score in centipawns from the perspective
// of board.side_to_move. Positive = good for the side to move, negative = bad
// for the side to move. The score combines material, piece-square tables,
// king safety, pawn structure, positional factors, threats, the complexity
// of the position on its endgame part, (in pawnless winning endings) the
// mopup term, and with only the kings and one pawn the bitbase's verdict
// (kpk.h), scaled down for drawish material. Called from search at every
// leaf and at internal nodes that need static evaluation; runs in the hot
// path. `ctx` is the calling thread's evaluation context (see EvalContext
// above).
Score evaluate(const Board& board, EvalContext& ctx);

// =============================================================================
// EVAL TRACE
// =============================================================================
// EvalTrace captures, for a single position, the contribution of every
// tunable feature in a form that external optimisation tooling can consume.
//
// Concept. The evaluation function can be written as
//
//     score = blend( sum_mg(coef_i * weight_i) - danger_mg,
//                    sum_eg(coef_i * weight_i) - danger_eg + complexity )
//           + additional_terms
//
// where each entry of `eval_weights[]` is one slot of a phase pair (MG at
// even indices, EG at odd indices), and `coef_i` is the signed count of how
// many times that slot was added (white contributions counted as positive,
// black contributions as negative) -- for every group of the NORMAL method.
// The danger terms are the penalties of the one SAFETY group, KING_DANGER:
// each king's sums of count * weight over that group's slots, through its
// transform, White's penalty minus Black's (see the KING_DANGER offsets
// above). The complexity is the adjustment of the one COMPLEXITY group: the
// position's sum of count * endgame weight over that group's pairs, through
// its transform, which reads the endgame value -- the endgame pole before
// it, plus material (see the COMPLEXITY offsets above). The
// `additional_terms` cover material, mopup and the KPK bonus, which lie
// outside the tunable array by design.
//
// trace_evaluate() fills out the per-slot count vector `coefficients[]`,
// each king's counts of the KING_DANGER slots (`king_danger[][]`), the
// position's counts of the COMPLEXITY slots (`complexity[]`), the phase_mg
// the blend used, the `additional_score` scalar, the material within it and
// the endgame scale factor. With these and a copy of `eval_weights[]`, any
// external consumer can reconstruct the score evaluate() produced, and --
// more importantly -- can recompute the score under a hypothetical alternate
// weight set without re-running the full evaluate() machinery:
//
//     mg_total  = sum over MG slots of  coefficients[i] * alt_weights[i]
//     eg_total  = sum over EG slots of  coefficients[i] * alt_weights[i]
//     for each king, of side c (a penalty: -= for White's, += for Black's):
//       S       = sum over the pairs p of the group of
//                 king_danger[c][p] * alt_weights[KING_DANGER_START + 2p]
//       T       = the same with alt_weights[KING_DANGER_START + 2p + 1]
//       mg_total -= S * S / KING_DANGER_MG_DIVISOR   (if S > 0)
//       eg_total -= T / KING_DANGER_EG_DIVISOR       (if T > 0)
//     E         = eg_total + material
//     C         = sum over the pairs p of the COMPLEXITY group of
//                 complexity[p] * alt_weights[COMPLEXITY_START + 2p + 1]
//     eg_total += sign(E) * max(C, -|E|)
//     blended   = (mg_total * phase_mg + eg_total * (256 - phase_mg)) / 256
//     score     = (blended + additional_score) * endgame_scale / SCALE_NORMAL
//
// (the danger's divisions rounding down, as their operands are positive;
// sign(E) 0 when E is 0; the scaling only when endgame_scale !=
// SCALE_NORMAL; negate for Black to match evaluate()'s side-to-move
// convention.) E is what endgame_value_from_trace() below returns.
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
// the current position, which exercises the caches of the evaluation context
// (evaluate() uses them, the trace does not) and this reconstruction formula.
//
// Layout of `coefficients`. Indices match `eval_weights[]` slot for slot,
// so coefficients[i] is the count for weights[i]. The MG / EG roles of
// adjacent slots are part of the array layout (see the WEIGHT_GROUPS table
// above) and are the same for both arrays. The slots of the KING_DANGER
// group are always 0 there: their counts are in `king_danger`; and so are
// those of the COMPLEXITY group, whose counts are in `complexity`.

struct EvalTrace {
    // One slot per entry in eval_weights[]. For each weight, this stores
    // the signed contribution count for that weight in the traced position:
    // positive when the feature appears net for White, negative for Black.
    // 0 in every slot of the KING_DANGER and COMPLEXITY groups (see
    // king_danger and complexity below).
    int coefficients[NUM_WEIGHTS];

    // The counts of the KING_DANGER group, the SAFETY method, for each king:
    // king_danger[c][p] is how many times the king of side c had the pair
    // at KING_DANGER_START + 2 * p added to its danger sums. Not White minus
    // Black: [WHITE] is the white king's, [BLACK] the black king's, as the
    // transform needs each king's sums apart. Every count of a king is 0
    // when the gate kept the king out of the group (a gated king has its
    // BIAS count at 1), and a sum of 0 has a penalty of 0, so no consumer
    // needs to know the gate.
    int king_danger[2][KING_DANGER_SLOTS / 2];

    // The counts of the COMPLEXITY group, the COMPLEXITY method:
    // complexity[p] is the count of the pair at COMPLEXITY_START + 2 * p for
    // the position. Not White minus Black: the terms belong to neither side,
    // and the transform gives the sum the sign of the endgame value. Only
    // the endgame weights of the pairs are read.
    int complexity[COMPLEXITY_SLOTS / 2];

    // The phase blend weight used when the trace was generated. The
    // coefficients are stored unblended (raw counts); the consumer applies
    // the blend at reconstruction time. Range 0..256, same convention as
    // game_phase() internally.
    int phase_mg;

    // Score contribution from the terms that are NOT in eval_weights[]:
    // material, mopup and the KPK bonus. Exact integers, outside the blend
    // -- nothing in it is blended. From White's perspective: positive if it
    // helps White. The final sign-flip for side to move is the caller's
    // responsibility, just as it is in evaluate().
    Score additional_score;

    // The material within additional_score: PIECE_VALUE summed over White's
    // pieces minus Black's. The complexity's transform reads it, with the
    // endgame pole, as the endgame value; it reaches the score through
    // additional_score alone.
    Score material;

    // Endgame scale factor in effect for this position (SCALE_NORMAL when
    // no drawish signature matched). Recorded here rather than recomputed
    // by the consumer so score_from_trace() needs no board. Like the mopup
    // contribution above, it is decided at trace time using the live
    // weights; a consumer plugging in a different weight set inherits that
    // decision, which is the same approximation mopup already makes. The
    // bitbase's verdict on a king and pawn against king -- the KPK bonus
    // above, or SCALE_KPK_DRAWN here -- reads no weight at all.
    int endgame_scale;
};

// Fill `trace` with the coefficient vector and additional-score contribution
// for `board`. Runs the same walk as evaluate(), with a recorder that counts
// how many times each weight is added instead of only adding it. Never
// touches a cache, so several threads may call it at once (the calibration
// tool does). Not in the search hot path; called from the UCI "trace" command
// and from external tooling that links against Facon.
void trace_evaluate(const Board& board, EvalTrace& trace);

// Compute the score implied by a (coefficients, king danger counts,
// complexity counts, phase, additional, material, scale) trace under a given
// weight set, by the reconstruction formula above. Returns the same value
// evaluate() would return for the position the trace came from, when called
// with `weights` equal to `eval_weights`. Provided as a building block so
// tooling that loads its own alternate weight set can reuse the engine's
// blending logic exactly.
//
// Convention: result is from `side_to_move`'s perspective, just like
// evaluate(). The trace itself does not know the side to move; the caller
// passes it as a parameter.
Score score_from_trace(const EvalTrace& trace,
                       const int*       weights,
                       Color            side_to_move);

// The endgame value of the position a trace came from, under a given weight
// set: E of the reconstruction formula above -- the endgame pole, the king
// danger in it and the complexity not yet, plus material --, from White's
// perspective. It is the value the complexity's transform adjusts; with
// `weights` equal to `eval_weights`, the value evaluate() adjusted. Provided
// for tooling that models the transform itself, as score_from_trace() is
// for the whole score.
int endgame_value_from_trace(const EvalTrace& trace, const int* weights);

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

// What the king and pawn against king bitbase (kpk.h) made of the position.
// Decided by the walk, like the mopup, and recorded for the printout.
enum class KpkStatus {
    NOT_KPK,  // more on the board than the kings and one pawn
    WIN,      // the side with the pawn wins: KPK_WIN_BONUS
    DRAW      // drawn: the endgame scale SCALE_KPK_DRAWN
};

struct EvalBreakdown {
    // The phase blend weight of the position (0..256, as in EvalTrace).
    int phase_mg;

    // Raw middlegame and endgame poles of every weight group, per side:
    // [group][WHITE] and [group][BLACK], indexed like WEIGHT_GROUPS. Each
    // side's values are from that side's own point of view (positive = good
    // for that side); White's contribution to the score is
    // mg[g][WHITE] - mg[g][BLACK] (and likewise for eg), blended once. The
    // KING_DANGER row holds each side's penalty, negated: what the
    // transform made of the sums below. The COMPLEXITY row holds the
    // complexity's adjustment, below, on the endgame pole: in White's column
    // when it is positive, negated in Black's when it is negative -- with
    // the side it helps, so that White's minus Black's is the adjustment.
    int mg[NUM_WEIGHT_GROUPS][2];
    int eg[NUM_WEIGHT_GROUPS][2];

    // Each king's danger, [WHITE] and [BLACK]: whether the gate let the king
    // into the KING_DANGER group, and its middlegame and endgame sums before
    // the transform (0 when it did not).
    bool danger_gated[2];
    int  danger_mg[2];
    int  danger_eg[2];

    // The complexity of the position: the endgame value its transform
    // adjusted (the endgame pole before the adjustment plus material,
    // White's view), the sum of its terms, and the adjustment.
    int complexity_value;
    int complexity_sum;
    int complexity_adjust;

    // PIECE_VALUE sum of each side's pieces, [WHITE] and [BLACK].
    Score material[2];

    // The mopup bonus from White's perspective (0 unless APPLIED), and why.
    Score       mopup;
    MopupStatus mopup_status;

    // The KPK bonus from White's perspective (0 unless WIN), and the
    // bitbase's verdict.
    Score     kpk;
    KpkStatus kpk_status;

    // Endgame scale factor in effect (SCALE_NORMAL when none applies).
    int endgame_scale;
};

// Fill `out` with the breakdown of `board`. Like trace_evaluate(), it never
// touches a cache. Not in the search hot path.
void breakdown_evaluate(const Board& board, EvalBreakdown& out);

// The score a breakdown adds up to, from `side_to_move`'s perspective:
// the summed group poles blended once, plus material, mopup and the KPK
// bonus, scaled, then signed for the side to move -- the expression
// evaluate() applies, so the "eval" command can check its own total against
// evaluate().
Score score_from_breakdown(const EvalBreakdown& breakdown, Color side_to_move);
