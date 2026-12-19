// =============================================================================
// Last modified: 2026-12-07 15:05
// board.h -- Chess board state representation
//
// The Board struct holds the complete state of a chess position and provides
// methods to make/unmake moves, parse FEN strings, and query the position.
//
// We use two redundant representations kept in sync at all times:
//   1. Bitboards: fast for bulk operations (attacks, move generation)
//   2. Piece array: fast for "what piece is on square X?" queries
//
// Facon 1.0 -- Oxido
//   - Initial implementation: StateInfo, what unmake_move() cannot work out
//     again, and Board -- bitboards by piece type and by color plus a piece
//     array, the side to move, castling rights, en passant square and move
//     counters, the Zobrist hash and the history stack --, with set_fen()
//     and get_fen(), make_move()/unmake_move(), the null move, the attack
//     queries (attacked_by, attackers_to, is_attacked, in_check),
//     is_legal(), is_repetition() and print(); the Zobrist key tables.
//
// Facon 1.3 -- Yunque
//   - move_to_san(): castling check/mate fix.
//
// Facon 1.4 -- Hoja
//   - all_attackers_to(Square, Bitboard occ): returns all attackers of both
//     colors to a square using a given occupancy. Required by SEE to discover
//     x-ray attackers as pieces are removed from the exchange sequence.
//
// Facon 1.7 -- Filo
//   - Game-history hardening: every history push (make_move,
//     make_null_move) now goes through push_history(), which compacts the
//     window when it fills instead of writing past the end of the array.
//     Previously a "position" move list beyond 512 moves, or a ~450-move
//     game plus a deep search, silently overflowed history[] (undefined
//     behavior inside the Board object). MAX_GAME_HISTORY is now a window
//     size, not a game-length limit; HISTORY_COMPACT_KEEP and a
//     static_assert tie the kept window to MAX_PLY. Game length is
//     unlimited.
//   - Non-ASCII punctuation in comments replaced with ASCII equivalents,
//     following the convention for touched files.
//   - Board and StateInfo gained pawn_hash, a Zobrist key over pawn
//     placement only, maintained by the same helpers that maintain hash.
//     It keys the pawn-evaluation cache in eval.cpp.
//
// Facon 1.8 -- Cabo
//   - set_fen() validates its input and is atomic: it returns false and
//     leaves the board untouched when the FEN is malformed or describes a
//     position the engine cannot search safely, and can report the reason
//     as a short string for the UCI layer.
//   - Board keeps psq[2], each side's material and piece-square sums: the
//     material value of every piece of that side plus the middlegame and
//     endgame weights of its square in its piece-square table. The same
//     three helpers that maintain hash and pawn_hash maintain them, so they
//     are always current, and evaluate() reads the two sums instead of
//     visiting every piece.
//   - ep_square is set only when the side to move can capture en passant
//     legally, by make_move() and set_fen() alike. Previously every double
//     push set it, so a position could hash two ways -- with and without a
//     square no pawn could use -- and repetitions through such a push went
//     undetected.
//   - Board and StateInfo gained plies_from_null: the plies played since
//     the last null move, or since set_fen(). is_repetition() looks no
//     further back than the position the null move created, because a
//     cycle through the pass is not a repetition a real game can produce.
//     StateInfo grew from 24 to 32 bytes, and Board from about 24 KB to
//     about 33 KB.
//   - Board gained three Zobrist keys over classes of pieces: minor_hash
//     (the knights, the bishops and the kings), major_hash (the rooks, the
//     queens and the kings) and nonpawn_hash[2] (every piece of a color but
//     its pawns). They index the search's correction history (search.h), as
//     pawn_hash does. The same three helpers maintain them, and like psq
//     they are not saved in StateInfo: unmake_move() runs the helpers in
//     reverse, and an XOR undone is exact.
//   - has_repeated(): whether a position has occurred twice since the last
//     capture or pawn move, within the window is_repetition() looks over,
//     for the tablebases' ranking of the root (syzygy.h).
//
// Facon 1.9 -- Vaina
//   - attacked_by() removed: nothing called it since the evaluation builds
//     its attack maps in its own sweep.
//   - game_ply removed: it was counted up and down with every move and never
//     read.
//   - Comment of MAX_GAME_HISTORY: the repetition scans look back
//     min(half_move_clock, plies_from_null) plies and stop at the first
//     entry kept. It said the half-move clock never exceeds 100, which
//     nothing guarantees: a FEN may carry a larger one.
//   - Header: the 1.0 section, which this file lacked, added.
//   - history_ply declared before history[], next to the rest of the state
//     every make and unmake touches, rather than 32 KB away from it.
//   - Castling for Chess960, the single and the double version: the king
//     and the rooks it castles with may stand on any files of the back
//     rank, and each color has its own. Board gained the castling geometry
//     -- for each right, the square of its rook, the squares that must be
//     empty and the squares the king must not find attacked; for each
//     square, the rights a move from it or to it takes away --, which
//     set_fen() works out from the position. It replaces the fixed squares
//     of standard chess that the castling code used. CASTLING_KING_TO,
//     CASTLING_ROOK_TO and castling_index() give the squares where castling
//     ends and the right a castling move plays.
//   - set_fen() reads the castling field in X-FEN and Shredder-FEN as well,
//     and takes a third argument, chess960: off, a castling right survives
//     only with the king and the rook on their standard squares, as before;
//     on, any castling geometry Chess960 allows is accepted. get_fen()
//     writes X-FEN, which for standard chess is the same KQkq as before.
//   - chess960, a new field: whether the position was set up under the
//     rules of Chess960, set_fen()'s argument, which set_startpos() now
//     takes too. It decides how castling is written in UCI: move_to_uci(),
//     new, writes a castling move as the king taking its own rook in
//     Chess960, the UCI convention there, and as the king's move to its
//     castling square in standard chess; every other move as the
//     move_to_uci() of types.h does.
// =============================================================================

#pragma once

#include "types.h"
#include "bitboard.h"
#include <string>

// =============================================================================
// POSITION HISTORY ENTRY
// =============================================================================
// Before making a move, we save the parts of the position that CANNOT be
// recovered by unmaking the move (captured piece, castling rights, etc.).
// Everything else (piece positions) is restored by reversing the move.

struct StateInfo {
    // Captured piece (NO_PIECE if not a capture)
    Piece    captured_piece;

    // En passant square BEFORE this move (see Board::ep_square; NO_SQUARE
    // when there was none)
    Square   ep_square;

    // Castling rights BEFORE this move was made (4-bit mask)
    uint8_t  castling_rights;

    // Half-move clock: counts half-moves since last capture or pawn move.
    // Used for the 50-move draw rule.
    int      half_move_clock;

    // Plies since the last null move BEFORE this move (see
    // Board::plies_from_null). Saved and restored like half_move_clock. As
    // an int it fills bytes 8 to 11 and moves hash to the next 8-byte
    // boundary: the entry is 32 bytes, 8 more than without it.
    int      plies_from_null;

    // Zobrist hash of the position BEFORE this move (for TT and repetition)
    uint64_t hash;

    // Pawn-placement key BEFORE this move (see Board::pawn_hash). Saved and
    // restored alongside hash, by the same reasoning: the make path touches
    // it incrementally, so the saved copy is the reversal.
    uint64_t pawn_hash;
};

// Size of the in-Board history window, in plies. This is NOT a game-length
// limit: when the window fills, push_history() (board.cpp) compacts it by
// discarding the oldest half, so game length is unbounded. An in-flight
// search unwinds at most MAX_PLY frames, and the repetition scans look back
// min(half_move_clock, plies_from_null) plies -- 100 at most while the
// 50-move rule is observed --, so the kept half holds everything either
// consumer reaches. Nothing bounds the clock itself: a FEN may carry any
// value, and a move list may play on past the limit. A scan that would
// reach further back than the entries kept stops at the first of them (the
// scans never index below 0), and a repetition that old goes unseen.
constexpr int MAX_GAME_HISTORY = 1024;

// How many (newest) entries a compaction keeps. Must exceed MAX_PLY plus
// the 100-ply repetition window, or a compaction in the middle of a deep
// search could discard entries that unmake_move() still needs. Enforced at
// compile time so a future MAX_PLY raise cannot silently break the
// invariant.
constexpr int HISTORY_COMPACT_KEEP = MAX_GAME_HISTORY / 2;
static_assert(HISTORY_COMPACT_KEEP > MAX_PLY + 100,
              "history compaction window too small for MAX_PLY plus the"
              " repetition scan");

// =============================================================================
// MATERIAL AND PIECE-SQUARE SUMS
// =============================================================================
// One side's share of the two evaluation terms that depend only on which
// piece stands on which square: material and the piece-square tables. Each
// piece of the side contributes its PIECE_VALUE and the middlegame and
// endgame weights of its square in its own table (pst_slot() in eval.h).
// A move changes these sums only by the entries of the one or two pieces it
// touches, so the board keeps them current as pieces move and the
// evaluation reads the totals instead of visiting every piece.
//
// Plain integer sums: adding a piece's entries and subtracting them again
// gives back the previous value exactly, which is what lets the unmake
// path restore them by running the piece helpers in reverse.
struct PsqAccumulator {
    int   mg;        // sum of the pieces' middlegame piece-square weights
    int   eg;        // sum of the pieces' endgame piece-square weights
    Score material;  // sum of the pieces' PIECE_VALUE (the king counts 0)
};

// =============================================================================
// CASTLING SQUARES
// =============================================================================
// The four castling rights are indexed by the position of their bit in
// CastlingRights (types.h): 0 White kingside, 1 White queenside, 2 Black
// kingside, 3 Black queenside. Right i belongs to color i / 2, and is the
// queenside one when i is odd.
//
// Wherever the king and the rook start -- in Chess960 the king stands
// anywhere between its two rooks --, castling ends on the same squares as
// in standard chess: the king on the g-file (kingside) or the c-file
// (queenside) of its back rank, the rook next to it on the f-file or the
// d-file. Where they start is the board's business (the castling geometry,
// Board below); where they end is fixed, and listed here.
constexpr Square CASTLING_KING_TO[4] = { G1, C1, G8, C8 };
constexpr Square CASTLING_ROOK_TO[4] = { F1, D1, F8, D8 };

// A castling move is encoded as the king's move, typed CASTLING: from the
// king's square to the square it lands on, one of CASTLING_KING_TO -- in
// standard chess e1g1, e1c1, e8g8 or e8c8. The rook's squares are not in
// the move; the board has them (castling_rook).
//
// The right a castling move plays, from the square its king lands on (the
// move's to-square). The side is told by the file, not by the direction
// the king moves: a king that starts on b1 goes right to castle queenside,
// and one that already stands on its destination (on g1 castling kingside,
// on c1 queenside) does not move at all.
inline int castling_index(Square king_to) {
    return (king_to >= A8 ? 2 : 0) + (file_of(king_to) == 2 ? 1 : 0);
}

// =============================================================================
// BOARD
// =============================================================================

struct Board {

    // -------------------------------------------------------------------------
    // POSITION DATA
    // -------------------------------------------------------------------------

    // Bitboards indexed by piece type: pieces[PAWN] has all pawns of both colors.
    // pieces[0] is unused (NO_PIECE_TYPE = 0).
    Bitboard pieces[7];

    // Bitboards indexed by color: by_color[WHITE] = all white pieces
    Bitboard by_color[2];

    // piece_on[square] = what piece is on that square (NO_PIECE if empty)
    Piece    piece_on[64];

    // Side to move
    Color    side_to_move;

    // Current castling rights (4-bit mask, see CastlingRights in types.h)
    uint8_t  castling_rights;

    // En passant square: the square a pawn skipped with a double push on the
    // last move, set only when the side to move can capture there legally
    // (see can_capture_en_passant() in board.cpp); NO_SQUARE otherwise. Its
    // file is in the hash exactly while it is set.
    Square   ep_square;

    // Half-move clock (for 50-move rule)
    int      half_move_clock;

    // Plies played since the last null move, or since set_fen() when no
    // null move has been made. A null move passes the turn, which the rules
    // do not allow, so a position after it that matches one from before it
    // is not a repetition a real game can reach: is_repetition() looks back
    // at most this many plies. make_move() adds one, make_null_move() sets
    // zero, and both unmake paths restore it from StateInfo.
    int      plies_from_null;

    // Full move number (starts at 1, incremented after Black's move)
    int      full_move_number;

    // Zobrist hash of the current position
    uint64_t hash;

    // Zobrist key covering PAWN PLACEMENT ONLY -- no side to move, no
    // castling rights, no en passant. Maintained incrementally by the same
    // three helpers that maintain `hash` (put_piece / remove_piece /
    // move_piece in board.cpp), which XOR the pawn's piece_square entry
    // into both keys. Two positions share this key exactly when their pawn
    // configurations are identical, which is the precondition the pawn
    // evaluation cache in eval.cpp relies on.
    uint64_t pawn_hash;

    // Zobrist keys over three more classes of pieces, in the manner of
    // pawn_hash: each covers only the placement of its class -- no side to
    // move, no castling rights, no en passant -- so two positions share it
    // exactly when that class stands the same way in both. The search's
    // correction history (search.h) learns, per key, how far the evaluation
    // misses positions with that arrangement:
    //   minor_hash       the knights, the bishops and both kings;
    //   major_hash       the rooks, the queens and both kings;
    //   nonpawn_hash[c]  every piece of color c but its pawns, king
    //                    included.
    // The kings belong to all three classes: an arrangement of pieces is
    // keyed together with the kings, whose squares decide much of what the
    // evaluation makes of it (king safety above all). The same three
    // helpers as hash maintain them (piece_class_keys() in board.cpp),
    // XORing the piece's piece_square entry into each key its class belongs
    // to. As with psq, nothing is saved in StateInfo: unmake_move() runs the
    // helpers in reverse, which XORs the same entries out again, and a null
    // move moves no piece. set_fen() builds them from zero by placing every
    // piece.
    uint64_t minor_hash;
    uint64_t major_hash;
    uint64_t nonpawn_hash[2];

    // Material and piece-square sums of each side's pieces, indexed by
    // Color (see PsqAccumulator above). Maintained by the same three helpers
    // as hash: put_piece adds the entries of the piece it places,
    // remove_piece subtracts them, move_piece trades the weights of the
    // origin square for those of the destination. Unlike hash, nothing is
    // saved in StateInfo: unmake_move() calls the helpers in reverse, which
    // restores the sums exactly, and a null move moves no piece. set_fen()
    // adds them up from zero by placing every piece with put_piece. The
    // weights come from eval_weights[], which never changes while the engine
    // runs (see its declaration in eval.h).
    PsqAccumulator psq[2];

    // -------------------------------------------------------------------------
    // HISTORY STACK
    // -------------------------------------------------------------------------
    // We store one StateInfo per move made. When we unmake a move, we pop it.
    // history_ply comes before the array: every make and unmake reads it,
    // and after the 32 KB array it would sit in a cache line of its own, far
    // from the rest of the state they touch.

    int       history_ply;  // Current depth in the history stack
    StateInfo history[MAX_GAME_HISTORY];

    // -------------------------------------------------------------------------
    // CASTLING GEOMETRY
    // -------------------------------------------------------------------------
    // Where castling happens in this game. In standard chess the king starts
    // on e1 (e8) with its rooks in the corners; in Chess960 the king starts
    // on any square between its two rooks, and in the double version each
    // color's squares are drawn apart, so nothing here assumes that one
    // color mirrors the other. set_fen() works the geometry out for every
    // right it keeps, and nothing changes it after that: a right is only
    // ever lost, and while it is held neither its king nor its rook has
    // moved. Entries of a right not held are never read. Rights are indexed
    // as in CASTLING_KING_TO (above).
    //
    // These fields come after history[] on purpose: they are read only
    // while a right is held, and placed before it they would push
    // history_ply away from the rest of the state every make and unmake
    // touches.

    // The square of the rook that castles with right i.
    Square   castling_rook[4];

    // The squares that must be empty for right i: every square the king or
    // the rook crosses or lands on, but the two pieces' own squares.
    Bitboard castling_empty[4];

    // The squares no enemy piece may attack for right i: those the king
    // crosses and the one it lands on, even when that one is its own square
    // (it does not move, but the rook leaving may expose it). The square it
    // starts on is covered by the rule against castling out of check.
    Bitboard castling_safe[4];

    // The rights that survive a move from or to square s: the king's square
    // takes away both rights of its color, the square of a right's rook
    // takes away that right, and every other square keeps all four (15).
    uint8_t  castling_mask[64];

    // Whether the position was set up under the rules of Chess960 (set_fen()
    // and set_startpos(), whose argument it keeps). The rules decide which
    // castling rights survive the FEN; this decides how castling is
    // written in UCI (move_to_uci() below), so that what the engine prints
    // and what it reads follow the rules the position was read under. Every
    // board made from this one, a search thread's included, keeps it.
    bool     chess960;

    // -------------------------------------------------------------------------
    // CONSTRUCTORS / SETUP
    // -------------------------------------------------------------------------

    // Initialize an empty board (all zeros, no pieces)
    Board();

    // Set up the board from a FEN string.
    // FEN (Forsyth-Edwards Notation) is the standard way to describe a position.
    // Example starting position FEN:
    //   "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
    // The input is validated before anything is changed: on success the
    // board holds the new position and the function returns true; on
    // failure the board is left untouched, the function returns false and,
    // if 'error' is not null, *error receives a short ASCII reason (e.g.
    // "black has no king"). Harmless inconsistencies (stale castling rights,
    // an impossible en passant square) are normalized, not rejected, and an
    // en passant square is kept only when the side to move can capture
    // there legally, as make_move() does. The full list of checks is at the
    // definition in board.cpp.
    //
    // The castling field may be written in standard FEN (KQkq), in X-FEN
    // or in Shredder-FEN (the files of the castling rooks, "HAha"). With
    // chess960 off, a right survives only in its standard form -- the king
    // on e1 (e8), the rook in its corner -- and any other is dropped as
    // stale; with it on, the king and the rook may stand on any squares the
    // rules of Chess960 allow.
    bool set_fen(const std::string& fen, std::string* error = nullptr,
                 bool chess960 = false);

    // Return the FEN string for the current position. The castling field is
    // X-FEN: K, Q, k, q name a right whose rook is the outermost one of its
    // color on that side of the king -- in standard chess, always --, and
    // the file of the rook names any other.
    std::string get_fen() const;

    // Set up the standard starting position, under the rules of Chess960
    // when chess960 is on (set_fen()): the castling is the same, but it is
    // written as Chess960 writes it (move_to_uci()).
    void set_startpos(bool chess960 = false);

    // -------------------------------------------------------------------------
    // PIECE QUERIES
    // -------------------------------------------------------------------------

    // Get the bitboard of all pieces of a given type (both colors combined)
    inline Bitboard piece_bb(PieceType pt) const {
        return pieces[pt];
    }

    // Get the bitboard of all pieces of a given type AND color
    inline Bitboard piece_bb(Color c, PieceType pt) const {
        return pieces[pt] & by_color[c];
    }

    // Get the bitboard of ALL occupied squares
    inline Bitboard occupancy() const {
        return by_color[WHITE] | by_color[BLACK];
    }

    // Get the bitboard of all pieces of a given color
    inline Bitboard all_pieces(Color c) const {
        return by_color[c];
    }

    // Get the square of the king of a given color
    inline Square king_square(Color c) const {
        return lsb(piece_bb(c, KING));
    }

    // Get the piece on a given square
    inline Piece piece_at(Square s) const {
        return piece_on[s];
    }

    // Returns true if the given square is empty
    inline bool is_empty(Square s) const {
        return piece_on[s] == NO_PIECE;
    }

    // -------------------------------------------------------------------------
    // CHECK AND ATTACK QUERIES
    // -------------------------------------------------------------------------

    // Return a bitboard of all pieces of color 'c' that attack square 's'
    Bitboard attackers_to(Square s, Color c) const;

    // Return a bitboard of ALL pieces (both colors) that attack square 's',
    // using the given occupancy instead of the board's actual occupancy.
    // Essential for SEE: as pieces are removed from the exchange, x-ray
    // attackers (bishops/rooks/queens behind them) become visible.
    Bitboard all_attackers_to(Square s, Bitboard occ) const;

    // Return true if the side to move's king is currently in check
    bool in_check() const;

    // Return true if square 's' is attacked by any piece of color 'c'
    bool is_attacked(Square s, Color c) const;

    // -------------------------------------------------------------------------
    // MAKE / UNMAKE MOVES
    // -------------------------------------------------------------------------

    // Internal: returns the next free history slot, compacting the window
    // first when it is full. Every history push (make_move, make_null_move)
    // goes through here so the array can never overflow. Full analysis at
    // the definition in board.cpp.
    StateInfo& push_history();

    // Apply a move to the board. Saves irreversible state to the history stack.
    void make_move(Move m);

    // Undo the last move. Restores state from the history stack.
    void unmake_move(Move m);

    // Make a "null move": pass the turn without moving any piece.
    // Used in null move pruning during search.
    void make_null_move();
    void unmake_null_move();

    // -------------------------------------------------------------------------
    // MOVE LEGALITY
    // -------------------------------------------------------------------------

    // Returns true if the move is legal (does not leave our king in check)
    bool is_legal(Move m) const;

    // Convert a move to Standard Algebraic Notation (SAN).
    // Requires board state for piece type, disambiguation, and check detection.
    // Examples: "e4", "Nf3", "Bxd5", "O-O", "e8=Q+", "Rxd1#"
    std::string move_to_san(Move m) const;

    // The move as UCI writes it in this position: "e2e4", "e7e8q", and
    // "0000" for MOVE_NONE, as move_to_uci() of types.h writes every move
    // -- but castling. In a Chess960 position (chess960) castling is
    // written as the king taking its own rook, from the king's square to
    // the rook's ("e1h1", "b1a1"), the convention of UCI's Chess960; in
    // standard chess, as the king's move to its castling square ("e1g1").
    // In Chess960 the king's move would not do: with the king on f1 and its
    // rook on h1, castling short and the king's step to g1 would both be
    // "f1g1". So in either notation no two moves of a position share a
    // text, which the engine's reading of moves relies on (parse_move(),
    // uci.cpp): the king never steps onto its own rook, and in standard
    // chess it never moves two squares but to castle. Every move the
    // engine prints, and every move it reads, goes through here.
    std::string move_to_uci(Move m) const;

    // Returns true if the current position has occurred before in the line
    // that led to it: the game moves and the search's moves, back to the
    // last capture or pawn move and never past the position the last null
    // move created. The search scores a single repetition as a draw.
    bool is_repetition() const;

    // Returns true if any position of that same window -- the current one
    // or an earlier one -- has occurred twice in it: a repetition already
    // happened since the last capture or pawn move. The tablebases' ranking
    // of the root (Syzygy::rank_root()) asks it: after a repetition a win
    // must make progress, or a third occurrence draws it.
    bool has_repeated() const;

    // -------------------------------------------------------------------------
    // DEBUG
    // -------------------------------------------------------------------------

    // Print the board to stdout in a human-readable format
    void print() const;
};

// =============================================================================
// ZOBRIST HASHING
// =============================================================================
// Zobrist hashing assigns a unique random 64-bit number to each (piece, square)
// combination. The hash of a position is the XOR of all active numbers.
// Updating the hash after a move requires only a few XOR operations -- very fast.
// The hash is used by the transposition table and for repetition detection.

namespace Zobrist {
    // Random number for each piece on each square: [piece][square]
    extern uint64_t piece_square[15][64];

    // Random number for each possible castling rights combination (0..15)
    extern uint64_t castling[16];

    // Random number for each en passant file (0=a .. 7=h)
    extern uint64_t en_passant[8];

    // XOR this into the hash whenever it is Black's turn to move
    extern uint64_t side_to_move;

    // Initialize all Zobrist tables with pseudorandom values.
    // Must be called once at startup after init_bitboards().
    void init();
}
