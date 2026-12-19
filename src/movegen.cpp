// =============================================================================
// Last modified: 2026-12-07 11:50
// movegen.cpp -- Pseudo-legal move generation
//
// Generates moves in three stages (see movegen.h), each piece by piece:
//   1. Captures         -- pawns (queen promotions, captures, en passant),
//                          then knights, bishops, rooks, queens and the king
//                          capturing
//   2. Quiet moves      -- pawn pushes, then knights, bishops, rooks, queens
//                          and the king moving to empty squares, then
//                          castling
//   3. Underpromotions  -- pawn promotions to a rook, a bishop or a knight
//
// All generated moves are pseudo-legal: they respect piece movement rules but
// may leave the king in check. The caller must verify legality before making
// each move (either via board.is_legal() in cold paths, or via make /
// in_check / unmake in the search hot path -- see movegen.h for the patterns).
//
// is_pseudo_legal(), at the end of the file, answers for one move the
// question the generators answer for all of them, by the same rules. The
// two must agree exactly: when a generator changes, is_pseudo_legal()
// changes with it. It describes the generators without an evasion mask
// (the full set of pseudo-legal moves); the mask only selects from that set.
//
// Facon 1.0 -- Oxido
//   - Initial implementation. Pawn moves: single push, double push, normal
//     captures (with edge masking), all four promotions on push and capture
//     to the last rank, en passant. Knight, bishop, rook, queen via attack
//     table lookups (magic bitboards for sliders). King: normal one-step
//     moves and castling (with empty-squares + not-currently-in-check +
//     squares-not-attacked checks). Two entry points: generate_all_moves()
//     for the main search and generate_captures() for quiescence.
//
// Facon 1.4 -- Hoja
//   - Quiet queen promotions in generate_captures(): a pawn pushing to the
//     8th rank without capturing gains a queen for free -- as significant as
//     a capture. Previously invisible to quiescence search, causing the
//     engine to miss free queens on the horizon. Only queen promotion is
//     generated (underpromotions are nearly always inferior and would add
//     noise to qsearch). Full move generation (generate_all_moves) is
//     unchanged -- it still generates all four promotion types.
//
// Facon 1.8 -- Cabo
//   - Generation split into the three stages above, one public function
//     each: generate_captures(), generate_quiets() (new) and
//     generate_underpromotions() (new). The per-piece generators are shared
//     by the first two stages through their target mask (enemy pieces for
//     captures, empty squares for quiet moves); the pawn code is split by
//     stage, and castling has a function of its own. generate_captures()
//     produces only queen promotions now, capturing ones included: the
//     capturing underpromotions moved to generate_underpromotions().
//     generate_all_moves() is the three stages in order.
//   - The generators are templates over the list type (MoveList or
//     CaptureList, movegen.h), explicitly instantiated at the end of the
//     generator section.
//   - is_pseudo_legal(): a single move checked against the generators'
//     rules, for the moves the search remembers from other positions.
//   - Check evasions: each stage generator takes an evasion mask, the
//     squares where a piece other than the king may land (all of them by
//     default), and evasion_targets() computes it for a side in check from
//     the pieces giving check (Board::attackers_to()) and the squares
//     between the checker and the king (between_bb). The pawn code applies
//     it to pushes, captures and promotions, and to en passant through the
//     captured pawn's square as well as the landing square.
//   - check_info() and gives_check_special(), the out-of-line half of
//     gives_check() (movegen.h): the check information of a position --
//     its discoverers found through between_bb -- and the checks of
//     promotions, en passant and castling, worked out on the occupancy
//     after the move.
//
// Facon 1.9 -- Vaina
//   - Castling for Chess960: generate_castling() and is_pseudo_legal()
//     read the castling geometry the board keeps (board.h) instead of the
//     squares of standard chess, through one test both share,
//     can_castle(). The squares the king crosses and the one it lands on
//     are tested for attacks with the castling rook off the board: in
//     Chess960 the rook can stand between an enemy rook or queen and those
//     squares, and castling takes it out of the way. The square it lands
//     on is tested even when the king does not move. Standard chess gets
//     the same moves as before.
//   - generate_castling() checks the side's castling rights before
//     in_check(), which looks up attacks on the king: with no right left,
//     most of a game, it answers at once. is_pseudo_legal() does the same.
//   - gives_check_special(): a castling move's check is looked for with the
//     rook taken from wherever it stood, the side told by the file the
//     king lands on. The reason no other piece can give check is restated
//     so that it holds in Chess960 as well.
// =============================================================================

#include "movegen.h"

// =============================================================================
// INTERNAL HELPERS
// =============================================================================

// The rank a side's pawns promote from -- the 7th for White, the 2nd for
// Black. A pawn there promotes with whatever move it makes next, so its
// moves are generated as promotions, never as plain pushes or captures.
static inline Bitboard promotion_rank(Color us) {
    return (us == WHITE) ? RANK_7_BB : RANK_2_BB;
}

// The squares one rank ahead of 'bb' for side 'us' (north for White,
// south for Black). Pawns on the last rank cannot exist (set_fen() rejects
// them), so nothing is lost off the board.
static inline Bitboard pawn_push(Color us, Bitboard bb) {
    return (us == WHITE) ? shift_north(bb) : shift_south(bb);
}

// The origin of a pawn push of 'ranks' ranks (1 or 2) that lands on 'to'.
static inline Square push_origin(Color us, Square to, int ranks) {
    return (us == WHITE) ? Square(to - 8 * ranks) : Square(to + 8 * ranks);
}

// Add moves from 'from' to every set square in 'targets' to the move list.
template <typename List>
static inline void add_moves(List& moves, Square from, Bitboard targets) {
    while (targets)
        moves.add(make_move(from, pop_lsb(targets)));
}

// Add the three underpromotions of a pawn going from 'from' to 'to'. The
// queen promotion is not among them: it belongs to the capture stage.
template <typename List>
static inline void add_underpromotions(List& moves, Square from, Square to) {
    moves.add(make_promotion(from, to, ROOK));
    moves.add(make_promotion(from, to, BISHOP));
    moves.add(make_promotion(from, to, KNIGHT));
}

// =============================================================================
// PAWN MOVE GENERATION
// =============================================================================
// Pawns are the most complex piece:
//   - Direction depends on color (White moves north, Black moves south)
//   - Move straight, capture diagonally
//   - Can push two squares from the starting rank
//   - Must promote when reaching the last rank
//   - Can capture en passant
// Each stage takes its own share of the pawn moves, so the pawn code comes in
// three parts: one per stage.

// Capture stage: queen promotions (quiet and capturing), captures by pawns
// that do not promote, and en passant. Every move lands on evasion_mask
// (see movegen.h), en passant as described at its block below.
template <typename List>
static void generate_pawn_captures(const Board& board, List& moves,
                                   Bitboard evasion_mask) {
    Color    us      = board.side_to_move;
    Color    them    = ~us;
    Bitboard pawns   = board.piece_bb(us, PAWN);
    Bitboard occ     = board.occupancy();
    Bitboard enemies = board.all_pieces(them);

    // Split pawns into those about to promote and the rest
    Bitboard promo_pawns  = pawns &  promotion_rank(us);
    Bitboard normal_pawns = pawns & ~promotion_rank(us);

    // Quiet queen promotion: a pawn on the 7th/2nd rank pushes to the empty
    // square in front of it. Gaining a queen for free is as significant as
    // a capture, so quiescence search must see it; the other three
    // promotions on the same push are generated in the underpromotion stage.
    Bitboard promo_push = pawn_push(us, promo_pawns) & ~occ & evasion_mask;
    while (promo_push) {
        Square to = pop_lsb(promo_push);
        moves.add(make_promotion(push_origin(us, to, 1), to, QUEEN));
    }

    // Normal captures (non-promoting pawns)
    Bitboard np = normal_pawns;
    while (np) {
        Square   from = pop_lsb(np);
        Bitboard atk  = pawn_attack(us, from) & enemies & evasion_mask;
        add_moves(moves, from, atk);
    }

    // Capturing queen promotions (pawns on the 7th/2nd rank capturing
    // diagonally). The capturing underpromotions are the underpromotion
    // stage's.
    Bitboard pp = promo_pawns;
    while (pp) {
        Square   from = pop_lsb(pp);
        Bitboard atk  = pawn_attack(us, from) & enemies & evasion_mask;
        while (atk)
            moves.add(make_promotion(from, pop_lsb(atk), QUEEN));
    }

    // En passant. The capture lands on ep_square but removes the pawn that
    // has just passed over it, which stands one rank nearer the capturer's
    // side of the board, so it answers a check in either of two ways: by
    // taking that pawn, when it is the piece giving check, or by landing
    // between the checker and the king. Either square in the evasion mask
    // admits it; out of check the mask holds both.
    if (board.ep_square != NO_SQUARE) {
        Square captured = (us == WHITE) ? Square(board.ep_square - 8)
                                        : Square(board.ep_square + 8);
        if (evasion_mask & (square_bb(board.ep_square) | square_bb(captured))) {
            // Find our pawns that can reach the en passant target square.
            // We use the opponent's pawn attack pattern from ep_square to
            // find them.
            Bitboard ep_attackers = pawn_attack(them, board.ep_square) & pawns;
            while (ep_attackers) {
                Square from = pop_lsb(ep_attackers);
                moves.add(make_move(from, board.ep_square, EN_PASSANT));
            }
        }
    }
}

// Quiet stage: single and double pushes of pawns that do not promote, each
// landing on evasion_mask.
template <typename List>
static void generate_pawn_pushes(const Board& board, List& moves,
                                 Bitboard evasion_mask) {
    Color    us           = board.side_to_move;
    Bitboard occ          = board.occupancy();
    Bitboard normal_pawns = board.piece_bb(us, PAWN) & ~promotion_rank(us);

    // Single push: one square forward into an empty square
    Bitboard single_push = pawn_push(us, normal_pawns) & ~occ;

    // Double push: from the starting rank only; the intermediate square
    // must also be empty (already guaranteed by single_push being empty).
    // A single push that lands on the 3rd rank (6th for Black) started on
    // the starting rank.
    Bitboard double_push = pawn_push(us, single_push & (us == WHITE ? RANK_3_BB
                                                                    : RANK_6_BB))
                         & ~occ;

    // The mask applies to where each push lands, and only now: a double
    // push needs its first square empty whether or not a single push may
    // land there.
    Bitboard sp = single_push & evasion_mask;
    double_push &= evasion_mask;
    while (sp) {
        Square to = pop_lsb(sp);
        moves.add(make_move(push_origin(us, to, 1), to));
    }

    Bitboard dp = double_push;
    while (dp) {
        Square to = pop_lsb(dp);
        moves.add(make_move(push_origin(us, to, 2), to));
    }
}

// Underpromotion stage: a rook, a bishop and a knight for every promotion,
// quiet pushes first, then captures, each landing on evasion_mask.
template <typename List>
static void generate_pawn_underpromotions(const Board& board, List& moves,
                                          Bitboard evasion_mask) {
    Color    us          = board.side_to_move;
    Bitboard promo_pawns = board.piece_bb(us, PAWN) & promotion_rank(us);
    Bitboard enemies     = board.all_pieces(~us);

    Bitboard promo_push = pawn_push(us, promo_pawns) & ~board.occupancy()
                        & evasion_mask;
    while (promo_push) {
        Square to = pop_lsb(promo_push);
        add_underpromotions(moves, push_origin(us, to, 1), to);
    }

    Bitboard pp = promo_pawns;
    while (pp) {
        Square   from = pop_lsb(pp);
        Bitboard atk  = pawn_attack(us, from) & enemies & evasion_mask;
        while (atk)
            add_underpromotions(moves, from, pop_lsb(atk));
    }
}

// =============================================================================
// KNIGHT, BISHOP, ROOK, QUEEN AND KING MOVE GENERATION
// =============================================================================
// Each generator adds the moves of its pieces to the squares in target_mask:
// the enemy pieces in the capture stage, the empty squares in the quiet
// stage -- for every piece but the king, narrowed by the evasion mask.

template <typename List>
static void generate_knight_moves(const Board& board, List& moves,
                                  Bitboard target_mask) {
    Bitboard knights = board.piece_bb(board.side_to_move, KNIGHT);
    while (knights) {
        Square   from    = pop_lsb(knights);
        Bitboard targets = knight_attack(from) & target_mask;
        add_moves(moves, from, targets);
    }
}

template <typename List>
static void generate_bishop_moves(const Board& board, List& moves,
                                  Bitboard target_mask) {
    Bitboard bishops = board.piece_bb(board.side_to_move, BISHOP);
    Bitboard occ     = board.occupancy();
    while (bishops) {
        Square   from    = pop_lsb(bishops);
        Bitboard targets = bishop_attack(from, occ) & target_mask;
        add_moves(moves, from, targets);
    }
}

template <typename List>
static void generate_rook_moves(const Board& board, List& moves,
                                Bitboard target_mask) {
    Bitboard rooks = board.piece_bb(board.side_to_move, ROOK);
    Bitboard occ   = board.occupancy();
    while (rooks) {
        Square   from    = pop_lsb(rooks);
        Bitboard targets = rook_attack(from, occ) & target_mask;
        add_moves(moves, from, targets);
    }
}

template <typename List>
static void generate_queen_moves(const Board& board, List& moves,
                                 Bitboard target_mask) {
    Bitboard queens = board.piece_bb(board.side_to_move, QUEEN);
    Bitboard occ    = board.occupancy();
    while (queens) {
        Square   from    = pop_lsb(queens);
        Bitboard targets = queen_attack(from, occ) & target_mask;
        add_moves(moves, from, targets);
    }
}

// Normal one-step king moves. Castling is a quiet move with rules of its
// own, generated by generate_castling() below.
template <typename List>
static void generate_king_moves(const Board& board, List& moves,
                                Bitboard target_mask) {
    Square from = board.king_square(board.side_to_move);
    add_moves(moves, from, king_attack(from) & target_mask);
}

// =============================================================================
// CASTLING
// =============================================================================
// A side may castle with one of its rights -- whose king and rook may stand
// on any files of the back rank in Chess960, see the castling geometry in
// board.h -- when:
//   1. it still holds the right;
//   2. every square the king and the rook cross or land on is empty, but
//      the two pieces' own squares (castling_empty);
//   3. the king is not in check;
//   4. no enemy piece attacks a square the king crosses, or the one it
//      lands on (castling_safe).
// While the right is held, the king and the rook stand where the geometry
// was worked out for them: set_fen() drops a right whose pieces are
// elsewhere, and make_move() clears it when either piece moves or the rook
// is captured.
//
// Rule 4 is tested with the castling rook off the board. In Chess960 the
// rook can stand between an enemy rook or queen and the king's way, and
// castling takes it out of the way: with the king on d1, the rook on b1 and
// an enemy queen on a1, O-O-O puts the king on c1, where the queen sees it
// through b1 -- and with the rook still on b1, c1 would not count as
// attacked. For the same reason the square the king lands on is tested
// even when it is the king's own: king c1, rook b1, queen a1, and O-O-O
// leaves the king where it is, in check. This refuses nothing the rules
// allow: whenever taking the rook off uncovers an attack on the king's
// way, the square the king lands on is attacked too, and still is once
// the rook has moved. In standard chess the rook stands in a corner, with
// no square behind it, and taking it off changes no attack.

// The two castling rights of each color, as a CastlingRights mask.
constexpr uint8_t COLOR_RIGHTS[2] = {
    WHITE_KINGSIDE | WHITE_QUEENSIDE, BLACK_KINGSIDE | BLACK_QUEENSIDE
};

// Rules 2 and 4 for right i of the side to move (rights are indexed as in
// board.h). Rules 1 and 3 are the caller's: generate_castling() tests them
// once for both of the side's rights.
static bool can_castle(const Board& board, int i) {
    const Bitboard occ = board.occupancy();
    if (occ & board.castling_empty[i]) return false;

    // Rule 4, with the castling rook taken off (see above).
    const Bitboard without_rook = occ ^ square_bb(board.castling_rook[i]);
    const Bitboard enemies      = board.all_pieces(~board.side_to_move);
    Bitboard safe = board.castling_safe[i];
    while (safe)
        if (board.all_attackers_to(pop_lsb(safe), without_rook) & enemies)
            return false;
    return true;
}

template <typename List>
static void generate_castling(const Board& board, List& moves) {
    const Color   us     = board.side_to_move;
    const uint8_t rights = uint8_t(board.castling_rights & COLOR_RIGHTS[us]);

    // Rules 1 and 3, the rights first: with none left, as for most of a
    // game, that answers without looking up attacks on the king.
    if (!rights || board.in_check()) return;  // cannot castle out of check

    // Kingside first, then queenside, the order the moves always had. A
    // castling move is the king's, from its square to the g-file or the
    // c-file (see CASTLING_KING_TO in board.h); the board knows the rook.
    const Square king = board.king_square(us);
    for (int i = 2 * us; i <= 2 * us + 1; i++)
        if ((rights & (1 << i)) && can_castle(board, i))
            moves.add(make_move(king, CASTLING_KING_TO[i], CASTLING));
}

// =============================================================================
// PUBLIC INTERFACE -- THE THREE STAGES
// =============================================================================

// In the capture and quiet stages below, the king's target mask is the
// stage's alone: the evasion mask does not apply to it (see movegen.h).
// Castling needs no mask either -- generate_castling() produces nothing
// while in check.

template <typename List>
void generate_captures(const Board& board, List& moves, Bitboard evasion_mask) {
    // Can only move to squares occupied by the opponent
    Bitboard target_mask = board.all_pieces(~board.side_to_move);

    generate_pawn_captures(board, moves, evasion_mask);
    generate_knight_moves (board, moves, target_mask & evasion_mask);
    generate_bishop_moves (board, moves, target_mask & evasion_mask);
    generate_rook_moves   (board, moves, target_mask & evasion_mask);
    generate_queen_moves  (board, moves, target_mask & evasion_mask);
    generate_king_moves   (board, moves, target_mask);
}

template <typename List>
void generate_quiets(const Board& board, List& moves, Bitboard evasion_mask) {
    // Can only move to empty squares
    Bitboard target_mask = ~board.occupancy();

    generate_pawn_pushes (board, moves, evasion_mask);
    generate_knight_moves(board, moves, target_mask & evasion_mask);
    generate_bishop_moves(board, moves, target_mask & evasion_mask);
    generate_rook_moves  (board, moves, target_mask & evasion_mask);
    generate_queen_moves (board, moves, target_mask & evasion_mask);
    generate_king_moves  (board, moves, target_mask);
    generate_castling    (board, moves);
}

template <typename List>
void generate_underpromotions(const Board& board, List& moves,
                              Bitboard evasion_mask) {
    generate_pawn_underpromotions(board, moves, evasion_mask);
}

// The instantiations the engine uses (see movegen.h). The templates are
// defined in this file only, so these are the combinations that link.
template void generate_captures<MoveList>(const Board&, MoveList&, Bitboard);
template void generate_captures<CaptureList>(const Board&, CaptureList&, Bitboard);
template void generate_quiets<MoveList>(const Board&, MoveList&, Bitboard);
template void generate_underpromotions<MoveList>(const Board&, MoveList&, Bitboard);

void generate_all_moves(const Board& board, MoveList& moves) {
    // Every pseudo-legal move belongs to exactly one stage, so the three in
    // sequence produce the full list once each.
    generate_captures       (board, moves);
    generate_quiets         (board, moves);
    generate_underpromotions(board, moves);
}

// =============================================================================
// EVASION MASK
// =============================================================================
// The squares where a piece other than the king can answer the check on the
// side to move (see movegen.h). With one checker: its own square, and the
// squares strictly between it and the king -- between_bb is empty unless
// the two share a line, so a knight's or a pawn's check, or one from an
// adjacent piece, leaves the checker's square alone. With two checkers no
// single move by another piece can answer both: one capture or block
// removes one check at most, and the mask is empty.

Bitboard evasion_targets(const Board& board) {
    const Color    us       = board.side_to_move;
    const Square   king     = board.king_square(us);
    const Bitboard checkers = board.attackers_to(king, ~us);
    assert(checkers);  // the side to move is in check

    // More than one bit set: a double check.
    if (checkers & (checkers - 1))
        return EMPTY_BB;

    const Square checker = lsb(checkers);
    return checkers | between_bb[king][checker];
}

// =============================================================================
// CHECKS GIVEN BY A MOVE
// =============================================================================
// check_info() gathers what the side to move needs to tell, move by move,
// whether it gives check. gives_check() (movegen.h) tests the discovered
// checks of every move and the direct checks of normal moves, and
// gives_check_special() below the other checks of promotions, en passant
// and castling.

CheckInfo check_info(const Board& board) {
    const Color    us   = board.side_to_move;
    const Color    them = ~us;
    const Square   king = board.king_square(them);
    const Bitboard occ  = board.occupancy();

    CheckInfo ci;
    ci.king = king;

    // A piece attacks the king from the squares it would attack if it stood
    // on the king's square, since every attack pattern is symmetric -- the
    // pawn's with the colors swapped: our pawn attacks the king from where
    // an enemy pawn on the king's square would capture.
    ci.checks[NO_PIECE_TYPE] = EMPTY_BB;
    ci.checks[PAWN]   = pawn_attack(them, king);
    ci.checks[KNIGHT] = knight_attack(king);
    ci.checks[BISHOP] = bishop_attack(king, occ);
    ci.checks[ROOK]   = rook_attack(king, occ);
    ci.checks[QUEEN]  = ci.checks[BISHOP] | ci.checks[ROOK];
    ci.checks[KING]   = EMPTY_BB;

    // The discoverers. Our sliders that would attack the king on an empty
    // board are each on a line with it; when exactly one piece stands
    // between the two, and it is ours, that piece is a discoverer. (One of
    // the opponent's would be pinned instead, which the test does not need;
    // none at all cannot happen, since the king would be in check.)
    const Bitboard queens  = board.piece_bb(us, QUEEN);
    Bitboard       sliders = (rook_attack(king, EMPTY_BB)
                              & (board.piece_bb(us, ROOK) | queens))
                           | (bishop_attack(king, EMPTY_BB)
                              & (board.piece_bb(us, BISHOP) | queens));
    ci.discoverers = EMPTY_BB;
    while (sliders) {
        const Bitboard blockers = between_bb[king][pop_lsb(sliders)] & occ;
        if (   blockers && !(blockers & (blockers - 1))
            && (blockers & board.all_pieces(us)))
            ci.discoverers |= blockers;
    }
    return ci;
}

bool gives_check_special(const Board& board, const CheckInfo& ci, Move m) {
    const Color    us      = board.side_to_move;
    const Square   from    = from_sq(m);
    const Square   to      = to_sq(m);
    const Bitboard king_bb = square_bb(ci.king);

    switch (move_type(m)) {

    case PROMOTION: {
        // The new piece attacks from the promotion square, with the pawn's
        // origin already empty: a slider promoted there can see the king
        // through the square the pawn left.
        const Bitboard occ = board.occupancy() ^ square_bb(from);
        switch (promotion_type(m)) {
        case KNIGHT: return knight_attack(to)      & king_bb;
        case BISHOP: return bishop_attack(to, occ) & king_bb;
        case ROOK:   return rook_attack(to, occ)   & king_bb;
        default:     return queen_attack(to, occ)  & king_bb;
        }
    }

    case EN_PASSANT: {
        // The capturing pawn's own check, from its new square. Otherwise a
        // check comes from one of our sliders, through a line the move
        // opens -- in two ways the discovered-check test misses: the
        // captured pawn alone between the slider and the king (it is not
        // ours, so not a discoverer), and the two pawns, side by side,
        // together the only pieces between a rook or a queen and the king
        // on their rank. So our sliders' lines to the king are looked at
        // again, with the occupancy after the move: both pawns' squares
        // empty, the destination filled.
        if (ci.checks[PAWN] & square_bb(to))
            return true;
        const Square   captured = (us == WHITE) ? Square(to - 8)
                                                : Square(to + 8);
        const Bitboard occ      = (  board.occupancy() ^ square_bb(from)
                                   ^ square_bb(captured))
                                | square_bb(to);
        const Bitboard queens   = board.piece_bb(us, QUEEN);
        return (rook_attack(ci.king, occ)
                & (board.piece_bb(us, ROOK) | queens))
             | (bishop_attack(ci.king, occ)
                & (board.piece_bb(us, BISHOP) | queens));
    }

    default: {
        // Castling. The king gives no check of its own, and the move
        // uncovers none from another slider. Every square it empties or
        // fills is on the back rank, which ends every file and diagonal
        // through it, so the rank is the only line it could open; and along
        // the rank, the first piece on one side of a square the move
        // empties is the king or the rook on its new square -- the squares
        // in between are the empty ways the two took -- so no line through
        // it runs from another of our pieces to the enemy king. This holds
        // wherever the king and the rook started (Chess960). So only the
        // rook can give check, from its new square, with both pieces moved.
        // The rook comes from the board's castling geometry, and the side
        // from the file the king lands on (castling_index(), board.h).
        assert(move_type(m) == CASTLING);
        const int      i         = castling_index(to);
        const Square   rook_from = board.castling_rook[i];
        const Square   rook_to   = CASTLING_ROOK_TO[i];
        // Both pieces leave before either lands (the squares may overlap
        // in Chess960; see make_move()).
        const Bitboard occ = (  board.occupancy() ^ square_bb(from)
                              ^ square_bb(rook_from))
                           | square_bb(to) | square_bb(rook_to);
        return rook_attack(rook_to, occ) & king_bb;
    }
    }
}

// =============================================================================
// PSEUDO-LEGALITY OF A SINGLE MOVE
// =============================================================================
// True exactly when generate_all_moves() would produce m. The checks below
// restate, for one move, the rules the generators above apply: the same
// target masks, the same pawn ranks, the same castling conditions.
//
// The encoding is checked too. A generated move uses only bits 0..15 of a
// Move, and its promotion bits (14..15) are zero unless it is a promotion;
// a move with any other bit set cannot equal a generated move. MOVE_NONE
// (a1 to a1) is rejected like any move whose destination no piece reaches.

bool is_pseudo_legal(const Board& board, Move m) {
    // Bits above the 16 a move uses, or promotion bits on a move that is
    // not a promotion: never generated.
    if (m >> 16) return false;
    MoveType type = move_type(m);
    if (type != PROMOTION && (m >> 14) != 0) return false;

    Color  us   = board.side_to_move;
    Color  them = ~us;
    Square from = from_sq(m);
    Square to   = to_sq(m);

    // Castling: the generator produces at most two such moves, from the
    // king's square to the g-file or the c-file of its back rank, under
    // the rules of generate_castling(), tested here in the same order.
    if (type == CASTLING) {
        if (from != board.king_square(us)) return false;
        const int kingside  = 2 * us;      // the side's two rights,
        const int queenside = 2 * us + 1;  // indexed as in board.h
        const int i = (to == CASTLING_KING_TO[kingside])  ? kingside
                    : (to == CASTLING_KING_TO[queenside]) ? queenside
                    : -1;
        if (i < 0) return false;
        return (board.castling_rights & (1 << i))
            && !board.in_check() && can_castle(board, i);
    }

    // Every other move starts from a square holding one of our pieces.
    Piece piece = board.piece_at(from);
    if (piece == NO_PIECE || color_of(piece) != us) return false;
    PieceType pt = type_of(piece);

    Bitboard to_bb   = square_bb(to);
    Bitboard enemies = board.all_pieces(them);

    if (pt == PAWN) {
        bool on_promotion_rank = (square_bb(from) & promotion_rank(us)) != 0;

        // En passant: a pawn that attacks the en passant square, from
        // either side of it (generate_pawn_captures()).
        if (type == EN_PASSANT)
            return board.ep_square != NO_SQUARE && to == board.ep_square &&
                   (pawn_attack(them, board.ep_square) & square_bb(from));

        // A pawn on its promotion rank moves only as a promotion, and only
        // such a pawn promotes. Any of the four pieces: the queen comes from
        // the capture stage, the other three from the underpromotion stage.
        if (type == PROMOTION) {
            if (!on_promotion_rank) return false;
            if (to_bb & pawn_push(us, square_bb(from)))
                return board.is_empty(to);                 // quiet promotion
            return (pawn_attack(us, from) & enemies & to_bb) != 0;  // capturing
        }

        // NORMAL: a capture, a single push or a double push, from any rank
        // but the promotion rank.
        if (on_promotion_rank) return false;
        if (pawn_attack(us, from) & enemies & to_bb) return true;
        Bitboard one = pawn_push(us, square_bb(from)) & ~board.occupancy();
        if (to_bb & one) return true;
        Bitboard start_push = one & (us == WHITE ? RANK_3_BB : RANK_6_BB);
        return (to_bb & pawn_push(us, start_push) & ~board.occupancy()) != 0;
    }

    // Knights, bishops, rooks, queens and the king make NORMAL moves only:
    // to an empty square (quiet stage) or onto an enemy piece (capture
    // stage), through their attack sets.
    if (type != NORMAL) return false;

    Bitboard occ = board.occupancy();
    Bitboard reach;
    switch (pt) {
        case KNIGHT: reach = knight_attack(from);       break;
        case BISHOP: reach = bishop_attack(from, occ);  break;
        case ROOK:   reach = rook_attack(from, occ);    break;
        case QUEEN:  reach = queen_attack(from, occ);   break;
        case KING:   reach = king_attack(from);         break;
        default:     return false;
    }
    return (reach & (enemies | ~occ) & to_bb) != 0;
}
