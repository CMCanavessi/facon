// =============================================================================
// Last modified: 2026-10-16 15:24
// movepick.cpp -- Move pickers and static exchange evaluation
//
// The pickers (see movepick.h for the stages and the order they produce)
// and the two measures they apply to captures: MVV-LVA, the table that
// orders them, and SEE, the static exchange evaluation that tells a capture
// that loses material from one that does not.
//
// Facon 1.8 -- Cabo
//   - New file: MovePicker and CapturePicker, which replace the scoring and
//     sorting of the whole move list that search.cpp did at every node.
//   - see() and the MVV-LVA table moved here from search.cpp: see()
//     unchanged (no longer static: movepick.h declares it), the table with
//     the same values, now constexpr so that a static_assert can check that
//     its scores fit the packed capture entries.
//   - The capture stages keep each move's score packed above the move's
//     bits, so CapturePicker needs no score array: its frame -- one per
//     quiescence ply -- is half what a separate array would make it.
//   - Check evasions: in check, MovePicker generates each stage with the
//     evasion mask and accepts a killer or the countermove only if it is a
//     king move or lands on the mask.
//   - The quiet filter of skip_quiets(): every quiet move, only those that
//     give check, or none. The killers and the countermove pass through it
//     (wanted_quiet()); the quiet stage applies it as it is generated, and
//     a skip_quiets() that arrives during that stage narrows the moves it
//     still holds (keep_only_checks()). The check information is computed
//     on the first gives_check() of a picker (init_check_info()).
//   - see() follows the exchange to its end. It used to stop as soon as one
//     side was sure to come out ahead, which kept the sign -- all the
//     pickers read -- but could leave the amount off by up to a piece.
// =============================================================================

#include "movepick.h"
#include "eval.h"       // PIECE_VALUE -- the exchange values SEE and the
                        // good/bad capture test work with
#include <algorithm>    // std::max -- SEE's backward propagation
#include <utility>      // std::swap -- the lazy selection

// =============================================================================
// STATIC EXCHANGE EVALUATION (SEE)
// =============================================================================
// Evaluates a capture by simulating the full exchange sequence on the target
// square. Returns the material gain (positive) or loss (negative) from the
// perspective of the side making the initial capture.
//
// Algorithm:
//   1. Record the initial capture value in gain[0].
//   2. Remove the moving piece from occupancy (may reveal x-ray attackers).
//   3. Find the cheapest attacker of the defending side on the target square.
//   4. gain[d] = value_of_piece_just_captured - gain[d-1]  (negamax-style).
//   5. Remove attacker, recompute attackers, switch sides. Repeat until the
//      side to capture has no legal recapture left.
//   6. Propagate backwards: at each step, the side can choose NOT to recapture
//      if it would make them worse off.
//
// The sequence is followed to its end, every capture counted, so the value
// is exact and not just its sign. Stopping as soon as one side is sure to
// come out ahead would settle the sign but could leave the amount off by
// up to a piece: a queen that takes a pawn defended by a knight, with a
// pawn of its own to take the knight back, loses 480 -- a queen for a pawn
// and a knight --, not 800.
//
// Used by the pickers to tell good captures from bad ones (see
// holds_material() below): MovePicker defers a losing capture until after
// the quiet moves, CapturePicker drops it -- quiescence search and ProbCut
// never search a capture that loses material.

int see(const Board& board, Move m) {
    Square from = from_sq(m);
    Square to   = to_sq(m);

    // Determine the initial capture value and attacker piece type
    int gain[64];
    int d = 0;

    PieceType attacker_type = type_of(board.piece_at(from));

    if (move_type(m) == EN_PASSANT) {
        gain[d] = PIECE_VALUE[PAWN];
    } else if (move_type(m) == PROMOTION) {
        Piece victim = board.piece_at(to);
        gain[d] = (victim != NO_PIECE ? PIECE_VALUE[type_of(victim)] : 0)
                + PIECE_VALUE[promotion_type(m)] - PIECE_VALUE[PAWN];
        attacker_type = promotion_type(m);
    } else {
        Piece victim = board.piece_at(to);
        if (victim == NO_PIECE) return 0;
        gain[d] = PIECE_VALUE[type_of(victim)];
    }

    // Build occupancy with the moving piece removed from its origin
    Bitboard occ = board.occupancy();
    occ ^= (1ULL << from);

    // For en passant, also remove the captured pawn from occupancy
    if (move_type(m) == EN_PASSANT) {
        Square ep_captured = (board.side_to_move == WHITE)
                           ? Square(to - 8) : Square(to + 8);
        occ ^= (1ULL << ep_captured);
    }

    // Get all attackers to the target square with updated occupancy
    Bitboard attackers = board.all_attackers_to(to, occ) & occ;

    // The opponent recaptures first
    Color side = ~board.side_to_move;

    while (true) {
        d++;

        // Find attackers belonging to the current side
        Bitboard side_attackers = attackers & board.by_color[side];
        if (!side_attackers) break;

        // Find the cheapest attacker (PAWN < KNIGHT < BISHOP < ROOK < QUEEN < KING).
        // The cheapest-first order is what makes the exchange optimal: a side
        // always recaptures with its least valuable piece to minimize what it
        // risks losing on the next recapture.
        PieceType pt;
        for (pt = PAWN; pt <= KING; pt = PieceType(pt + 1)) {
            if (side_attackers & board.pieces[pt]) break;
        }

        // King-capture legality guard.
        // A king may capture on the target square ONLY if the opposing side has
        // no remaining attacker there: capturing into a defended square would
        // move the king into check, which is illegal. The cheapest-attacker
        // loop above selects the king only when it is this side's sole
        // remaining attacker (every cheaper piece type was already exhausted),
        // so reaching this point with pt == KING means the king is the only
        // piece that could perform this recapture. If the opponent still
        // attacks the square, that recapture cannot happen and the exchange
        // ends here -- with no king capture counted.
        //
        // Without this guard the swap-off wrongly lets the king recapture into
        // a defended square. Because PIECE_VALUE[KING] is 0, the phantom king
        // capture then produces a spuriously negative SEE for the original
        // move. Concrete example: White Re2 (with Re1 behind it as an x-ray
        // defender) takes a black pawn on e5 defended only by the black king on
        // e6. The real value is +100 (White wins the pawn cleanly, since Kxe5
        // is illegal -- e5 stays covered by Re1). Without the guard SEE assumes
        // Kxe5, then Rxe5, and reports -400 (as if White loses the rook). That
        // wrong negative would order the capture as a losing capture and, worse,
        // prune it in quiescence -- making the engine blind to a sound tactic.
        // The guard yields the correct +100.
        //
        // Break safety: d was incremented at the top of this iteration but
        // gain[d] has NOT been written yet. The backward-propagation loop below
        // starts with `--d`, so it reads gain[d-1] downward and never touches
        // the unwritten gain[d]. Breaking here is therefore safe and leaves
        // gain[] consistent.
        //
        // Like all simple SEE, this still ignores pins (a pinned defender is
        // treated as a real defender even when it cannot legally recapture).
        // Pin-awareness is a separate, larger approximation not addressed here.
        if (pt == KING && (attackers & board.by_color[~side]))
            break;

        // Negamax gain: the value of the piece we just captured minus what the
        // previous side stood to gain. Subtracting the previous gain expresses
        // the alternating nature of the exchange (each capture is a response to
        // the last), so a positive gain[d] means this recapture is favorable
        // for the side to move at this step.
        gain[d] = PIECE_VALUE[attacker_type] - gain[d - 1];

        // No early stop once a side is sure to come out ahead: that would
        // keep the sign but leave this capture out of the backward pass
        // below, and with it the exact amount (see the comment above).

        attacker_type = pt;

        // Remove the cheapest attacker from occupancy (x-ray discovery)
        occ ^= (1ULL << lsb(side_attackers & board.pieces[pt]));

        // Recompute attackers with the new occupancy
        attackers = board.all_attackers_to(to, occ) & occ;

        side = ~side;
    }

    // Propagate backwards: at each ply, the capturing side chooses the best
    // option between capturing (gain[d]) and not capturing (-gain[d-1]).
    while (--d) {
        gain[d - 1] = -std::max(-gain[d - 1], gain[d]);
    }

    return gain[0];
}

// =============================================================================
// CAPTURE SCORES
// =============================================================================

// MVV-LVA table indexed by [attacker piece type][victim piece type].
// Higher value = search this capture first.
// Example: PxQ (pawn captures queen) scores 505, QxP scores 101.
// The victim decides the hundreds (the most valuable victim first), the
// attacker breaks ties (the least valuable attacker first).
static constexpr int MVV_LVA[7][7] = {
    // victim:    x    P    N    B    R    Q    K
    {  0,   0,   0,   0,   0,   0,   0  },  // attacker: none
    {  0, 105, 205, 305, 405, 505, 605  },  // attacker: P
    {  0, 104, 204, 304, 404, 504, 604  },  // attacker: N
    {  0, 103, 203, 303, 403, 503, 603  },  // attacker: B
    {  0, 102, 202, 302, 402, 502, 602  },  // attacker: R
    {  0, 101, 201, 301, 401, 501, 601  },  // attacker: Q
    {  0, 100, 200, 300, 400, 500, 600  },  // attacker: K
};

// Score of a quiet queen promotion among the captures: below the lowest
// capture score (100, king takes pawn), so the promotions come after every
// capture -- the place they always had in the ordering.
constexpr int QUIET_PROMOTION_SCORE = 50;

// The ordering score of a move of the capture stage: its MVV-LVA entry. En
// passant takes a pawn whose square is empty, so its victim is set to a
// pawn explicitly; a capturing promotion is scored as the pawn's capture.
// A quiet queen promotion has no victim: QUIET_PROMOTION_SCORE.
static int capture_score(const Board& board, Move m) {
    Piece victim = board.piece_at(to_sq(m));
    if (victim == NO_PIECE && move_type(m) != EN_PASSANT)
        return QUIET_PROMOTION_SCORE;
    PieceType vic = (move_type(m) == EN_PASSANT) ? PAWN : type_of(victim);
    return MVV_LVA[type_of(board.piece_at(from_sq(m)))][vic];
}

// True when the move of the capture stage does not lose material: a good
// capture, as opposed to a bad one. A capture whose attacker is worth no
// more than its victim (PxN, NxB, RxR...) cannot lose material -- even if
// the attacker is recaptured, the trade is even or better -- so it is good
// without computing SEE; so are en passant (pawn for pawn), capturing
// promotions (the attacker is a pawn) and quiet queen promotions. Otherwise
// SEE decides: good when the exchange comes out level or better.
static bool holds_material(const Board& board, Move m) {
    Piece victim = board.piece_at(to_sq(m));
    if (victim == NO_PIECE) return true;  // en passant or a quiet queen promotion
    PieceType att = type_of(board.piece_at(from_sq(m)));
    if (PIECE_VALUE[att] <= PIECE_VALUE[type_of(victim)]) return true;
    return see(board, m) >= 0;
}

// =============================================================================
// PACKED CAPTURE ENTRIES
// =============================================================================
// The capture stages order by capture_score() alone: 50 to 605, never
// negative. A move uses only bits 0..15 of its 32 (types.h), so each
// capture is stored with its score above those bits -- (score << 16) |
// move -- and the entries compare exactly as their scores do, the move's
// own encoding breaking ties. No score array is needed beside the list
// (see CapturePicker in movepick.h).

// Where the score starts in a packed entry, and the mask that recovers the
// move from it.
constexpr int  CAPTURE_SCORE_SHIFT = 16;
constexpr Move PACKED_MOVE_MASK    = (Move(1) << CAPTURE_SCORE_SHIFT) - 1;

// The largest capture score (pawn takes king, which the generator would
// produce only in an impossible position) must fit above the move bits.
static_assert(MVV_LVA[PAWN][KING] < (1 << (32 - CAPTURE_SCORE_SHIFT)),
              "a capture score must fit in the bits above the move");

// Packs the moves of [begin, end) with their capture scores, in place.
static void pack_capture_scores(const Board& board, Move* moves,
                                int begin, int end) {
    for (int i = begin; i < end; i++)
        moves[i] |= Move(capture_score(board, moves[i])) << CAPTURE_SCORE_SHIFT;
}

// =============================================================================
// LAZY SELECTION
// =============================================================================
// Each picks the best remaining move of [cur, end), swaps it to position cur
// and returns it, advancing cur past it: one step of a selection sort, so
// the moves are ordered only as far as they are handed out.

// Captures, as packed entries: the highest score first and, on equal
// scores, the higher move encoding. Returns the move unpacked.
static Move select_best_capture(Move* entries, int& cur, int end) {
    int best = cur;
    for (int i = cur + 1; i < end; i++)
        if (entries[i] > entries[best]) best = i;
    std::swap(entries[cur], entries[best]);
    return entries[cur++] & PACKED_MOVE_MASK;
}

// Quiet moves, by the parallel score array: the highest score first and,
// on equal scores, the first one found.
static Move select_best_quiet(Move* moves, int* scores, int& cur, int end) {
    int best = cur;
    for (int i = cur + 1; i < end; i++)
        if (scores[i] > scores[best]) best = i;
    std::swap(moves[cur], moves[best]);
    std::swap(scores[cur], scores[best]);
    return moves[cur++];
}

// =============================================================================
// MOVE PICKER
// =============================================================================

MovePicker::MovePicker(const Board& board, bool in_check, Move tt_move,
                       Move killer1, Move killer2, Move countermove,
                       const int (*butterfly)[64], const int (*ch_row)[64])
    : board_(board), butterfly_(butterfly), ch_row_(ch_row),
      evasion_mask_(in_check ? evasion_targets(board) : ALL_SQUARES),
      tt_move_(tt_move), killer1_(killer1), killer2_(killer2),
      countermove_(countermove) {
    // The caller's part of the contract (see movepick.h): a TT move that
    // is not pseudo-legal here would be made on the board as it is, and
    // in_check must be the truth -- evasion_targets() requires a check, and
    // in check the full stages would only cost time.
    assert(tt_move == MOVE_NONE || is_pseudo_legal(board, tt_move));
    assert(in_check == board.in_check());
}

bool MovePicker::usable_quiet(Move m) const {
    // The cheap tests first, so that is_pseudo_legal() runs only for a move
    // that can still be a quiet move here.
    if (m == MOVE_NONE || m == tt_move_) return false;
    if (board_.piece_at(to_sq(m)) != NO_PIECE) return false;
    if (move_type(m) != NORMAL && move_type(m) != CASTLING) return false;
    // In check, an evasion: a move from the king's square, or one that
    // lands on the mask. Out of check the mask holds every square.
    if (   !(square_bb(to_sq(m)) & evasion_mask_)
        && from_sq(m) != board_.king_square(board_.side_to_move))
        return false;
    return is_pseudo_legal(board_, m);
}

bool MovePicker::wanted_quiet(Move m) {
    // gives_check() needs a pseudo-legal move, so it comes last.
    if (quiet_filter_ == NO_QUIETS || !usable_quiet(m))
        return false;
    return quiet_filter_ == ALL_QUIETS || gives_check(m);
}

void MovePicker::keep_only_checks() {
    int kept = cur_;
    for (int i = cur_; i < end_; i++) {
        if (!gives_check(list_.moves[i]))
            continue;
        list_.moves[kept] = list_.moves[i];
        scores_[kept]     = scores_[i];
        kept++;
    }
    end_ = kept;
}

[[gnu::noinline]] void MovePicker::init_check_info() {
    check_info_       = check_info(board_);
    check_info_ready_ = true;
}

void MovePicker::skip_quiets(bool keep_checks) {
    const QuietFilter filter = keep_checks ? QUIET_CHECKS : NO_QUIETS;
    if (filter <= quiet_filter_)
        return;  // already as narrow, or narrower
    quiet_filter_ = filter;
    // During the quiet stage its moves still to hand out are narrowed here,
    // at once. The stages not yet reached apply the filter themselves, and
    // after the quiet stage there is no quiet move left to narrow.
    if (stage_ == QUIETS) {
        if (filter == NO_QUIETS)
            end_ = cur_;
        else
            keep_only_checks();
    }
}

Move MovePicker::next() {
    switch (stage_) {

    case TT_MOVE:
        stage_ = CAPTURES_INIT;
        if (tt_move_ != MOVE_NONE)
            return tt_move_;
        [[fallthrough]];

    case CAPTURES_INIT:
        generate_captures(board_, list_, evasion_mask_);
        end_ = list_.count;
        pack_capture_scores(board_, list_.moves, 0, end_);
        stage_ = GOOD_CAPTURES;
        [[fallthrough]];

    case GOOD_CAPTURES:
        while (cur_ < end_) {
            Move m = select_best_capture(list_.moves, cur_, end_);
            if (m == tt_move_) continue;  // already handed out
            if (!holds_material(board_, m)) {
                // A bad capture: kept, unpacked, for after the quiet
                // moves, at the end of the bad captures found so far. The
                // slots from end_bad_ to cur_ hold moves already dealt with
                // (handed out, or moved down as bad captures) and this one
                // took a slot among them, so end_bad_ < cur_ and the write
                // overwrites nothing still to be considered. The order of
                // discovery is the selection order, and stage BAD_CAPTURES
                // keeps it.
                list_.moves[end_bad_++] = m;
                continue;
            }
            return m;
        }
        stage_ = KILLER_1;
        [[fallthrough]];

    case KILLER_1:
        stage_ = KILLER_2;
        if (wanted_quiet(killer1_))
            return killer1_;
        killer1_ = MOVE_NONE;  // not handed out: the quiet stage must not skip it
        [[fallthrough]];

    case KILLER_2:
        stage_ = COUNTERMOVE;
        if (killer2_ != killer1_ && wanted_quiet(killer2_))
            return killer2_;
        killer2_ = MOVE_NONE;
        [[fallthrough]];

    case COUNTERMOVE:
        stage_ = QUIETS_INIT;
        if (   countermove_ != killer1_ && countermove_ != killer2_
            && wanted_quiet(countermove_))
            return countermove_;
        countermove_ = MOVE_NONE;
        [[fallthrough]];

    case QUIETS_INIT:
        // The quiet moves go after the bad captures, over the good captures
        // already handed out. When the caller wants no quiet move there is
        // nothing to generate; when it wants only the checks, the others
        // are dropped once scored.
        cur_ = end_ = end_bad_;
        if (quiet_filter_ != NO_QUIETS) {
            list_.count = end_bad_;
            generate_quiets(board_, list_, evasion_mask_);
            end_ = list_.count;
            // History score: the butterfly entry of the move's squares plus,
            // when there is a previous move, the continuation-history entry
            // of this piece reaching this square in reply to it. Both tables
            // hold values in [-HISTORY_MAX, HISTORY_MAX] (search.h), so the
            // sum fits an int with room to spare. Read now, when the stage
            // begins: the searches of the earlier moves at this node have
            // already updated the tables.
            for (int i = cur_; i < end_; i++) {
                Move   m    = list_.moves[i];
                Square from = from_sq(m);
                Square to   = to_sq(m);
                int    h    = butterfly_[from][to];
                if (ch_row_ != nullptr)
                    h += ch_row_[board_.piece_at(from)][to];
                scores_[i] = h;
            }
            if (quiet_filter_ == QUIET_CHECKS)
                keep_only_checks();
        }
        stage_ = QUIETS;
        [[fallthrough]];

    case QUIETS:
        // A skip_quiets() that arrives between two calls of this stage
        // narrows [cur_, end_) itself, so every move left here is wanted.
        while (cur_ < end_) {
            Move m = select_best_quiet(list_.moves, scores_, cur_, end_);
            if (   m == tt_move_ || m == killer1_ || m == killer2_
                || m == countermove_)
                continue;  // already handed out
            return m;
        }
        cur_ = 0;
        end_ = end_bad_;
        stage_ = BAD_CAPTURES;
        [[fallthrough]];

    case BAD_CAPTURES:
        if (cur_ < end_)
            return list_.moves[cur_++];
        stage_ = UNDERPROMOTIONS_INIT;
        [[fallthrough]];

    case UNDERPROMOTIONS_INIT:
        // Everything before has been handed out: the list starts over.
        list_.count = 0;
        generate_underpromotions(board_, list_, evasion_mask_);
        cur_ = 0;
        end_ = list_.count;
        stage_ = UNDERPROMOTIONS;
        [[fallthrough]];

    case UNDERPROMOTIONS:
        while (cur_ < end_) {
            Move m = list_.moves[cur_++];
            if (m == tt_move_) continue;  // already handed out
            return m;
        }
        stage_ = DONE;
        [[fallthrough]];

    case DONE:
        break;
    }
    return MOVE_NONE;
}

// =============================================================================
// CAPTURE PICKER
// =============================================================================

CapturePicker::CapturePicker(const Board& board) : board_(board) {
    assert(!board.in_check());  // see movepick.h
    generate_captures(board_, list_);
    pack_capture_scores(board_, list_.moves, 0, list_.count);
}

Move CapturePicker::next() {
    while (cur_ < list_.count) {
        Move m = select_best_capture(list_.moves, cur_, list_.count);
        if (holds_material(board_, m))
            return m;
        // A losing capture: dropped (see movepick.h).
    }
    return MOVE_NONE;
}
