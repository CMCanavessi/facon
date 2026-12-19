// =============================================================================
// Last modified: 2026-12-07 15:05
// types.h -- Core type definitions for the Facon chess engine
//
// This file defines all the fundamental types used throughout the engine:
// squares, pieces, colors, moves, and bitboards.
//
// Facon 1.0 -- Oxido
//   - Initial implementation: Bitboard alias (uint64_t), Color enum (WHITE,
//     BLACK, NO_COLOR) with operator~ for flipping, PieceType enum (PAWN..
//     KING) and Piece enum (color+type packed: bit 3 = color, bits 0-2 =
//     type), make_piece / type_of / color_of helpers. Square enum (A1..H8 +
//     NO_SQUARE) with make_square / file_of / rank_of. Move encoding as a
//     32-bit integer: from (6 bits), to (6 bits), MoveType (2 bits: NORMAL,
//     PROMOTION, EN_PASSANT, CASTLING), promotion piece (2 bits) -- with
//     make_move / make_promotion / from_sq / to_sq / move_type /
//     promotion_type. CastlingRights mask. Score type with constants
//     SCORE_INFINITE / SCORE_NONE / SCORE_MATE / SCORE_DRAW and
//     is_mate_score(). MAX_MOVES (256) and MAX_PLY (128). square_to_string()
//     for algebraic notation conversion.
//
// Facon 1.4 -- Hoja
//   - move_to_uci(): inline function converting a Move to its UCI string
//     representation ("e2e4", "e7e8q", "0000"). Moved here from search.cpp
//     and uci.cpp where it was duplicated as a static function. Lives in
//     types.h because it depends only on types defined here (Move, Square,
//     from_sq, to_sq, move_type, promotion_type).
//
// Facon 1.7 -- Filo
//   - MAX_PLY raised from 128 to 256. The mate-score bookkeeping always
//     used a 512-ply window (is_mate_score(), score_to_tt/score_from_tt),
//     so no score-space change is required. Selective depth at long time
//     controls can exceed 128; 256 removes the truncation while keeping
//     table indexing a power of two.
//
// Facon 1.8 -- Cabo
//   - make_promotion() asserts that the promotion piece is KNIGHT..QUEEN.
//     Outside that range the encoding shifts a negative value (undefined
//     behavior); only a programming error can get there.
//   - SCORE_MATE_MIN: the lowest absolute score of a mate, which
//     is_mate_score() tests and below which the search keeps every
//     evaluation.
//   - The tablebase band, just below the mates: SCORE_TB_WIN, the score of
//     a position a tablebase proves won, less its distance from the root
//     in plies, down to SCORE_TB_WIN_MIN -- the mates' 512-ply window.
//     is_tb_score() tests the band, is_decisive_score() the band and the
//     mates together. The search keeps every evaluation below the band.
//
// Facon 1.9 -- Vaina
//   - NO_COLOR and SCORE_NONE removed: nothing used either of them.
//   - <cstdlib> included instead of <cmath>: the score tests take the
//     std::abs() of an int, which <cstdlib> declares.
//   - Header: the 1.0 section above gives MAX_PLY the value it had in 1.0,
//     128, again. It had been rewritten as 256 when 1.7 raised the constant.
//   - Comment of MAX_PLY: the three search functions with a ply guard, by
//     their names.
//   - Comment of move_to_uci(): it writes castling as standard chess does;
//     what the engine prints goes through Board::move_to_uci() (board.h),
//     which writes it as Chess960 does when the position is one.
// =============================================================================

#pragma once

#include <cstdint>   // uint8_t, uint16_t, uint32_t, uint64_t
#include <string>    // std::string
#include <cassert>   // assert()
#include <cstdlib>   // std::abs(int) in is_mate_score() and the tablebase tests

// =============================================================================
// BASIC TYPES
// =============================================================================

// A Bitboard is a 64-bit integer where each bit represents one square.
// Bit 0 = a1, Bit 1 = b1, ..., Bit 7 = h1, Bit 8 = a2, ..., Bit 63 = h8
using Bitboard = uint64_t;

// =============================================================================
// COLOR
// =============================================================================

enum Color : uint8_t {
    WHITE = 0,
    BLACK = 1
};

// Flip the color: WHITE -> BLACK, BLACK -> WHITE
inline Color operator~(Color c) {
    return Color(c ^ 1);
}

// =============================================================================
// PIECE TYPES
// =============================================================================

// The type of piece, regardless of color
enum PieceType : uint8_t {
    NO_PIECE_TYPE = 0,
    PAWN   = 1,
    KNIGHT = 2,
    BISHOP = 3,
    ROOK   = 4,
    QUEEN  = 5,
    KING   = 6
};

// A piece is a combination of color and piece type.
// Layout: bits [0..2] = piece type, bit [3] = color
// White pawn = 1, White knight = 2, ..., White king = 6
// Black pawn = 9, Black knight = 10, ..., Black king = 14
enum Piece : uint8_t {
    NO_PIECE = 0,
    W_PAWN   = 1,  W_KNIGHT = 2,  W_BISHOP = 3,
    W_ROOK   = 4,  W_QUEEN  = 5,  W_KING   = 6,
    B_PAWN   = 9,  B_KNIGHT = 10, B_BISHOP = 11,
    B_ROOK   = 12, B_QUEEN  = 13, B_KING   = 14
};

// Create a piece from color and type
inline Piece make_piece(Color c, PieceType pt) {
    return Piece((c << 3) | pt);
}

// Extract piece type from a piece
inline PieceType type_of(Piece p) {
    return PieceType(p & 7);
}

// Extract color from a piece (must not be NO_PIECE)
inline Color color_of(Piece p) {
    assert(p != NO_PIECE);
    return Color(p >> 3);
}

// =============================================================================
// SQUARES
// =============================================================================

// Squares are numbered 0..63 starting from a1=0 to h8=63.
// Layout: rank * 8 + file  (a1=0, b1=1, ..., h1=7, a2=8, ..., h8=63)
enum Square : uint8_t {
    A1, B1, C1, D1, E1, F1, G1, H1,
    A2, B2, C2, D2, E2, F2, G2, H2,
    A3, B3, C3, D3, E3, F3, G3, H3,
    A4, B4, C4, D4, E4, F4, G4, H4,
    A5, B5, C5, D5, E5, F5, G5, H5,
    A6, B6, C6, D6, E6, F6, G6, H6,
    A7, B7, C7, D7, E7, F7, G7, H7,
    A8, B8, C8, D8, E8, F8, G8, H8,
    NO_SQUARE = 64
};

// Build a square from file (0=a..7=h) and rank (0=rank1..7=rank8)
inline Square make_square(int file, int rank) {
    return Square((rank << 3) | file);
}

// Extract file from a square (0=a .. 7=h)
inline int file_of(Square s) {
    return s & 7;
}

// Extract rank from a square (0=rank1 .. 7=rank8)
inline int rank_of(Square s) {
    return s >> 3;
}

// =============================================================================
// MOVES
// =============================================================================

// A move is packed into a 32-bit integer:
//
//  Bits  0.. 5 : from square        (6 bits, 0..63)
//  Bits  6..11 : to square          (6 bits, 0..63)
//  Bits 12..13 : move type          (2 bits, see MoveType)
//  Bits 14..15 : promotion piece    (2 bits, only valid when type == PROMOTION)
//
// This compact representation is fast to copy, compare, and store in the TT.
using Move = uint32_t;

// Move type flags stored in bits 12..13
enum MoveType : uint32_t {
    NORMAL     = 0,        // Regular move or capture
    PROMOTION  = 1 << 12,  // Pawn promotion (piece in bits 14..15)
    EN_PASSANT = 2 << 12,  // En passant capture
    CASTLING   = 3 << 12   // Kingside or queenside castling
};

// Sentinel value: no move (used in TT, search, and UCI output)
constexpr Move MOVE_NONE = 0;

// Build a normal or special move from its components
inline Move make_move(Square from, Square to, MoveType type = NORMAL) {
    return Move(from | (to << 6) | type);
}

// Build a promotion move.
// promo must be one of KNIGHT, BISHOP, ROOK, QUEEN.
// Stored as (promo - KNIGHT) in bits 14..15: KNIGHT=0, BISHOP=1, ROOK=2, QUEEN=3
inline Move make_promotion(Square from, Square to, PieceType promo) {
    // Below KNIGHT, (promo - KNIGHT) is negative and the shift is undefined;
    // above QUEEN it spills out of bits 14..15. Callers only ever pass
    // KNIGHT..QUEEN, so this guards programming errors in Debug builds.
    assert(promo >= KNIGHT && promo <= QUEEN);
    return Move(from | (to << 6) | PROMOTION | ((promo - KNIGHT) << 14));
}

// Extract the origin square from a move
inline Square from_sq(Move m) {
    return Square(m & 0x3F);
}

// Extract the destination square from a move
inline Square to_sq(Move m) {
    return Square((m >> 6) & 0x3F);
}

// Extract the move type (NORMAL, PROMOTION, EN_PASSANT, or CASTLING)
inline MoveType move_type(Move m) {
    return MoveType(m & (3 << 12));
}

// Extract the promotion piece type (only valid when move_type == PROMOTION)
inline PieceType promotion_type(Move m) {
    return PieceType(((m >> 14) & 3) + KNIGHT);
}

// =============================================================================
// CASTLING RIGHTS
// =============================================================================
// Represented as a 4-bit mask. Each bit encodes one castling right.

enum CastlingRights : uint8_t {
    NO_CASTLING     = 0,
    WHITE_KINGSIDE  = 1,   // bit 0: White O-O
    WHITE_QUEENSIDE = 2,   // bit 1: White O-O-O
    BLACK_KINGSIDE  = 4,   // bit 2: Black O-O
    BLACK_QUEENSIDE = 8,   // bit 3: Black O-O-O
    ALL_CASTLING    = 15
};

// =============================================================================
// SCORE
// =============================================================================

using Score = int;

constexpr Score SCORE_INFINITE = 30000;   // Used as alpha/beta bounds in search
constexpr Score SCORE_MATE     = 29000;   // Base mate score (adjusted by ply)
constexpr Score SCORE_DRAW     = 0;       // Draw score

// The lowest absolute score of a mate. A mate score is SCORE_MATE less the
// distance to the mate in plies, and the bookkeeping allows any distance
// under 512 plies. A score this far from zero or farther is a forced mate,
// for one side or the other; the search keeps every evaluation strictly
// below it, so no evaluation reads as a mate.
constexpr Score SCORE_MATE_MIN = SCORE_MATE - 512;

// Returns true if the score represents a forced mate (in either direction)
inline bool is_mate_score(Score s) {
    return std::abs(s) >= SCORE_MATE_MIN;
}

// The tablebase band, between the evaluations and the mates. A position a
// tablebase proves won scores SCORE_TB_WIN less its distance from the root
// in plies, so that a nearer win scores higher, as a nearer mate does; a
// lost one scores the negative. The band's window is the mates' own, 512
// plies, and the search keeps every evaluation strictly below it
// (EVAL_LIMIT, search.h), so no evaluation reads as a tablebase result.
constexpr Score SCORE_TB_WIN     = SCORE_MATE_MIN - 1;
constexpr Score SCORE_TB_WIN_MIN = SCORE_TB_WIN - 512;

// Returns true if the score is a tablebase win or loss (not a mate)
inline bool is_tb_score(Score s) {
    return std::abs(s) >= SCORE_TB_WIN_MIN && std::abs(s) < SCORE_MATE_MIN;
}

// Returns true if the score is decisive: a mate or a tablebase result, for
// one side or the other. The search treats the two alike wherever a score
// is a proof rather than an estimate.
inline bool is_decisive_score(Score s) {
    return std::abs(s) >= SCORE_TB_WIN_MIN;
}

// =============================================================================
// CONSTANTS
// =============================================================================

constexpr int MAX_MOVES = 256;   // Safe upper bound on moves in any position

// Maximum search-line length in plies. Lines that reach the cap return a
// static evaluation instead of extending (ply guards in negamax(),
// quiescence() and quiescence_evasions()); the cap bounds recursion depth
// (thread stack) and the per-ply arrays. 256 covers selective depths beyond
// anything reachable at realistic time controls, keeps 2D table indexing a
// power of two, and fits comfortably inside the 512-ply windows of the mate
// and tablebase scores (is_mate_score(), is_tb_score(),
// score_to_tt()/score_from_tt()).
constexpr int MAX_PLY   = 256;

// =============================================================================
// SQUARE TO STRING
// =============================================================================

// Convert a square to its algebraic name (e.g. E4 -> "e4", NO_SQUARE -> "-")
inline std::string square_to_string(Square s) {
    if (s == NO_SQUARE) return "-";
    std::string r;
    r += char('a' + file_of(s));
    r += char('1' + rank_of(s));
    return r;
}

// =============================================================================
// MOVE TO UCI STRING
// =============================================================================

// Convert a Move to its UCI string representation.
// Examples: normal move -> "e2e4", promotion -> "e7e8q", null -> "0000"
// Castling comes out as the king's move to its castling square ("e1g1"),
// the notation of standard chess; under the rules of Chess960 UCI writes
// it as the king taking its own rook, which takes the position to know.
// The engine prints and reads moves through Board::move_to_uci() (board.h),
// which writes castling either way, as the position's rules say, and
// every other move as this function does.
inline std::string move_to_uci(Move m) {
    if (m == MOVE_NONE) return "0000";
    Square from = from_sq(m);
    Square to   = to_sq(m);
    std::string s;
    s += char('a' + file_of(from));
    s += char('1' + rank_of(from));
    s += char('a' + file_of(to));
    s += char('1' + rank_of(to));
    if (move_type(m) == PROMOTION) {
        const char promo[] = "nbrq";
        s += promo[promotion_type(m) - KNIGHT];
    }
    return s;
}
