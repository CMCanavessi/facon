// =============================================================================
// Last modified: 2026-11-26 11:05
// kpk.cpp -- King and pawn against king: the bitbase (see kpk.h)
//
// THE TABLE. The side with the pawn -- the strong side -- plays up the
// board, with its pawn on files a to d: a Black pawn's position is a White
// pawn's with the ranks turned over, and a pawn on files e to h stands in
// the mirror image of a position with the pawn on files a to d, so wins()
// turns every position into one of these before it reads the bit. The pawn
// stands on ranks 2 to 7, 24 squares in all; with the side to move and the
// two kings' squares, that makes 2 * 64 * 64 * 24 = 196,608 positions, the
// illegal ones among them, in 3,072 words of 64 bits.
//
// THE WORK. init() gives each position a result, in an array of a byte
// each that it frees when done:
//   - Illegal: two pieces on one square, the kings side by side, or the
//     lone king in check from the pawn with the strong side to move.
//   - Settled at once, with the lone king to move: it takes the pawn when
//     the pawn stands next to it and the other king does not guard it -- a
//     draw --, and with no move at all it is mated if the pawn gives check,
//     stalemated if not.
//   - Settled at once, with the strong side to move and its pawn on the
//     seventh rank: a win when it can promote to a queen or a rook that the
//     lone king cannot take and that leaves the lone king a move, or mates
//     it -- king and queen, or king and rook, against king always win from
//     there.
//   - Every other position in passes, each from the positions one move
//     away, until a pass settles none. The strong side to move wins when a
//     move of its own reaches a win, and draws when all of them reach
//     draws, or when it has none; the lone king to move draws when a move
//     of its own reaches a draw, and loses when all of them reach wins. A
//     position no pass settles is a draw: no line forces the win from it.
// The table keeps the wins.
//
// Facon 1.9 -- Vaina
//   - Initial implementation.
// =============================================================================

#include "kpk.h"
#include "bitboard.h"
#include <cassert>
#include <cstdint>
#include <vector>

namespace KPK {

namespace {

// The pawn's squares in the table, files a to d and ranks 2 to 7, six to a
// file, and the number of positions (see THE TABLE above).
constexpr int PAWN_SQUARES = 24;
constexpr int POSITIONS    = 2 * 64 * 64 * PAWN_SQUARES;

// The table: bit i of the words, counted from the first word's lowest bit,
// is set when position i is a win.
uint64_t win_bits[POSITIONS / 64];

// A position's result while init() works: OPEN until it is settled.
enum Result : uint8_t { OPEN, ILLEGAL, DRAW, WIN };

// A position of the table: who moves, the two kings, and the pawn on files
// a to d and ranks 2 to 7, each on its own square.
struct Position {
    bool   strong_to_move;
    Square strong_king;
    Square weak_king;
    Square pawn;
};

// A position's place in the table: the side to move first, then the strong
// side's king, the lone king, and last the pawn, by file and rank.
int index_of(bool strong_to_move, Square strong_king, Square weak_king,
             Square pawn) {
    const int pawn_square = file_of(pawn) * 6 + rank_of(pawn) - 1;
    return ((int(strong_to_move) * 64 + strong_king) * 64 + weak_king)
         * PAWN_SQUARES + pawn_square;
}

// The position at a place of the table: index_of() read back.
Position position_at(int index) {
    const int pawn_square = index % PAWN_SQUARES;
    const int kings       = index / PAWN_SQUARES;
    return { kings >= 64 * 64, Square(kings / 64 % 64), Square(kings % 64),
             make_square(pawn_square / 6, pawn_square % 6 + 1) };
}

// The strong side to move promotes its pawn on `to`, the square in front of
// it: a win when a queen or a rook there is not taken -- the lone king takes
// it when the other king does not guard it -- and leaves the lone king a
// move, or mates it; a draw when the new piece is lost, or when both a
// queen and a rook stalemate.
Result promotion(Square strong_king, Square weak_king, Square to) {
    const Bitboard guarded = king_attack(strong_king);
    if ((king_attack(weak_king) & square_bb(to)) && !(guarded & square_bb(to)))
        return DRAW;

    // The new piece's lines are taken through the lone king's square: the
    // king may not step back along the line of a check. The new piece's
    // own square is no move for it either: guarded, or out of its reach.
    const Bitboard occupied = square_bb(strong_king) | square_bb(to);
    for (const bool queen : { true, false }) {
        const Bitboard attacked = queen ? queen_attack(to, occupied)
                                        : rook_attack(to, occupied);
        if (king_attack(weak_king) & ~guarded & ~attacked)
            return WIN;
        if (attacked & square_bb(weak_king))
            return WIN;  // mate
    }
    return DRAW;  // stalemate, with a queen and with a rook
}

// The result of a position that needs no look further than itself and its
// promotion, or OPEN.
Result initial(const Position& p) {
    const Bitboard guarded = king_attack(p.strong_king);
    const Bitboard hits    = pawn_attack(WHITE, p.pawn);
    const bool     check   = (hits & square_bb(p.weak_king)) != 0;

    if (p.strong_king == p.weak_king || p.strong_king == p.pawn
        || p.weak_king == p.pawn || (guarded & square_bb(p.weak_king)))
        return ILLEGAL;

    if (p.strong_to_move) {
        if (check)
            return ILLEGAL;
        const Square to = Square(p.pawn + 8);
        if (rank_of(p.pawn) == 6 && to != p.strong_king && to != p.weak_king
            && promotion(p.strong_king, p.weak_king, to) == WIN)
            return WIN;
        return OPEN;
    }

    // The lone king to move. Its moves leave out the squares the other king
    // guards; the pawn's square still among them means the pawn stands next
    // to the king unguarded, and the king takes it.
    const Bitboard moves = king_attack(p.weak_king) & ~guarded;
    if (moves & square_bb(p.pawn))
        return DRAW;
    if (!(moves & ~hits))
        return check ? WIN : DRAW;  // mated, or stalemated
    return OPEN;
}

// An open position's result from the results of the positions one move
// away; OPEN while those leave it open.
Result classify(const std::vector<Result>& results, const Position& p) {
    if (p.strong_to_move) {
        // The king's moves, and the pawn's one or two squares forward. A
        // promotion does not win here, or initial() would have settled the
        // position: it draws.
        bool every_draw = true;
        auto reaches_win = [&](Square king, Square pawn) {
            const Result r = results[index_of(false, king, p.weak_king, pawn)];
            if (r != DRAW)
                every_draw = false;
            return r == WIN;
        };
        Bitboard moves = king_attack(p.strong_king) & ~king_attack(p.weak_king)
                       & ~square_bb(p.pawn);
        while (moves)
            if (reaches_win(pop_lsb(moves), p.pawn))
                return WIN;
        const Square one = Square(p.pawn + 8);
        if (rank_of(p.pawn) < 6 && one != p.strong_king && one != p.weak_king) {
            if (reaches_win(p.strong_king, one))
                return WIN;
            if (rank_of(p.pawn) == 1) {
                const Square two = Square(p.pawn + 16);
                if (two != p.strong_king && two != p.weak_king
                    && reaches_win(p.strong_king, two))
                    return WIN;
            }
        }
        return every_draw ? DRAW : OPEN;
    }

    // The lone king's moves: not beside the other king, and not onto a
    // square the pawn attacks. Taking the pawn was settled at once
    // (initial()).
    bool every_win = true;
    Bitboard moves = king_attack(p.weak_king) & ~king_attack(p.strong_king)
                   & ~pawn_attack(WHITE, p.pawn);
    while (moves) {
        const Result r = results[index_of(true, p.strong_king, pop_lsb(moves),
                                          p.pawn)];
        if (r == DRAW)
            return DRAW;
        if (r != WIN)
            every_win = false;
    }
    return every_win ? WIN : OPEN;
}

} // namespace

void init() {
    std::vector<Result> results(POSITIONS);
    for (int i = 0; i < POSITIONS; i++)
        results[i] = initial(position_at(i));

    // The passes. A position settled in a pass counts at once for those the
    // pass looks at after it.
    for (bool settled = true; settled; ) {
        settled = false;
        for (int i = 0; i < POSITIONS; i++) {
            if (results[i] != OPEN)
                continue;
            const Result r = classify(results, position_at(i));
            if (r != OPEN) {
                results[i] = r;
                settled    = true;
            }
        }
    }

    // The wins into the table; a position still open is a draw.
    for (int w = 0; w < POSITIONS / 64; w++) {
        uint64_t bits = 0;
        for (int b = 0; b < 64; b++)
            if (results[w * 64 + b] == WIN)
                bits |= uint64_t(1) << b;
        win_bits[w] = bits;
    }
}

bool wins(Color strong, Color side_to_move, Square strong_king,
          Square weak_king, Square pawn) {
    // A Black pawn: the ranks turned over (a square's index ^ 56), so that
    // the pawn goes up the board. Then a pawn on files e to h: the files
    // turned over (^ 7).
    if (strong == BLACK) {
        strong_king = Square(strong_king ^ 56);
        weak_king   = Square(weak_king ^ 56);
        pawn        = Square(pawn ^ 56);
    }
    if (file_of(pawn) >= 4) {
        strong_king = Square(strong_king ^ 7);
        weak_king   = Square(weak_king ^ 7);
        pawn        = Square(pawn ^ 7);
    }
    assert(rank_of(pawn) >= 1 && rank_of(pawn) <= 6);
    assert(strong_king != weak_king && strong_king != pawn
           && weak_king != pawn);

    const int i = index_of(side_to_move == strong, strong_king, weak_king,
                           pawn);
    return (win_bits[i / 64] >> (i % 64)) & 1;
}

} // namespace KPK
