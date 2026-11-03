// =============================================================================
// Last modified: 2026-10-28 17:15
// board.cpp -- Board state implementation: FEN parsing, make/unmake, queries
//
// Facon 1.0 -- Oxido
//   - Initial implementation: FEN parsing, make_move()/unmake_move() with full
//     state restore, Zobrist hashing (incremental), draw detection (repetition
//     and 50-move rule), is_legal() via board copy, and board display.
//
// Facon 1.1 -- Herrumbre
//   - is_legal() piece ownership check: verify the from-square contains a piece
//     belonging to the side to move before the expensive board copy. Catches
//     ghost moves from stale TT entries (wrong piece, wrong color, or hash
//     collision) that previously passed the legality check silently.
//
// Facon 1.2 -- Rojo Vivo
//   - Fix unmake_move() hash corruption: hash = st.hash was placed before the
//     piece operations (move_piece, put_piece, remove_piece), each of which
//     XOR the hash as a side effect. The restored hash was immediately
//     re-corrupted. Fixed by moving hash = st.hash to the last line of
//     unmake_move(), after all piece operations. Latent bug since 1.0 --
//     affected TT hit rates, repetition detection, and PV display.
//   - Fix make_null_move() full_move_number corruption: make_null_move() never
//     incremented full_move_number, but unmake_null_move() decremented it when
//     side_to_move == BLACK after the flip. Every null move by Black produced
//     an unmatched decrement. Fixed: added the symmetric increment in
//     make_null_move() after the side flip.
//   - move_to_san(): converts a Move to Standard Algebraic Notation with full
//     disambiguation (file, rank, or both when needed), castling notation
//     (O-O / O-O-O), promotion suffix, and check/checkmate markers (+ / #).
//     Used by search.cpp to emit the "new best" info string in human-readable
//     form. Requires movegen.h for generate_all_moves() (disambiguation).
//
// Facon 1.3 -- Yunque
//   - Fix move_to_san() castling check/mate: the castling branch returned
//     immediately ("O-O" / "O-O-O") before reaching the check/checkmate
//     detection at the end of the function. Castling moves that deliver
//     check or mate were missing the + or # suffix. Fixed by setting san
//     instead of returning, so the check/mate block runs for all move types.
//
// Facon 1.4 -- Hoja
//   - all_attackers_to(Square, Bitboard occ): returns all attackers of both
//     colors to a square using a given occupancy. Sliders (bishop, rook,
//     queen) use the provided occ for x-ray discovery. Used by SEE.
//
// Facon 1.7 -- Filo
//   - push_history(): new internal helper through which every history push
//     goes. Compacts the window (discards the oldest half) when it fills,
//     so no input can write past the end of history[]. See the analysis
//     above its definition and the constants in board.h.
//   - Non-ASCII punctuation in comments replaced with ASCII equivalents,
//     following the convention for touched files.
//   - pawn_hash maintained incrementally: put_piece(), remove_piece() and
//     move_piece() XOR the pawn's piece_square entry into it alongside
//     hash; make_move()/make_null_move() save it into StateInfo and the
//     unmake paths restore it. Keys the pawn-evaluation cache in eval.cpp.
//
// Facon 1.8 -- Cabo
//   - set_fen() rewritten to validate before touching the board. The FEN
//     is parsed onto a scratch board and rejected (board unchanged, reason
//     returned) when a field is malformed, a side does not have exactly one
//     king, a pawn stands on the first or last rank, the side not to move
//     is in check, or the material is unreachable. Previously malformed
//     input wrote outside the board, a missing or capturable king led to
//     undefined behavior in the search, and unreachable material could
//     overflow the move lists. Stale castling rights (king or rook off its
//     original square) and en passant squares that do not describe a
//     double push are dropped instead of rejected; previously a stale right
//     made the generator produce an illegal castling move. The move
//     counters are optional and limited to nine digits.
//   - set_startpos() asserts that its constant FEN is accepted.
//   - put_piece(), remove_piece() and move_piece() also keep Board::psq
//     current: each side's material and piece-square sums, which
//     evaluate() reads. Placing a piece adds its material value and its
//     square's middlegame and endgame weights to its side's sums, lifting
//     it subtracts them, moving it trades the weights of the origin square
//     for those of the destination. The constructor starts the sums at
//     zero, set_fen() gets them by placing every piece, and unmake_move()
//     restores them by calling the helpers in reverse.
//   - Comment correction: the compaction in push_history() moves 16 KB, not
//     8 KB (512 entries of 32 bytes, since StateInfo gained pawn_hash in 1.7
//     and plies_from_null in 1.8).
//   - The en passant square is set only when the side to move has a legal
//     en passant capture on it: make_move() and set_fen() both ask
//     can_capture_en_passant(), which plays each possible capture on the
//     occupancy alone and checks that the king is not left attacked, and
//     only then put the square and its key into the hash. Previously
//     make_move() set it after every double push, and set_fen() kept any
//     square a double push could have produced. About 95% of the double
//     pushes in a search leave no legal capture, and each of those
//     positions hashed differently from the same position reached without
//     the push: their transposition-table entries were split, and
//     repetitions went undetected (after 1. e4 e5 2. Nf3 Nc6 3. Ng1 Nb8 the
//     position after 1... e5 was not recognized as repeated).
//   - is_repetition() looks back min(half_move_clock, plies_from_null)
//     plies instead of half_move_clock: it no longer reaches positions from
//     before the last null move. Previously a line of a null-move search
//     that returned to a position from before the pass -- a king
//     triangulation, for instance -- was scored as a draw by repetition.
//   - make_null_move() no longer increments half_move_clock. A pass is not
//     a move, and counting it brought the 50-move rule one ply early in
//     every null-move search.
//   - put_piece(), remove_piece() and move_piece() are forced inline. Once
//     they also maintained psq they grew past what GCC inlines on its own,
//     and make_move() and unmake_move() called them out of line; inlined,
//     a search executes about 0.7% fewer instructions.
//   - Comment correction: attackers_to() has a user now -- the move
//     generator finds the pieces giving check with it (evasion_targets() in
//     movegen.cpp) -- and its comment no longer calls it unused.
//   - put_piece(), remove_piece() and move_piece() also keep the keys over
//     classes of pieces current (minor_hash, major_hash and nonpawn_hash,
//     board.h), through piece_class_keys(): a piece that is not a pawn
//     enters its color's nonpawn_hash, a knight, bishop or king the
//     minor_hash, a rook, queen or king the major_hash. The constructor
//     starts them at zero, set_fen() gets them by placing every piece, and
//     unmake_move() restores them by calling the helpers in reverse, as it
//     restores psq. A search executes about 0.9% more instructions.
//   - has_repeated(): every position of the window is_repetition() looks
//     over against the earlier ones of the same side to move, for the
//     tablebases' ranking of the root.
// =============================================================================

#include "board.h"
#include "eval.h"     // pst_slot(), eval_weights[], PIECE_VALUE -- Board::psq
#include "movegen.h"  // MoveList, generate_all_moves -- needed by move_to_san()
#include <sstream>
#include <iostream>
#include <iomanip>
#include <cstring>   // std::memmove() in push_history()
#include <random>
#include <algorithm> // std::max() in set_fen(), std::min() in is_repetition(), both in has_repeated()
#include <cmath>     // std::abs() in make_move()

// =============================================================================
// ZOBRIST TABLES -- definitions (declared extern in board.h)
// =============================================================================

namespace Zobrist {
    uint64_t piece_square[15][64];
    uint64_t castling[16];
    uint64_t en_passant[8];
    uint64_t side_to_move;

    void init() {
        // Fixed seed: guarantees the same hash values every run.
        // This is important for reproducibility and debugging.
        std::mt19937_64 rng(0xFA60E8CE55E0A000ULL);

        for (int p = 0; p < 15; p++)
            for (int s = 0; s < 64; s++)
                piece_square[p][s] = rng();

        for (int c = 0; c < 16; c++)
            castling[c] = rng();

        for (int f = 0; f < 8; f++)
            en_passant[f] = rng();

        side_to_move = rng();
    }
}

// =============================================================================
// INTERNAL HELPERS
// =============================================================================
// These three functions keep the bitboards, the piece array, the Zobrist
// keys (hash, pawn_hash and the keys over classes of pieces) and the
// material and piece-square sums (psq) in sync at all times. Every piece
// movement goes through one of these.
//
// All three are forced inline ([[gnu::always_inline]], understood by GCC
// and Clang, the compilers Facon supports). They run on every make and
// unmake of the search, and since they also update psq they are past the
// size GCC inlines on its own: left to itself, it compiled 16 out-of-line
// calls into make_move() and unmake_move(). Inlined, a search executes
// about 0.7% fewer instructions (0.9% in a rook endgame, where making and
// unmaking moves is a larger share of the work) for about 5 KB more code.

// The keys over classes of pieces (minor_hash, major_hash, nonpawn_hash;
// see board.h): XORs key -- the piece's piece_square entry, or for a move
// the origin's and the destination's together -- into every key the piece's
// class belongs to. Called by the three helpers below for every piece but a
// pawn, whose class key is pawn_hash. XOR is its own inverse, so the same
// call adds the piece to the keys and takes it out again: unmake_move()
// restores them by running the helpers in reverse.
[[gnu::always_inline]] static inline void piece_class_keys(Board& b, Piece p,
                                                          uint64_t key) {
    const PieceType pt = type_of(p);
    b.nonpawn_hash[color_of(p)] ^= key;
    if (pt == KNIGHT || pt == BISHOP || pt == KING)
        b.minor_hash ^= key;
    if (pt == ROOK || pt == QUEEN || pt == KING)
        b.major_hash ^= key;
}

// Place a piece on a square (square must be empty)
[[gnu::always_inline]] static inline void put_piece(Board& b, Piece p, Square s) {
    b.piece_on[s]            = p;
    b.pieces[type_of(p)]    |= square_bb(s);
    b.by_color[color_of(p)] |= square_bb(s);
    b.hash ^= Zobrist::piece_square[p][s];
    if (type_of(p) == PAWN)
        b.pawn_hash ^= Zobrist::piece_square[p][s];
    else
        piece_class_keys(b, p, Zobrist::piece_square[p][s]);
    // The piece joins its side's sums: its material value, and the
    // middlegame and endgame weights of its square.
    PsqAccumulator& acc  = b.psq[color_of(p)];
    const int       slot = pst_slot(color_of(p), type_of(p), s);
    acc.mg       += eval_weights[slot];
    acc.eg       += eval_weights[slot + 1];
    acc.material += PIECE_VALUE[type_of(p)];
}

// Remove the piece on a square (square must be occupied)
[[gnu::always_inline]] static inline void remove_piece(Board& b, Square s) {
    Piece p = b.piece_on[s];
    b.piece_on[s]             = NO_PIECE;
    b.pieces[type_of(p)]    &= ~square_bb(s);
    b.by_color[color_of(p)] &= ~square_bb(s);
    b.hash ^= Zobrist::piece_square[p][s];
    if (type_of(p) == PAWN)
        b.pawn_hash ^= Zobrist::piece_square[p][s];
    else
        piece_class_keys(b, p, Zobrist::piece_square[p][s]);
    // The piece leaves its side's sums: exactly the entries put_piece()
    // added for this piece on this square.
    PsqAccumulator& acc  = b.psq[color_of(p)];
    const int       slot = pst_slot(color_of(p), type_of(p), s);
    acc.mg       -= eval_weights[slot];
    acc.eg       -= eval_weights[slot + 1];
    acc.material -= PIECE_VALUE[type_of(p)];
}

// Move a piece from one square to another (destination must be empty)
[[gnu::always_inline]] static inline void move_piece(Board& b, Square from, Square to) {
    Piece    p    = b.piece_on[from];
    Bitboard mask = square_bb(from) | square_bb(to);
    b.piece_on[from]          = NO_PIECE;
    b.piece_on[to]            = p;
    b.pieces[type_of(p)]    ^= mask;
    b.by_color[color_of(p)] ^= mask;
    b.hash ^= Zobrist::piece_square[p][from];
    b.hash ^= Zobrist::piece_square[p][to];
    if (type_of(p) == PAWN) {
        b.pawn_hash ^= Zobrist::piece_square[p][from];
        b.pawn_hash ^= Zobrist::piece_square[p][to];
    }
    else
        piece_class_keys(b, p, Zobrist::piece_square[p][from]
                               ^ Zobrist::piece_square[p][to]);
    // Same piece on another square: its material value stays in the sums,
    // and its piece-square weights change from the origin square's to the
    // destination's.
    PsqAccumulator& acc       = b.psq[color_of(p)];
    const int       from_slot = pst_slot(color_of(p), type_of(p), from);
    const int       to_slot   = pst_slot(color_of(p), type_of(p), to);
    acc.mg += eval_weights[to_slot]     - eval_weights[from_slot];
    acc.eg += eval_weights[to_slot + 1] - eval_weights[from_slot + 1];
}

// =============================================================================
// BOARD CONSTRUCTOR
// =============================================================================

Board::Board() {
    for (int i = 0; i < 7;  i++) pieces[i]   = 0;
    for (int i = 0; i < 2;  i++) by_color[i] = 0;
    for (int i = 0; i < 64; i++) piece_on[i]  = NO_PIECE;
    side_to_move     = WHITE;
    castling_rights  = NO_CASTLING;
    ep_square        = NO_SQUARE;
    half_move_clock  = 0;
    plies_from_null  = 0;  // no null move yet: the window starts here
    full_move_number = 1;
    hash             = 0;
    pawn_hash        = 0;
    // No pieces, so every key over a class of pieces is zero too.
    minor_hash       = 0;
    major_hash       = 0;
    nonpawn_hash[WHITE] = nonpawn_hash[BLACK] = 0;
    // No pieces, so both sides' material and piece-square sums are zero.
    for (int c = 0; c < 2; c++) psq[c] = PsqAccumulator{ 0, 0, 0 };
    history_ply      = 0;
    game_ply         = 0;
}

// =============================================================================
// EN PASSANT RIGHT
// =============================================================================
// A double pawn push skips a square, and on the next move an enemy pawn
// beside the pushed one may capture it as if it had stopped there. That
// square becomes the board's ep_square -- and its file's key enters the
// hash -- only when such a capture is legal. Two positions with the same
// pieces, side to move and castling rights are the same position for the
// repetition rule unless their legal moves differ, and a capture that no
// pawn can play, or that would leave its own king attacked, changes nothing
// about the legal moves. Recording the square anyway gave one position two
// hashes, depending on how it was reached.
//
// The test plays each possible capture on the occupancy alone: the
// capturing pawn leaves its square and lands on the skipped one, and the
// pushed pawn disappears. The capture is legal if no enemy piece then
// attacks the capturing side's king. The king does not move in an en
// passant capture, so its square is known; the sliders are looked up
// through the new occupancy, which is what catches every way the capture
// can expose the king -- a capturing pawn pinned on a diagonal or a file,
// the two pawns leaving the king's rank together and opening it to a rook
// or queen, a check that the capture does not answer. The pushed pawn is
// excluded from the attackers because it is captured; the board itself is
// not changed.
//
// ep is the skipped square and capturer the side that would capture (the
// side to move after the push). The caller guarantees what make_move()
// guarantees by construction and set_fen() checks first: ep is empty, and
// the pushed pawn stands right past it as seen from the capturer.
static bool can_capture_en_passant(const Board& b, Square ep, Color capturer) {
    // The capturer's pawns that attack ep stand on the squares a pawn of
    // the other color would attack from ep. Usually there is none, and the
    // test ends here.
    Bitboard pawns = pawn_attack(~capturer, ep) & b.piece_bb(capturer, PAWN);
    if (!pawns)
        return false;

    // One rank is 8 squares. White captures toward rank 6, so Black's
    // pushed pawn stands on rank 5, below ep; Black captures toward rank 3,
    // with White's pawn on rank 4, above ep.
    const Square   pushed = (capturer == WHITE) ? Square(ep - 8) : Square(ep + 8);
    const Square   king   = b.king_square(capturer);
    const Bitboard enemy  = b.all_pieces(~capturer) & ~square_bb(pushed);

    while (pawns) {
        const Square   from = pop_lsb(pawns);
        const Bitboard occ  = (b.occupancy() ^ square_bb(from) ^ square_bb(pushed))
                            | square_bb(ep);
        if (!(b.all_attackers_to(king, occ) & enemy))
            return true;
    }
    return false;
}

// =============================================================================
// FEN PARSING
// =============================================================================
// FEN format: "<pieces> <side> <castling> <ep> [<halfmove> [<fullmove>]]"
// Example:    "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
//
// Piece placement: ranks from 8 down to 1, separated by '/'.
//   Uppercase letters = White pieces, lowercase = Black pieces.
//   Digits = consecutive empty squares.
// The two move counters are optional (EPD-style records omit them); when
// absent they keep their defaults, 0 and 1.
//
// The FEN comes from outside the engine (a GUI, a test file, a tuning
// dataset), so nothing in it is trusted. It is parsed onto a scratch board
// and checked, and only a position the engine can search safely replaces
// the current one: on failure *this is left untouched and the function
// returns false, with a short ASCII reason in *error when error is not
// null. What is checked, and why each check exists:
//
//   - Syntax of every field. The old parser trusted the input: an extra
//     rank or an over-long rank wrote outside the board, a malformed en
//     passant field indexed outside the Zobrist table.
//   - Exactly one king per side. Every attack and legality query reads
//     king_square(), which is undefined on an empty king bitboard.
//   - No pawn on the first or last rank. Pawn pushes from the last rank
//     would leave the board.
//   - The side not to move is not in check. Otherwise the search could
//     capture a king, and every king query after that is undefined.
//   - Reachable material: at most 8 pawns per side, and pawns plus
//     promoted pieces at most 8. Unreachable material (dozens of queens)
//     can exceed MAX_MOVES and overflow the fixed-size move lists.
//
// Two harmless inconsistencies are normalized instead of rejected, as
// other engines do, because tools often export them:
//
//   - A castling right whose king or rook is not on its original square
//     is dropped. Kept, it would let the generator produce a castling move
//     that moves pieces which are not there.
//   - An en passant square that does not describe a double push that just
//     happened (wrong rank for the side to move, no enemy pawn in front of
//     it, or the square or the pawn's origin occupied) is dropped.
//
// And an en passant square that does describe one is kept only if the side
// to move can capture there legally, the rule make_move() follows (see EN
// PASSANT RIGHT above). FEN writers differ on this point -- some record the
// square after every double push, others only when a capture is possible --
// and both forms of the same position must get the same hash.

// Field counts of a FEN record. The first four fields (placement, side to
// move, castling rights, en passant square) are mandatory; the last two
// (half-move clock, full-move number) are optional, because EPD-style
// records and many tools omit them.
constexpr int FEN_MIN_FIELDS = 4;
constexpr int FEN_MAX_FIELDS = 6;

// Longest move counter accepted, in decimal digits. Nine digits cap the
// value at 999,999,999, which leaves more than a billion increments of
// headroom below INT_MAX (2,147,483,647): no game can make the
// half_move_clock++ / full_move_number++ in make_move() overflow. A tenth
// digit could already be within one game of the limit.
constexpr size_t FEN_COUNTER_MAX_DIGITS = 9;

// Records a failure reason for the caller (if it wants one) and returns
// false, so every check below can fail in a single statement.
static bool fen_fail(std::string* error, const std::string& reason) {
    if (error) *error = reason;
    return false;
}

// Parses an optional FEN move counter: an unsigned decimal of at most
// FEN_COUNTER_MAX_DIGITS digits. No sign is accepted (a counter is never
// negative), and the digit limit makes overflow impossible both here and
// in the increments that follow during the game (see the constant).
static bool parse_fen_counter(const std::string& s, int& out) {
    if (s.empty() || s.size() > FEN_COUNTER_MAX_DIGITS) return false;
    int value = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;  // digits only
        value = value * 10 + (c - '0');
    }
    out = value;
    return true;
}

// Lowercase color name for the failure reasons.
static const char* fen_color_name(Color c) {
    return (c == WHITE) ? "white" : "black";
}

// Failure reason for a rank that does not add up to eight squares.
// 'rank' is 0-based (0 = rank 1); the message uses the board's numbering.
static std::string fen_rank_reason(int rank) {
    return "rank " + std::to_string(rank + 1) + " does not have 8 squares";
}

bool Board::set_fen(const std::string& fen, std::string* error) {
    // --- 0. Split into fields: four required, two optional counters ---
    // Whitespace-separated tokens. A seventh token is rejected as soon as
    // it appears (it would not fit the array, and no valid FEN has one).
    std::istringstream ss(fen);
    std::string field[FEN_MAX_FIELDS];
    std::string token;
    int fields = 0;
    while (ss >> token) {
        if (fields == FEN_MAX_FIELDS) return fen_fail(error, "too many fields");
        field[fields++] = token;
    }
    if (fields < FEN_MIN_FIELDS) return fen_fail(error, "not enough fields");

    // Everything is built on a scratch board; *this is assigned only once
    // the whole FEN has been accepted, so a failure at any step below
    // leaves the caller's board exactly as it was. The scratch board starts
    // empty -- no pieces, zero keys, zero material and piece-square sums --
    // and step 1 places every piece with put_piece(), the helper that also
    // maintains them during play, so the piece part of the keys and the
    // sums come out added up from scratch.
    Board b;

    // --- 1. Piece placement ---
    // Ranks come from 8 down to 1, each read from file a to h. 'file'
    // counts the squares already described on the current rank, so a rank
    // is complete exactly when it reaches 8.
    int rank = 7, file = 0;  // Start at a8 (rank 8, file a)
    for (char c : field[0]) {
        if (c == '/') {
            // End of a rank: it must describe exactly 8 squares, and there
            // is no rank below rank 1 (rank == 0) to move on to.
            if (file != 8) return fen_fail(error, fen_rank_reason(rank));
            if (rank == 0) return fen_fail(error, "piece placement must have 8 ranks");
            rank--;
            file = 0;
        } else if (c >= '1' && c <= '8') {
            // A digit skips that many empty squares; together with what
            // came before it may not run past the h-file.
            file += (c - '0');
            if (file > 8) return fen_fail(error, fen_rank_reason(rank));
        } else {
            // A piece letter: uppercase is White, lowercase is Black. Any
            // other character falls through to NO_PIECE_TYPE and fails.
            Color     col = (c >= 'a' && c <= 'z') ? BLACK : WHITE;
            PieceType pt;
            switch (c) {
                case 'P': case 'p': pt = PAWN;   break;
                case 'N': case 'n': pt = KNIGHT; break;
                case 'B': case 'b': pt = BISHOP; break;
                case 'R': case 'r': pt = ROOK;   break;
                case 'Q': case 'q': pt = QUEEN;  break;
                case 'K': case 'k': pt = KING;   break;
                default:            pt = NO_PIECE_TYPE; break;
            }
            if (pt == NO_PIECE_TYPE) {
                // Echo the character only if it is printable ASCII: the
                // reason reaches stdout, which must stay ASCII.
                if (c > ' ' && c <= '~')
                    return fen_fail(error, std::string("unknown piece '") + c + "'");
                return fen_fail(error, "unknown character in piece placement");
            }
            // The rank is already full: a piece here would be off the
            // board. (The old parser wrote it anyway, outside the board.)
            if (file > 7) return fen_fail(error, fen_rank_reason(rank));
            put_piece(b, make_piece(col, pt), make_square(file, rank));
            file++;
        }
    }
    // The placement must end on rank 1, with that rank complete too.
    if (rank != 0) return fen_fail(error, "piece placement must have 8 ranks");
    if (file != 8) return fen_fail(error, fen_rank_reason(rank));

    // --- 2. Side to move ---
    // Exactly "w" or "b". The old parser took anything that was not "w"
    // as Black.
    if      (field[1] == "w") b.side_to_move = WHITE;
    else if (field[1] == "b") b.side_to_move = BLACK;
    else return fen_fail(error, "side to move must be w or b");

    // --- 3. Castling rights: "-" or each of K, Q, k, q at most once ---
    // Only the syntax is checked here; whether each right is still
    // possible on this board is decided in step 10.
    uint8_t rights = NO_CASTLING;
    if (field[2] != "-") {
        for (char c : field[2]) {
            // Map the letter to its right; anything else maps to
            // NO_CASTLING and is rejected below.
            uint8_t r = (c == 'K') ? WHITE_KINGSIDE
                      : (c == 'Q') ? WHITE_QUEENSIDE
                      : (c == 'k') ? BLACK_KINGSIDE
                      : (c == 'q') ? BLACK_QUEENSIDE
                      : NO_CASTLING;
            // Unknown letter, or a letter already seen ("KK").
            if (r == NO_CASTLING || (rights & r))
                return fen_fail(error, "bad castling field");
            // The | of two uint8_t is an int; the cast keeps the field's
            // type (and keeps -Wconversion builds quiet).
            rights = uint8_t(rights | r);
        }
    }

    // --- 4. En passant square: "-" or a square name ---
    // Only the syntax is checked here (a file a-h followed by a rank 1-8);
    // whether the square describes a real double push is step 11. The old
    // parser read any two characters and could index outside the Zobrist
    // table with them.
    Square ep = NO_SQUARE;
    if (field[3] != "-") {
        const std::string& e = field[3];
        if (e.size() != 2 || e[0] < 'a' || e[0] > 'h' || e[1] < '1' || e[1] > '8')
            return fen_fail(error, "bad en passant field");
        ep = make_square(e[0] - 'a', e[1] - '1');
    }

    // --- 5. Move counters (optional) ---
    // When a counter is absent it keeps the Board() default: 0 for the
    // half-move clock, 1 for the full-move number.
    if (fields >= 5 && !parse_fen_counter(field[4], b.half_move_clock))
        return fen_fail(error, "bad half-move clock");
    if (fields >= 6 && !parse_fen_counter(field[5], b.full_move_number))
        return fen_fail(error, "bad full-move number");

    // --- 6. Exactly one king per side ---
    // king_square() takes the lowest bit of the king bitboard: with no
    // king that is undefined, with two it silently picks one.
    for (Color c : { WHITE, BLACK }) {
        int kings = popcount(b.piece_bb(c, KING));
        if (kings == 0)
            return fen_fail(error, std::string(fen_color_name(c)) + " has no king");
        if (kings > 1)
            return fen_fail(error, std::string(fen_color_name(c)) + " has more than one king");
    }

    // --- 7. No pawn on the first or last rank ---
    // A pawn there cannot exist in a game, and a push from the last rank
    // would compute a square off the board.
    if (b.pieces[PAWN] & (RANK_1_BB | RANK_8_BB))
        return fen_fail(error, "pawn on the first or last rank");

    // --- 8. Reachable material ---
    // A piece beyond the initial set (a third knight, a second queen, ...)
    // can only come from a promotion, and every promotion consumes a pawn.
    // So, per side: at most 8 pawns, and pawns plus promoted pieces at
    // most 8. The initial set is 2 knights, 2 bishops, 2 rooks, 1 queen.
    for (Color c : { WHITE, BLACK }) {
        int pawns    = popcount(b.piece_bb(c, PAWN));
        int promoted = std::max(0, popcount(b.piece_bb(c, KNIGHT)) - 2)
                     + std::max(0, popcount(b.piece_bb(c, BISHOP)) - 2)
                     + std::max(0, popcount(b.piece_bb(c, ROOK))   - 2)
                     + std::max(0, popcount(b.piece_bb(c, QUEEN))  - 1);
        if (pawns > 8 || pawns + promoted > 8)
            return fen_fail(error, std::string("impossible material for ") + fen_color_name(c));
    }

    // --- 9. The side not to move must not be in check ---
    // is_attacked(square, color) asks whether 'color' attacks 'square':
    // here, whether the side to move attacks the other king. If it does,
    // the side to move could capture a king.
    Color us   = b.side_to_move;
    Color them = ~us;
    if (b.is_attacked(b.king_square(them), us))
        return fen_fail(error, "side not to move is in check");

    // --- 10. Normalize castling rights ---
    // A right survives only with its king and rook on their original
    // squares (e1/h1, e1/a1, e8/h8, e8/a8). The masks are cast back to
    // uint8_t because ~ promotes its operand to int.
    if (b.piece_on[E1] != W_KING) rights &= uint8_t(~(WHITE_KINGSIDE | WHITE_QUEENSIDE));
    if (b.piece_on[H1] != W_ROOK) rights &= uint8_t(~WHITE_KINGSIDE);
    if (b.piece_on[A1] != W_ROOK) rights &= uint8_t(~WHITE_QUEENSIDE);
    if (b.piece_on[E8] != B_KING) rights &= uint8_t(~(BLACK_KINGSIDE | BLACK_QUEENSIDE));
    if (b.piece_on[H8] != B_ROOK) rights &= uint8_t(~BLACK_KINGSIDE);
    if (b.piece_on[A8] != B_ROOK) rights &= uint8_t(~BLACK_QUEENSIDE);
    b.castling_rights = rights;

    // --- 11. Normalize the en passant square ---
    // It survives only if it describes a double push the opponent just
    // made -- rank 6 with White to move (rank 3 with Black), the pushed
    // pawn directly in front of it, and both the square and the pawn's
    // origin empty -- and the side to move can capture on it legally. The
    // first three tests establish what can_capture_en_passant() requires,
    // so it runs last. One rank is 8 squares: with White to move, Black's
    // pawn went from ep + 8 (its origin) to ep - 8 (where it stands);
    // mirrored for Black.
    b.ep_square = NO_SQUARE;
    Bitboard ep_rank = (us == WHITE) ? RANK_6_BB : RANK_3_BB;
    if (ep != NO_SQUARE && (square_bb(ep) & ep_rank)) {
        Square pawn_sq   = (us == WHITE) ? Square(ep - 8) : Square(ep + 8);
        Square origin_sq = (us == WHITE) ? Square(ep + 8) : Square(ep - 8);
        if (b.piece_on[pawn_sq]   == make_piece(them, PAWN)
            && b.piece_on[ep]        == NO_PIECE
            && b.piece_on[origin_sq] == NO_PIECE
            && can_capture_en_passant(b, ep, us))
            b.ep_square = ep;
    }

    // --- 12. Hash: pieces are already in (put_piece), add the rest ---
    // The castling key is XORed in unconditionally, even for "no rights":
    // the hash always carries Zobrist::castling[current rights] (make_move()
    // swaps the old key for the new one), so a position reached by moves
    // and the same position set from a FEN hash alike. The en passant key
    // is present only while a square is set, the same convention
    // make_move() follows.
    if (b.side_to_move == BLACK)
        b.hash ^= Zobrist::side_to_move;
    b.hash ^= Zobrist::castling[b.castling_rights];
    if (b.ep_square != NO_SQUARE)
        b.hash ^= Zobrist::en_passant[file_of(b.ep_square)];

    // Everything accepted: replace the position in one assignment.
    *this = b;
    return true;
}

// =============================================================================
// FEN OUTPUT
// =============================================================================

std::string Board::get_fen() const {
    std::string fen;

    // --- 1. Piece placement ---
    // Index into this string using the Piece enum value (0..14)
    static const char piece_chars[] = ".PNBRQK..pnbrqk";
    for (int rank = 7; rank >= 0; rank--) {
        int empty = 0;
        for (int file = 0; file < 8; file++) {
            Square s = make_square(file, rank);
            Piece  p = piece_on[s];
            if (p == NO_PIECE) {
                empty++;
            } else {
                if (empty) { fen += char('0' + empty); empty = 0; }
                fen += piece_chars[p];
            }
        }
        if (empty) fen += char('0' + empty);
        if (rank > 0) fen += '/';
    }

    // --- 2. Side to move ---
    fen += (side_to_move == WHITE) ? " w " : " b ";

    // --- 3. Castling rights ---
    if (castling_rights == NO_CASTLING) {
        fen += '-';
    } else {
        if (castling_rights & WHITE_KINGSIDE)  fen += 'K';
        if (castling_rights & WHITE_QUEENSIDE) fen += 'Q';
        if (castling_rights & BLACK_KINGSIDE)  fen += 'k';
        if (castling_rights & BLACK_QUEENSIDE) fen += 'q';
    }

    // --- 4. En passant square ---
    // Present only when a legal en passant capture exists: the board holds
    // no other kind (see EN PASSANT RIGHT).
    fen += ' ';
    fen += (ep_square != NO_SQUARE) ? square_to_string(ep_square) : "-";

    // --- 5. Move clocks ---
    fen += ' ';
    fen += std::to_string(half_move_clock);
    fen += ' ';
    fen += std::to_string(full_move_number);

    return fen;
}

void Board::set_startpos() {
    // A constant, valid FEN: set_fen() cannot fail here.
    bool ok = set_fen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");
    assert(ok);
    (void)ok;
}

// =============================================================================
// ATTACK QUERIES
// =============================================================================

// Returns true if square 's' is attacked by any piece of color 'c'.
// Uses reverse attack logic: pretend there is a piece of each type on 's'
// and check if it attacks any piece of that type belonging to 'c'.
bool Board::is_attacked(Square s, Color c) const {
    Bitboard occ = occupancy();

    if (pawn_attack(~c, s)    & piece_bb(c, PAWN))   return true;
    if (knight_attack(s)      & piece_bb(c, KNIGHT)) return true;
    if (king_attack(s)        & piece_bb(c, KING))   return true;
    if (bishop_attack(s, occ) & (piece_bb(c, BISHOP) | piece_bb(c, QUEEN))) return true;
    if (rook_attack(s, occ)   & (piece_bb(c, ROOK)   | piece_bb(c, QUEEN))) return true;
    return false;
}

// Returns a bitboard of all pieces of color 'c' that attack square 's'.
// The move generator uses it to find the pieces giving check: with the side
// to move's king as 's' and the opponent as 'c' (evasion_targets() in
// movegen.cpp).
Bitboard Board::attackers_to(Square s, Color c) const {
    Bitboard occ = occupancy();
    Bitboard att = 0;

    att |= pawn_attack(~c, s)    & piece_bb(c, PAWN);
    att |= knight_attack(s)      & piece_bb(c, KNIGHT);
    att |= king_attack(s)        & piece_bb(c, KING);
    att |= bishop_attack(s, occ) & (piece_bb(c, BISHOP) | piece_bb(c, QUEEN));
    att |= rook_attack(s, occ)   & (piece_bb(c, ROOK)   | piece_bb(c, QUEEN));
    return att;
}

// Returns a bitboard of ALL pieces (both colors) that attack square 's',
// using the provided occupancy for slider computation. Pawns, knights, and
// kings use fixed attack patterns (not affected by occupancy); sliders
// (bishops, rooks, queens) use the given occ for x-ray discovery.
// Used by SEE: as pieces are removed from the exchange, the occupancy
// shrinks and sliders behind the removed piece become visible.
Bitboard Board::all_attackers_to(Square s, Bitboard occ) const {
    return (pawn_attack(BLACK, s)  & piece_bb(WHITE, PAWN))
         | (pawn_attack(WHITE, s)  & piece_bb(BLACK, PAWN))
         | (knight_attack(s)       & (pieces[KNIGHT]))
         | (king_attack(s)         & (pieces[KING]))
         | (bishop_attack(s, occ)  & (pieces[BISHOP] | pieces[QUEEN]))
         | (rook_attack(s, occ)    & (pieces[ROOK]   | pieces[QUEEN]));
}

// Returns a bitboard of ALL squares attacked by color 'c'.
// Used in king safety evaluation (eval.cpp). Available for future use
// in mobility scoring and other positional terms.
Bitboard Board::attacked_by(Color c) const {
    Bitboard result = 0;
    Bitboard occ    = occupancy();

    // Pawns: batch shift is faster than a per-square loop
    result |= pawn_attacks_bb(c, piece_bb(c, PAWN));

    Bitboard knights = piece_bb(c, KNIGHT);
    while (knights) result |= knight_attack(pop_lsb(knights));

    result |= king_attack(king_square(c));

    Bitboard diag = piece_bb(c, BISHOP) | piece_bb(c, QUEEN);
    while (diag) result |= bishop_attack(pop_lsb(diag), occ);

    Bitboard straight = piece_bb(c, ROOK) | piece_bb(c, QUEEN);
    while (straight) result |= rook_attack(pop_lsb(straight), occ);

    return result;
}

// Returns true if the side to move's king is currently in check.
bool Board::in_check() const {
    return is_attacked(king_square(side_to_move), ~side_to_move);
}

// =============================================================================
// MAKE MOVE
// =============================================================================

// Castling rights update mask indexed by square.
// When a piece moves FROM or TO a castling-relevant square, we AND the current
// castling rights with this mask to revoke the affected right(s).
// Squares not involved in castling have mask 15 (0b1111 = keep all rights).
static const uint8_t CASTLING_RIGHTS_MASK[64] = {
    // a1                          e1 (white king)              h1
    uint8_t(~WHITE_QUEENSIDE), 15, 15, 15, uint8_t(~(WHITE_KINGSIDE|WHITE_QUEENSIDE)), 15, 15, uint8_t(~WHITE_KINGSIDE),
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    // a8                          e8 (black king)              h8
    uint8_t(~BLACK_QUEENSIDE), 15, 15, 15, uint8_t(~(BLACK_KINGSIDE|BLACK_QUEENSIDE)), 15, 15, uint8_t(~BLACK_KINGSIDE)
};

// =============================================================================
// HISTORY PUSH (with compaction)
// =============================================================================
// Returns the next free history slot. When the window is full, the oldest
// half is discarded and the newest HISTORY_COMPACT_KEEP entries slide to the
// front, so no input -- however long the game or the "position" move list --
// can ever write past the end of history[].
//
// Discarding old entries is safe by construction:
//   - Repetition detection scans back at most half_move_clock plies, and
//     the fifty-move rule caps that at 100 -- far inside the kept window.
//     Positions older than the last irreversible move cannot repeat anyway.
//   - unmake_move()/unmake_null_move() pop relative to history_ply. A live
//     search holds at most MAX_PLY pending frames, all among the newest
//     entries; the static_assert in board.h guarantees they survive the
//     compaction (their indices shift, but shift consistently, and nothing
//     outside this struct holds pointers or absolute indices into the
//     array).
//   - game_ply is a pure counter, not an index; it keeps reporting the true
//     game length.
//
// Cost: one predictable branch per push. The memmove itself (16 KB:
// HISTORY_COMPACT_KEEP entries of 32 bytes) runs once every
// HISTORY_COMPACT_KEEP plies past the window size -- that is, only in games
// beyond ~450 moves -- and takes nanoseconds.
StateInfo& Board::push_history() {
    if (history_ply >= MAX_GAME_HISTORY) {
        std::memmove(&history[0],
                     &history[MAX_GAME_HISTORY - HISTORY_COMPACT_KEEP],
                     HISTORY_COMPACT_KEEP * sizeof(StateInfo));
        history_ply = HISTORY_COMPACT_KEEP;
    }
    return history[history_ply++];
}

void Board::make_move(Move m) {
    // Save irreversible state before modifying anything
    StateInfo& st      = push_history();
    st.captured_piece  = NO_PIECE;
    st.ep_square       = ep_square;
    st.castling_rights = castling_rights;
    st.half_move_clock = half_move_clock;
    st.plies_from_null = plies_from_null;
    st.hash            = hash;
    st.pawn_hash       = pawn_hash;
    game_ply++;
    plies_from_null++;  // one more ply since the last null move

    Square   from = from_sq(m);
    Square   to   = to_sq(m);
    MoveType mt   = move_type(m);
    Piece    pc   = piece_on[from];
    Color    us   = side_to_move;
    Color    them = ~us;

    // Reset half-move clock on pawn moves or captures; increment otherwise
    if (type_of(pc) == PAWN || piece_on[to] != NO_PIECE)
        half_move_clock = 0;
    else
        half_move_clock++;

    // Remove the old en passant contribution from the hash before clearing it
    if (ep_square != NO_SQUARE)
        hash ^= Zobrist::en_passant[file_of(ep_square)];
    ep_square = NO_SQUARE;

    if (mt == NORMAL) {
        if (piece_on[to] != NO_PIECE) {
            st.captured_piece = piece_on[to];
            remove_piece(*this, to);
        }
        move_piece(*this, from, to);

        // A double pawn push skips a square the opponent may capture on en
        // passant. It becomes the en passant square, with its key in the
        // hash, only if that capture is legal (see EN PASSANT RIGHT). The
        // pushed pawn is already on its new square, so the test sees the
        // position after the push; the capturer is the opponent, whose turn
        // it is once this move is complete.
        if (type_of(pc) == PAWN && std::abs(int(to) - int(from)) == 16) {
            Square skipped = Square((int(from) + int(to)) / 2);
            if (can_capture_en_passant(*this, skipped, them)) {
                ep_square = skipped;
                hash ^= Zobrist::en_passant[file_of(ep_square)];
            }
        }
    }
    else if (mt == PROMOTION) {
        if (piece_on[to] != NO_PIECE) {
            st.captured_piece = piece_on[to];
            remove_piece(*this, to);
        }
        remove_piece(*this, from);
        put_piece(*this, make_piece(us, promotion_type(m)), to);
    }
    else if (mt == EN_PASSANT) {
        // The captured pawn sits one rank behind the destination square
        Square cap_sq = (us == WHITE) ? Square(to - 8) : Square(to + 8);
        st.captured_piece = piece_on[cap_sq];
        remove_piece(*this, cap_sq);
        move_piece(*this, from, to);
    }
    else if (mt == CASTLING) {
        // King: e1->g1 or e1->c1 (White), e8->g8 or e8->c8 (Black)
        // Rook: h1->f1 or a1->d1 (White), h8->f8 or a8->d8 (Black)
        bool   kingside  = (to > from);
        Square rook_from = (us == WHITE) ? (kingside ? H1 : A1) : (kingside ? H8 : A8);
        Square rook_to   = (us == WHITE) ? (kingside ? F1 : D1) : (kingside ? F8 : D8);
        move_piece(*this, from, to);
        move_piece(*this, rook_from, rook_to);
    }

    // Revoke any castling rights affected by this move
    hash ^= Zobrist::castling[castling_rights];
    castling_rights &= CASTLING_RIGHTS_MASK[from];
    castling_rights &= CASTLING_RIGHTS_MASK[to];
    hash ^= Zobrist::castling[castling_rights];

    // Flip side to move
    side_to_move = them;
    hash ^= Zobrist::side_to_move;

    // Full move number increments after Black's move
    if (side_to_move == WHITE)
        full_move_number++;
}

// =============================================================================
// UNMAKE MOVE
// =============================================================================

void Board::unmake_move(Move m) {
    StateInfo& st = history[--history_ply];
    game_ply--;

    // The side that made the move is now ~side_to_move
    side_to_move  = ~side_to_move;
    Color us      = side_to_move;
    Color them    = ~us;  // Used in EN_PASSANT case to restore captured pawn

    Square   from = from_sq(m);
    Square   to   = to_sq(m);
    MoveType mt   = move_type(m);

    if (side_to_move == BLACK)
        full_move_number--;

    // Restore piece positions first. move_piece/put_piece/remove_piece also
    // XOR hash and pawn_hash incrementally, but both are overwritten from st
    // below, so those side effects are discarded. What matters here is the
    // rest of what the helpers update: the bitboards, piece_on, psq and the
    // keys over classes of pieces. Running them in reverse undoes
    // make_move()'s calls entry by entry: those keys get back exactly their
    // value before the move (each XOR is undone by the same XOR), and so
    // does psq (integer sums). Neither needs a saved copy.
    if (mt == NORMAL) {
        move_piece(*this, to, from);
        if (st.captured_piece != NO_PIECE)
            put_piece(*this, st.captured_piece, to);
    }
    else if (mt == PROMOTION) {
        remove_piece(*this, to);
        put_piece(*this, make_piece(us, PAWN), from);
        if (st.captured_piece != NO_PIECE)
            put_piece(*this, st.captured_piece, to);
    }
    else if (mt == EN_PASSANT) {
        move_piece(*this, to, from);
        Square cap_sq = (us == WHITE) ? Square(to - 8) : Square(to + 8);
        put_piece(*this, make_piece(them, PAWN), cap_sq);
    }
    else if (mt == CASTLING) {
        bool   kingside  = (to > from);
        Square rook_from = (us == WHITE) ? (kingside ? H1 : A1) : (kingside ? H8 : A8);
        Square rook_to   = (us == WHITE) ? (kingside ? F1 : D1) : (kingside ? F8 : D8);
        move_piece(*this, to, from);
        move_piece(*this, rook_to, rook_from);
    }

    // Restore all irreversible state from the history entry.
    // hash is restored LAST so that the piece-operation XORs above (which
    // also touch hash incrementally) are completely overridden -- the saved
    // hash is always correct and requires no manual reversal.
    ep_square       = st.ep_square;
    castling_rights = st.castling_rights;
    half_move_clock = st.half_move_clock;
    plies_from_null = st.plies_from_null;
    hash            = st.hash;
    pawn_hash       = st.pawn_hash;
}

// =============================================================================
// NULL MOVE
// =============================================================================
// A null move passes the turn without moving any piece.
// Used in null move pruning during search to get a quick beta cutoff estimate.

void Board::make_null_move() {
    StateInfo& st      = push_history();
    st.ep_square       = ep_square;
    st.castling_rights = castling_rights;
    st.half_move_clock = half_move_clock;
    st.plies_from_null = plies_from_null;
    st.hash            = hash;
    // A null move cannot change pawn placement, so this save/restore pair is
    // a no-op today. It is kept for symmetry with make_move(): every field
    // the unmake path restores is saved here, with no exceptions to
    // remember.
    st.pawn_hash       = pawn_hash;
    st.captured_piece  = NO_PIECE;
    game_ply++;

    // A new repetition window starts: below this null move, is_repetition()
    // compares with no position older than the one this pass creates.
    plies_from_null = 0;

    if (ep_square != NO_SQUARE) {
        hash ^= Zobrist::en_passant[file_of(ep_square)];
        ep_square = NO_SQUARE;
    }
    side_to_move = ~side_to_move;
    hash ^= Zobrist::side_to_move;

    // Mirror make_move(): full move number increments after Black's move.
    // Without this, unmake_null_move() decrements without a prior increment
    // whenever Black makes the null move, corrupting the counter.
    if (side_to_move == WHITE) full_move_number++;

    // half_move_clock is left as it is. It counts moves toward the 50-move
    // rule, and a pass is not a move: counting it brought the rule one ply
    // early in every null-move search.
}

void Board::unmake_null_move() {
    StateInfo& st   = history[--history_ply];
    game_ply--;

    ep_square       = st.ep_square;
    castling_rights = st.castling_rights;
    half_move_clock = st.half_move_clock;
    plies_from_null = st.plies_from_null;
    hash            = st.hash;
    pawn_hash       = st.pawn_hash;
    side_to_move    = ~side_to_move;

    if (side_to_move == BLACK)
        full_move_number--;
}

// =============================================================================
// MOVE LEGALITY
// =============================================================================
// A move is legal if:
//   1. The from-square contains a piece belonging to the side to move.
//   2. The move does not leave our own king in check.
//
// Check (1) is done first -- it is O(1) and avoids the expensive board copy
// for moves that come from a stale or hash-collided TT entry. Without this
// guard, make_move() on a from-square that has NO_PIECE (or the wrong color)
// silently "moves nothing", the king stays safe, and is_legal() incorrectly
// returns true -- causing illegal PV moves to be printed in long games where
// the TT is full of entries from earlier positions.

bool Board::is_legal(Move m) const {
    Square from = from_sq(m);
    Piece  p    = piece_on[from];

    // Reject immediately if from-square is empty or holds the opponent's piece.
    // This catches the most common source of ghost moves from TT collisions.
    if (p == NO_PIECE || color_of(p) != side_to_move)
        return false;

    // Full legality check: make the move on a copy and verify the king is safe.
    // After make_move(), side_to_move has flipped -- our king is ~copy.side_to_move.
    Board copy = *this;
    copy.make_move(m);
    return !copy.is_attacked(copy.king_square(~copy.side_to_move), copy.side_to_move);
}

// =============================================================================
// REPETITION DETECTION
// =============================================================================
// Returns true if the current position has appeared before in the line that
// led to it. We step back through the history 2 plies at a time (same side
// to move) and compare Zobrist hashes, at most
// min(half_move_clock, plies_from_null) plies back:
//
//   - half_move_clock: a capture or a pawn move cannot be undone, so no
//     position from before the last one can come back.
//   - plies_from_null: a null move is a pass, which the rules do not allow.
//     A position after it that matches one from before it closes a cycle
//     through the pass, which no real game can play, and scoring it as a
//     draw would distort the search the null move exists for. The position
//     the null move created stays within reach: a line that returns to it
//     does so with real moves only.
//
// history[i] holds the position before the move that pushed entry i, so the
// position k plies back is history[history_ply - k], and a window of w
// plies reaches back to history[history_ply - w]. For a null move that is
// exactly the position it created (plies_from_null was 0 there). The null
// move's own entry is in the history although neither clock counts it, but
// the window never spans it: when the null move came after the last capture
// or pawn move, half_move_clock counts the moves on both sides of it and
// plies_from_null only those after it, so plies_from_null is the window.

bool Board::is_repetition() const {
    const int window = std::min(half_move_clock, plies_from_null);
    for (int i = history_ply - 2;
         i >= 0 && i >= history_ply - window;
         i -= 2)
    {
        if (history[i].hash == hash)
            return true;
    }
    return false;
}

// The window's positions are those at plies first to history_ply, first
// being history_ply less the window of is_repetition() -- or 0, where the
// history kept begins --: history[p].hash holds the one at ply p (the
// position before the move made there), and the current one, at
// history_ply, is hash. Each is compared with the earlier ones of the
// window with the same side to move, from four plies back -- the shortest
// cycle that repeats a position. With the half-move clock at 100 at most,
// the window holds 101 positions: some 2,400 comparisons, which the
// ranking of the root asks for once per search.
bool Board::has_repeated() const {
    const int window = std::min(half_move_clock, plies_from_null);
    const int first  = std::max(0, history_ply - window);
    for (int p = history_ply; p - 4 >= first; p--) {
        const uint64_t key = (p == history_ply) ? hash : history[p].hash;
        for (int q = p - 4; q >= first; q -= 2)
            if (history[q].hash == key)
                return true;
    }
    return false;
}

// =============================================================================
// MOVE TO SAN
// =============================================================================
// Converts a move to Standard Algebraic Notation.
// Requires the board state BEFORE the move is made.
//
// Format rules:
//   Castling:    "O-O" or "O-O-O"
//   Pawn push:   "e4", "e8=Q"
//   Pawn capture:"exd5", "exd8=Q"
//   Piece move:  "Nf3", "Bxd5" -- with disambiguation if needed
//   Check:       appended "+"
//   Checkmate:   appended "#"
//
// Disambiguation: if two pieces of the same type can both reach the
// destination square legally, we append:
//   - the from-file if the files differ ("Rae1" vs "Rfe1")
//   - the from-rank if the files are the same ("R1e3" vs "R3e3")
//   - both if files and ranks both differ (rare, only in triple-ambiguity)

std::string Board::move_to_san(Move m) const {
    Square    from = from_sq(m);
    Square    to   = to_sq(m);
    MoveType  mt   = move_type(m);
    PieceType pt   = type_of(piece_on[from]);
    bool      cap  = (piece_on[to] != NO_PIECE) || (mt == EN_PASSANT);

    std::string san;

    // --- Castling ---
    if (mt == CASTLING)
        san = (to > from) ? "O-O" : "O-O-O";

    // --- Pawn ---
    else if (pt == PAWN) {
        if (cap) {
            san += char('a' + file_of(from));
            san += 'x';
        }
        san += char('a' + file_of(to));
        san += char('1' + rank_of(to));
        if (mt == PROMOTION) {
            san += '=';
            const char promo_chars[] = "NBRQ";
            san += promo_chars[promotion_type(m) - KNIGHT];
        }
    }
    // --- Piece ---
    else {
        static const char piece_char[] = " PNBRQK";
        san += piece_char[pt];

        // Disambiguation: find other legal moves by the same piece type to 'to'
        bool need_file = false;
        bool need_rank = false;
        MoveList all;
        generate_all_moves(*this, all);
        for (int i = 0; i < all.count; i++) {
            Move   other     = all.moves[i];
            Square other_from = from_sq(other);
            if (other_from == from)         continue;  // same piece
            if (to_sq(other) != to)         continue;  // different destination
            if (type_of(piece_on[other_from]) != pt) continue;  // different type
            if (!is_legal(other))           continue;  // illegal move

            // Another piece of the same type can reach 'to' legally
            if (file_of(other_from) != file_of(from))
                need_file = true;   // files differ: disambiguate by file
            else
                need_rank = true;   // same file: disambiguate by rank
        }

        if (need_file) san += char('a' + file_of(from));
        if (need_rank) san += char('1' + rank_of(from));
        if (cap)       san += 'x';
        san += char('a' + file_of(to));
        san += char('1' + rank_of(to));
    }

    // --- Check / Checkmate ---
    // Make the move on a copy and check if the opponent's king is in check.
    Board copy = *this;
    copy.make_move(m);
    if (copy.in_check()) {
        // Checkmate if no legal responses exist
        MoveList responses;
        generate_all_moves(copy, responses);
        bool has_legal = false;
        for (int i = 0; i < responses.count; i++) {
            if (copy.is_legal(responses.moves[i])) { has_legal = true; break; }
        }
        san += has_legal ? '+' : '#';
    }

    return san;
}

// =============================================================================
// PRINT BOARD
// =============================================================================

void Board::print() const {
    // Indexed by Piece enum value (0..15); entries 7 and 8 are unused gaps
    static const char* piece_str[] = {
        ".", "P", "N", "B", "R", "Q", "K", ".",
        ".", "p", "n", "b", "r", "q", "k", "."
    };

    std::cout << "\n  +-----------------+\n";
    for (int rank = 7; rank >= 0; rank--) {
        std::cout << "  " << (rank + 1) << "| ";
        for (int file = 0; file < 8; file++) {
            Square s = make_square(file, rank);
            std::cout << piece_str[piece_on[s]] << " ";
        }
        std::cout << "|\n";
    }
    std::cout << "  +-----------------+\n";
    std::cout << "    a b c d e f g h\n\n";
    std::cout << "  FEN:          " << get_fen() << "\n";
    std::cout << "  Side to move: " << (side_to_move == WHITE ? "White" : "Black") << "\n";
    std::cout << "  Hash:         0x" << std::hex << std::setw(16)
              << std::setfill('0') << hash << std::dec << "\n\n";
}
