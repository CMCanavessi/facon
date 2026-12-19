// =============================================================================
// Last modified: 2026-11-12 13:50
// movegen.h -- Move generation
//
// Generates pseudo-legal moves for a given position.
// Pseudo-legal means the moves are valid piece movements but may leave the
// king in check -- legality is verified separately before making each move.
//
// The moves come in three stages, the groups in which the search tries them
// (see movepick.h):
//
//   generate_captures()        -- captures, en passant, and promotions to a
//                                 queen (with or without a capture)
//   generate_quiets()          -- every move that captures nothing and does
//                                 not promote, castling included
//   generate_underpromotions() -- promotions to a rook, a bishop or a knight,
//                                 with or without a capture
//
// Each pseudo-legal move belongs to exactly one stage, so the three together
// are the whole move list: generate_all_moves() is their union.
//
// When the side to move is in check, each stage can be restricted to the
// moves that may get out of it -- the evasions -- through an evasion mask
// (see evasion_targets() below): most pseudo-legal moves leave the king in
// check, and generating only the rest spares the search the work of making
// them just to find them illegal.
//
// The search does not call the generators itself: the move pickers
// (movepick.h) call each stage only when the search reaches it, and hand the
// moves out one at a time. The search then tests legality on the real board,
// which avoids the Board copy that is_legal() makes:
//   MovePicker picker(board, ...);
//   Move m;
//   while ((m = picker.next()) != MOVE_NONE) {
//       board.make_move(m);
//       if (board.is_attacked(board.king_square(~board.side_to_move),
//                             board.side_to_move)) {
//           board.unmake_move(m);
//           continue;
//       }
//       ...
//       board.unmake_move(m);
//   }
//
// Usage in cold paths (move parsing, SAN disambiguation):
//   generate_all_moves() and board.is_legal(m) are fine -- the Board copy
//   cost is acceptable when not in the hot loop. perft is not one of them:
//   it tests millions of moves, and does it the search's way.
//
// Facon 1.0 -- Oxido
//   - Initial implementation: MoveList struct (fixed 256-move array, no heap
//     allocation, with add() and array access), generate_all_moves() for
//     full pseudo-legal move generation, generate_captures() for quiescence
//     search. Per-piece generators: pawn (single push, double push, captures
//     with edge masking, promotions, en passant), knight, bishop, rook,
//     queen (via attack table lookups; sliders use magic bitboards), king
//     (normal moves and castling with empty-squares + not-attacked checks).
//
// Facon 1.4 -- Hoja
//   - generate_captures() now includes quiet queen promotions (pawn push
//     to last rank without capturing). Previously these were only generated
//     by generate_all_moves(), making free queens invisible to qsearch.
//
// Facon 1.8 -- Cabo
//   - Generation split into the three stages above. generate_quiets() and
//     generate_underpromotions() are new; generate_captures() keeps its
//     moves except the capturing underpromotions, which now belong to
//     generate_underpromotions(). generate_all_moves() calls the three in
//     order, so perft checks the very generators the search uses. Its
//     output order changes with it: captures first, then quiet moves, then
//     underpromotions (perft divide lists the moves in that order; the
//     counts are unchanged).
//   - is_pseudo_legal(): whether a move is one that generate_all_moves()
//     produces in this position, answered without generating. The search
//     uses it to vet the moves it remembers from other positions -- the
//     transposition table move, the killers and the countermove -- before
//     trying them.
//   - The move list is a template, MoveBuffer<Capacity>, in two sizes:
//     MoveList (MAX_MOVES, as before) and CaptureList (MAX_CAPTURES), the
//     smaller list of quiescence search and ProbCut. add() asserts that the
//     list has room. The stage generators are templates over the list type.
//   - Check evasions: the three stage generators take an evasion mask, and
//     evasion_targets() computes it for a side in check -- the checking
//     piece's square and the squares between it and the king, or no square
//     at all in double check. Every piece but the king then moves only to
//     the mask (en passant also when the pawn it takes stands on it). The
//     mask defaults to every square, which restricts nothing, so generation
//     out of check is unchanged. Previously a node in check generated every
//     pseudo-legal move; about three quarters of those the search handed
//     out there were illegal.
//   - gives_check(): whether a move gives check, answered without making
//     it, for the search's pruning tests. check_info() computes once per
//     position what the test needs -- for each piece type the squares from
//     which it attacks the opposing king, and the pieces that uncover a
//     check when they leave their line -- and each move then costs a few
//     bit operations. Exact for every legal move: direct and discovered
//     checks, promotions, en passant and castling.
//
// Facon 1.9 -- Vaina
//   - Comments only. generate_all_moves() lists every user it has: the test
//     for a legal move at the 50-move limit and the tablebases' ranking of
//     the root were missing. The note on legality in cold paths no longer
//     names perft, which tests it as the search does (uci.cpp).
// =============================================================================

#pragma once

#include "types.h"
#include "board.h"

// =============================================================================
// MOVE LISTS
// =============================================================================
// A fixed-size array of moves and a count. No heap allocation: a list lives
// in the stack frame of whoever generates into it, so its size is part of
// that frame's cost. The capacity is a template parameter, so each list is
// sized for what it holds:
//
//   MoveList    -- MAX_MOVES (256): any set of moves of a position, up to
//                  all of them.
//   CaptureList -- MAX_CAPTURES (128, below): the output of
//                  generate_captures() alone. Quiescence search and ProbCut
//                  hold one per frame, and quiescence recurses once per ply
//                  of a capture line, so half the size is half the stack.

template <int Capacity>
struct MoveBuffer {
    Move moves[Capacity];  // The move array
    int  count;            // How many moves are stored

    MoveBuffer() : count(0) {}

    // Add a move to the list. The capacities are upper bounds on what the
    // generators can produce in any position set_fen() accepts (see
    // MAX_MOVES in types.h and MAX_CAPTURES below), so the assert can only
    // fire on a programming error -- a list too small for the generator
    // filling it. Checked in Debug builds; free in Release.
    inline void add(Move m) {
        assert(count < Capacity);
        moves[count++] = m;
    }

    // Number of moves in the list
    inline int size() const { return count; }

    // Array access
    inline Move operator[](int i) const { return moves[i]; }
};

// Upper bound on the moves generate_captures() produces, and the size of a
// CaptureList. Derived from the material set_fen() accepts and every move
// keeps: per side one king, at most 8 pawns, and pawns plus promoted pieces
// at most 8. The most captures a piece can have at once:
//   - queen 8 (the first piece on each of its eight rays), rook and
//     bishop 4 (the same per ray), knight and king 8 (their target squares);
//   - pawn 3: two captures (or a capture and en passant), plus the push to
//     the last rank -- one move per target here, because a promotion only
//     counts in this stage as the queen promotion.
// The worst case replaces all eight pawns with queens (or knights, also 8):
// king 8 + nine queens 72 + two rooks 8 + two bishops 8 + two knights 16
// = 112. 128 is that bound rounded up to a power of two.
constexpr int MAX_CAPTURES = 128;

using MoveList    = MoveBuffer<MAX_MOVES>;
using CaptureList = MoveBuffer<MAX_CAPTURES>;

// =============================================================================
// MOVE GENERATION FUNCTIONS
// =============================================================================
// Every generator appends to the list it is given (it never clears it), so
// a caller can collect several stages in one list. The stage generators are
// defined in movegen.cpp and instantiated there for the list types the
// engine uses: generate_captures() for MoveList and CaptureList, the other
// two for MoveList. Another combination does not link.
//
// The evasion mask, the last argument of the three stage generators: the
// squares a piece other than the king may move to (an en passant capture
// also when the pawn it takes stands on one of them). When the side to move
// is in check, a legal move must take the king out of it -- a king move, a
// capture of the checking piece, or a move onto a square between that piece
// and the king -- and evasion_targets() gives the squares of the last two
// kinds; the generators then produce no other move for those pieces. The
// king's own moves are not restricted: it steps out of check to squares the
// mask says nothing about. The default, ALL_SQUARES, restricts nothing, so
// out of check every pseudo-legal move is generated, exactly as without the
// argument. With the mask a stage is a subset of the same stage without it,
// in the same order, and it still contains every legal move of that stage.

// Stage 1 -- captures (en passant included) and queen promotions, both the
// quiet push to the last rank and the capturing one. A quiet queen
// promotion gains a queen for free, which is as significant as a capture,
// so it is generated here and quiescence search sees it.
template <typename List>
void generate_captures(const Board& board, List& moves,
                       Bitboard evasion_mask = ALL_SQUARES);

// Stage 2 -- quiet moves: pawn pushes that do not promote (single and
// double), the other pieces' moves to empty squares, and castling.
template <typename List>
void generate_quiets(const Board& board, List& moves,
                     Bitboard evasion_mask = ALL_SQUARES);

// Stage 3 -- underpromotions: promotions to a rook, a bishop or a knight,
// both quiet and capturing. Rarely the best move, which is why they come
// last; never generated for quiescence search.
template <typename List>
void generate_underpromotions(const Board& board, List& moves,
                              Bitboard evasion_mask = ALL_SQUARES);

// The evasion mask for a side in check (see above): the square of the piece
// giving check, where it can be captured, and the squares between it and
// the king, where it can be blocked -- none when the checker is a knight or
// a pawn or stands next to the king. In double check no move but the king's
// can answer both checks, and the mask is empty. The side to move must be
// in check.
Bitboard evasion_targets(const Board& board);

// =============================================================================
// CHECKS GIVEN BY A MOVE
// =============================================================================
// Whether a move gives check, answered without making it. What does not
// depend on the move is computed once per position, by check_info(); each
// move is then tested with a few bit operations. Exact for every legal
// move: direct checks, discovered checks, and the checks of promotions, en
// passant and castling. For a move that leaves its own king in check the
// answer is not specified: the search finds such a move illegal when it
// makes it, whatever the answer.

// The check information of a position, for the moves of the side to move.
struct CheckInfo {
    // [piece type]: the squares from which a piece of that type, belonging
    // to the side to move, attacks the opposing king, with the board's
    // occupancy as it stands. Entry 0 and the king's entry are empty: a
    // king gives no check.
    Bitboard checks[7];
    // The pieces of the side to move that each stand alone between one of
    // its sliders and the opposing king: moving one off that line uncovers
    // a check.
    Bitboard discoverers;
    // The opposing king's square.
    Square   king;
};

// The check information of the position on the board, for the side to move.
CheckInfo check_info(const Board& board);

// Part of gives_check() below, called when its discovered-check test has
// found nothing: whether the promotion, en passant capture or castling
// move m gives check. Defined in movegen.cpp.
bool gives_check_special(const Board& board, const CheckInfo& ci, Move m);

// True when the move m, pseudo-legal in the position on the board, gives
// check (exactly so when m is legal, see above). ci must be check_info()
// of that position, and m is not made yet.
//
// The direct-check test of a normal move uses the occupancy from before
// the move, and that is exact. The move empties only its origin (its
// destination holds the piece itself, or before it a captured piece), so
// only a slider's attacks change, and only along the line from its
// destination through its origin. A king on that line, with nothing else
// in between, would already be attacked by the piece on its origin: the
// opposing king in check with the side to move to play, which is not a
// legal position.
inline bool gives_check(const Board& board, const CheckInfo& ci, Move m) {
    const Square from = from_sq(m);
    const Square to   = to_sq(m);
    // Discovered check: a discoverer leaves its line. line_bb holds the
    // whole line through its square and the king's, so a move along the
    // line keeps it blocked.
    if (   (ci.discoverers & square_bb(from))
        && !(line_bb[from][ci.king] & square_bb(to)))
        return true;
    if (move_type(m) != NORMAL)
        return gives_check_special(board, ci, m);
    // Direct check: the piece lands on a square from which it attacks the
    // king.
    return ci.checks[type_of(board.piece_at(from))] & square_bb(to);
}

// Every pseudo-legal move of the side to move: the three stages in order
// (captures, quiets, underpromotions). Used by perft, move parsing, SAN
// (disambiguation and the mate test), the root's move count and fallback
// move, the test for a legal move at the 50-move limit (has_legal_move(),
// search.cpp) and the tablebases' ranking of the root (syzygy.cpp) -- not by
// the search's move loop.
void generate_all_moves(const Board& board, MoveList& moves);

// True when m is one of the moves generate_all_moves() produces in this
// position, decided without generating them: the same conditions the
// generators apply, checked for this one move. Exact in both directions --
// it accepts every generated move and nothing else. Used by the search for
// moves remembered from other positions (the transposition table move, the
// killers, the countermove): such a move may not exist here at all, and
// making it on the board would corrupt the position.
bool is_pseudo_legal(const Board& board, Move m);
