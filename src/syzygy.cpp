// =============================================================================
// Last modified: 2026-10-28 17:15
// syzygy.cpp -- Syzygy endgame tablebases (see syzygy.h)
//
// Facon 1.8 -- Cabo
//   - Initial implementation.
//   - rank_root(): the root's moves ranked by the DTZ tables, or by the WDL
//     tables when a DTZ table is missing, and the moves of the best rank
//     kept in Facon's encoding.
// =============================================================================

#include "syzygy.h"
#include "movegen.h"  // MoveList, generate_all_moves() -- the root's moves in Facon's encoding
#include "pyrrhic/tbprobe.h"
#include <algorithm>  // std::max() -- the best rank; std::min() -- the clock
#include <cassert>
#include <iostream>

namespace Syzygy {

namespace {

// The scale of Pyrrhic's root ranks (TB_MAX_DTZ in tbprobe.c, which its
// headers do not export; Stockfish's ranking uses the same). A win the
// 50-move rule leaves safe ranks RANK_WIN, a loss with no 50-move draw in
// sight -RANK_WIN, a draw 0. A win that must hurry ranks RANK_WIN - n, and
// a loss that can reach a 50-move draw -RANK_WIN + n, n being the root's
// half-move clock plus the plies from the root to the next capture or pawn
// move, that move included.
constexpr int RANK_WIN = 1 << 18;

// The result a rank stands for. A win from RANK_WIN - 100 up: n is 100 at
// most, so its next capture or pawn move comes before the 50-move rule
// can draw it -- in rare cases one ply off, as Pyrrhic's comments say, the
// margin every engine using these tables accepts. Between that and 0, a
// win the 50-move rule turns into a draw (the WDL tables rank one
// RANK_WIN - 101); the losses mirror the wins.
Wdl rank_result(int rank) {
    if (rank >= RANK_WIN - 100)    return Wdl::WIN;
    if (rank > 0)                  return Wdl::CURSED_WIN;
    if (rank == 0)                 return Wdl::DRAW;
    if (rank > -(RANK_WIN - 100))  return Wdl::BLESSED_LOSS;
    return Wdl::LOSS;
}

// Facon's move for one of Pyrrhic's: the legal move with the same from and
// to squares and the same promotion. En passant and castling need no more:
// the squares tell an en passant capture apart, and a position the tables
// rank has no castling rights. MOVE_NONE if no legal move matches, which
// the two move generators agreeing on the legal moves rules out.
Move facon_move(const Board& board, const MoveList& moves, PyrrhicMove pm) {
    const Square    from  = Square(PYRRHIC_MOVE_FROM(pm));
    const Square    to    = Square(PYRRHIC_MOVE_TO(pm));
    const PieceType promo = PYRRHIC_MOVE_IS_QPROMO(pm) ? QUEEN
                          : PYRRHIC_MOVE_IS_RPROMO(pm) ? ROOK
                          : PYRRHIC_MOVE_IS_BPROMO(pm) ? BISHOP
                          : PYRRHIC_MOVE_IS_NPROMO(pm) ? KNIGHT
                          :                              NO_PIECE_TYPE;
    for (int i = 0; i < moves.count; i++) {
        const Move m = moves.moves[i];
        if (from_sq(m) != from || to_sq(m) != to)
            continue;
        const PieceType made = move_type(m) == PROMOTION ? promotion_type(m)
                                                         : NO_PIECE_TYPE;
        if (made == promo && board.is_legal(m))
            return m;
    }
    return MOVE_NONE;
}

} // namespace

int probe_depth = PROBE_DEPTH_DEFAULT;
int probe_limit = PROBE_LIMIT_DEFAULT;

void load(const std::string& path) {
    // tb_init() releases the tables loaded before, then looks for every
    // table in the folders of 'path' -- none for "" and "<empty>" -- and
    // counts what it found (TB_LARGEST, TB_NUM_WDL, TB_NUM_DTZ). Here it
    // only checks that each file is there, with a plausible size; the
    // search's first probe of a table maps its file into memory and checks
    // its header.
    tb_init(path.c_str());

    if (path.empty() || path == "<empty>")
        std::cout << "info string Syzygy: off\n" << std::flush;
    else if (TB_LARGEST == 0)
        std::cout << "info string Syzygy: no tables found\n" << std::flush;
    else
        std::cout << "info string Syzygy: " << TB_NUM_WDL << " WDL and "
                  << TB_NUM_DTZ << " DTZ tables, up to " << TB_LARGEST
                  << " men\n" << std::flush;
}

void release() {
    tb_free();
}

int largest() {
    return TB_LARGEST;
}

Wdl probe_wdl(const Board& board) {
    assert(board.castling_rights == 0);

    // The position as Pyrrhic takes it, which is how Facon keeps it: the
    // two colors' and the six piece types' bitboards, squares numbered
    // alike; the en passant square, 0 for none (a1 never is one); and the
    // side to move, true for white.
    const unsigned result = tb_probe_wdl(
        board.by_color[WHITE], board.by_color[BLACK],
        board.pieces[KING],    board.pieces[QUEEN],
        board.pieces[ROOK],    board.pieces[BISHOP],
        board.pieces[KNIGHT],  board.pieces[PAWN],
        board.ep_square == NO_SQUARE ? 0u : unsigned(board.ep_square),
        board.side_to_move == WHITE);

    switch (result) {
        case TB_LOSS:         return Wdl::LOSS;
        case TB_BLESSED_LOSS: return Wdl::BLESSED_LOSS;
        case TB_DRAW:         return Wdl::DRAW;
        case TB_CURSED_WIN:   return Wdl::CURSED_WIN;
        case TB_WIN:          return Wdl::WIN;
        default:              return Wdl::FAILED;
    }
}

bool rank_root(const Board& board, RootRanking& ranking) {
    assert(board.castling_rights == 0);
    ranking.ranked = false;
    ranking.count  = 0;

    // The root as Pyrrhic takes it (probe_wdl() above), with the half-move
    // clock this time: the DTZ ranking counts the 50-move rule from it.
    // Each probe ranks every legal move -- by the DTZ tables first; when
    // one of them is missing, by the WDL tables with the 50-move rule on
    // (cursed wins and blessed losses below the true ones), as the engine
    // always counts it.
    //
    // The clock goes in as 100 when it is higher. Every clock from 100 up
    // ranks the moves in the same order, each win cursed and each loss
    // blessed, while Pyrrhic keeps the clock in 8 bits: from 256 up it
    // would wrap around, and from 255 a move would bring it to 0, which
    // Pyrrhic reads as a capture or a pawn move.
    const unsigned clock = unsigned(std::min(board.half_move_clock, 100));
    const unsigned ep    = board.ep_square == NO_SQUARE ? 0u : unsigned(board.ep_square);
    const bool     turn  = board.side_to_move == WHITE;
    TbRootMoves results;
    ranking.by_dtz = tb_probe_root_dtz(
        board.by_color[WHITE], board.by_color[BLACK],
        board.pieces[KING],    board.pieces[QUEEN],
        board.pieces[ROOK],    board.pieces[BISHOP],
        board.pieces[KNIGHT],  board.pieces[PAWN],
        clock, ep, turn, board.has_repeated(), &results) != 0;
    if (!ranking.by_dtz
        && !tb_probe_root_wdl(
               board.by_color[WHITE], board.by_color[BLACK],
               board.pieces[KING],    board.pieces[QUEEN],
               board.pieces[ROOK],    board.pieces[BISHOP],
               board.pieces[KNIGHT],  board.pieces[PAWN],
               clock, ep, turn, true, &results))
        return false;
    // No legal move, a mate or a stalemate: nothing to rank, and the search
    // scores the root as it does without the tables.
    if (results.size == 0)
        return false;

    // The best rank, and its moves in Facon's encoding.
    int best = results.moves[0].tbRank;
    for (unsigned i = 1; i < results.size; i++)
        best = std::max(best, int(results.moves[i].tbRank));

    MoveList moves;
    generate_all_moves(board, moves);
    for (unsigned i = 0; i < results.size; i++) {
        if (results.moves[i].tbRank != best)
            continue;
        const Move m = facon_move(board, moves, results.moves[i].move);
        // Nothing ranked rather than a move left out: never, while the two
        // move generators agree.
        if (m == MOVE_NONE)
            return false;
        ranking.moves[ranking.count++] = m;
    }

    ranking.legal  = int(results.size);
    ranking.result = rank_result(best);
    ranking.ranked = true;
    return true;
}

} // namespace Syzygy
