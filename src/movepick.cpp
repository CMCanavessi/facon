// =============================================================================
// Last modified: 2026-12-07 11:50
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
//
// Facon 1.9 -- Vaina
//   - see() becomes see_ge(): instead of the value of a capture's exchange,
//     whether it reaches a threshold -- the question the pickers ask, with
//     0. It follows the same exchange and answers as soon as the answer is
//     settled, which for that question is exact, whatever the threshold:
//     the same verdict for every capture, in fewer steps. Nothing used the
//     value itself, so see() is gone.
//   - usable_quiet() hands a castling move straight to is_pseudo_legal().
//     In Chess960 the square the king lands on may hold its castling rook,
//     and the test that turns a move to an occupied square away, which
//     came first, would refuse a castling killer or countermove that is
//     legal there.
// =============================================================================

#include "movepick.h"
#include "eval.h"       // PIECE_VALUE -- the exchange values SEE and the
                        // good/bad capture test work with
#include <utility>      // std::swap -- the lazy selection

// =============================================================================
// STATIC EXCHANGE EVALUATION (SEE)
// =============================================================================
// see_ge() answers whether the capture sequence that move m starts on its
// destination square gains the side making m at least `threshold`: both
// sides recapture with their least valuable piece, and each is free to stop
// when going on would cost it.
//
// The balance after each capture. Write T0 for what the side making m (us)
// has gained once m is played, T1 for the balance after the first
// recapture, T2 after ours, and so on: each capture adds the value of the
// piece it takes when it is ours and subtracts it when it is theirs. After
// any capture, the side to answer recaptures only if that is better for it
// than stopping, so the exchange is worth
//
//     min(T0, max(T1, min(T2, max(T3, ...))))
//
// -- after our captures the opponent picks the lower of stopping and going
// on, after theirs we pick the higher -- down to the last capture that can
// be made. Comparing that with the threshold needs no value: min(a, b) >= t
// is "a >= t and b >= t", max(a, b) >= t is "a >= t or b >= t". So the
// answer is settled on the way:
//   - after one of our captures, a balance below the threshold answers no:
//     the opponent stops there;
//   - after one of theirs, a balance at or above it answers yes: we stop
//     there;
//   - when the side to recapture has nothing left, the answer is whether we
//     made the last capture -- we got there only with a balance at or above
//     the threshold, they only with one below it.
// The answer is exactly the one the whole exchange, followed to its end and
// propagated back, would give; only the captures after the deciding one are
// never looked at.
//
// The sequence: the moving piece leaves its square, which may uncover a
// slider behind it; then the side to recapture takes with its cheapest
// attacker, that piece leaves its square in turn, and the attackers of the
// target are recomputed from the occupancy, so sliders lined up behind come
// into play (x-rays). A king takes only when the other side has no attacker
// left there (see the guard below).
//
// Used by the pickers to tell good captures from bad ones (see
// holds_material() below): MovePicker defers a losing capture until after
// the quiet moves, CapturePicker drops it -- quiescence search and ProbCut
// never search a capture that loses material.

bool see_ge(const Board& board, Move m, int threshold) {
    const Square from = from_sq(m);
    const Square to   = to_sq(m);

    // T0, and the piece left standing on the target square: the one the
    // first recapture would take.
    PieceType on_target = type_of(board.piece_at(from));
    int balance;
    if (move_type(m) == EN_PASSANT) {
        balance = PIECE_VALUE[PAWN];
    } else if (move_type(m) == PROMOTION) {
        const Piece victim = board.piece_at(to);
        balance = (victim != NO_PIECE ? PIECE_VALUE[type_of(victim)] : 0)
                + PIECE_VALUE[promotion_type(m)] - PIECE_VALUE[PAWN];
        on_target = promotion_type(m);
    } else {
        const Piece victim = board.piece_at(to);
        if (victim == NO_PIECE) return 0 >= threshold;  // nothing to exchange
        balance = PIECE_VALUE[type_of(victim)];
    }

    // From here on the balance is counted from the threshold, so the two
    // questions above become "is it negative?" and "is it not?". Below the
    // threshold already: no, whether anyone recaptures or not.
    balance -= threshold;
    if (balance < 0) return false;

    // The occupancy without the moving piece -- and, en passant, without
    // the pawn it takes, which is not on the target square -- and every
    // piece of either side attacking the target through it.
    Bitboard occ = board.occupancy() ^ (1ULL << from);
    if (move_type(m) == EN_PASSANT) {
        const Square ep_captured = (board.side_to_move == WHITE)
                                 ? Square(to - 8) : Square(to + 8);
        occ ^= (1ULL << ep_captured);
    }
    Bitboard attackers = board.all_attackers_to(to, occ) & occ;

    Color side      = ~board.side_to_move;  // the opponent recaptures first
    bool  ours_last = true;                 // we made the latest capture

    while (true) {
        const Bitboard side_attackers = attackers & board.by_color[side];
        if (!side_attackers) break;

        // The cheapest attacker (PAWN < KNIGHT < BISHOP < ROOK < QUEEN <
        // KING). The cheapest-first order is what makes the exchange optimal:
        // a side always recaptures with its least valuable piece, to risk as
        // little as it can on the next recapture.
        PieceType pt;
        for (pt = PAWN; pt <= KING; pt = PieceType(pt + 1)) {
            if (side_attackers & board.pieces[pt]) break;
        }

        // King-capture legality guard. A king may capture on the target
        // square ONLY if the opposing side has no remaining attacker there:
        // capturing into a defended square would move the king into check,
        // which is illegal. The loop above selects the king only when it is
        // this side's sole remaining attacker (every cheaper piece type was
        // already exhausted), so if the opponent still attacks the square,
        // no recapture can happen and the exchange ends here, with no king
        // capture counted.
        //
        // Without this guard the exchange wrongly lets the king recapture
        // into a defended square, and since PIECE_VALUE[KING] is 0 the
        // phantom capture makes the original move look like a loss.
        // Concrete example: White Re2 (with Re1 behind it as an x-ray
        // defender) takes a black pawn on e5 defended only by the black king
        // on e6. White wins the pawn cleanly, +100, since Kxe5 is illegal --
        // e5 stays covered by Re1. Without the guard the exchange would go
        // on Kxe5, Rxe5 and come out at -400, as if White lost the rook:
        // the capture would be ordered as a losing one and, worse, pruned in
        // quiescence, leaving the engine blind to a sound tactic.
        //
        // Like all simple exchange evaluation, this still ignores pins (a
        // pinned defender is treated as a real defender even when it cannot
        // legally recapture).
        if (pt == KING && (attackers & board.by_color[~side]))
            break;

        // The capture: the piece on the target is lost to the side that
        // stood there -- ours when we made the latest capture, theirs
        // otherwise.
        balance = ours_last ? balance - PIECE_VALUE[on_target]
                            : balance + PIECE_VALUE[on_target];
        ours_last = !ours_last;

        // The two settled cases (see above): after our capture the opponent
        // can stop us short of the threshold; after theirs we can stop at
        // or above it.
        if (ours_last) {
            if (balance < 0) return false;
        } else {
            if (balance >= 0) return true;
        }

        on_target = pt;

        // The capturing piece leaves its square (x-ray discovery), and the
        // attackers are recomputed with the new occupancy.
        occ ^= (1ULL << lsb(side_attackers & board.pieces[pt]));
        attackers = board.all_attackers_to(to, occ) & occ;

        side = ~side;
    }

    // The side to recapture has no (legal) capture left, so the exchange
    // ends with the latest capture. The loop has already answered for every
    // capture of ours that left the balance below the threshold and every
    // one of theirs that left it at or above, so the latest left it at or
    // above when it was ours (yes) and below when it was theirs (no).
    return ours_last;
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
// SEE decides: good when the exchange comes out level or better, a
// threshold of 0.
static bool holds_material(const Board& board, Move m) {
    Piece victim = board.piece_at(to_sq(m));
    if (victim == NO_PIECE) return true;  // en passant or a quiet queen promotion
    PieceType att = type_of(board.piece_at(from_sq(m)));
    if (PIECE_VALUE[att] <= PIECE_VALUE[type_of(victim)]) return true;
    return see_ge(board, m, 0);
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
    // Castling goes straight to the full test, which covers all its rules
    // (in check, none). The test below would not do for it: in Chess960
    // the square the king lands on may hold its castling rook.
    if (move_type(m) == CASTLING) return is_pseudo_legal(board_, m);
    if (board_.piece_at(to_sq(m)) != NO_PIECE) return false;
    if (move_type(m) != NORMAL) return false;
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
