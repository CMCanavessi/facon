// =============================================================================
// Last modified: 2026-12-07 11:50
// movepick.h -- Move pickers: the search's moves, one at a time, best first
//
// Alpha-beta search is fastest when the best move comes first: at a node
// where the first move already refutes the opponent's last move (a beta
// cutoff), no other move needs to be searched. The pickers hand the search
// its moves in order of promise, one per call to next(), and generate and
// order them only as far as the search actually gets. Most nodes cut off on
// the transposition table move or on a good capture, and those nodes never
// pay for generating and scoring their quiet moves.
//
// MovePicker -- the main search (negamax), and quiescence search in check --
// works in stages:
//
//   1. TT move         The best move stored for this position by an earlier
//                      search (the caller has checked that it is
//                      pseudo-legal here).
//   2. Good captures   Captures (en passant included) and queen promotions,
//                      the most valuable victim first and, between equal
//                      victims, the least valuable attacker first
//                      (MVV-LVA); a quiet queen promotion comes after every
//                      capture. A capture that loses material in the
//                      exchange on its square (SEE < 0) is not handed out
//                      here: it is set aside for stage 7.
//   3. Killer 1        The quiet moves that caused the two most recent beta
//   4. Killer 2        cutoffs at this ply, in sibling nodes.
//   5. Countermove     The quiet move that last refuted the opponent's
//                      previous move.
//   6. Quiet moves     Every other move that captures nothing and does not
//                      promote, by history score: how well the move has
//                      done in general (the butterfly table, indexed by its
//                      squares) plus how well it has done as a reply to the
//                      opponent's previous move (continuation history).
//   7. Bad captures    The captures set aside in stage 2, in MVV-LVA order.
//   8. Underpromotions Promotions to a rook, a bishop or a knight, in
//                      generation order: rarely the best move, so last.
//
// Stages 3 to 5 come from tables the search keeps across positions, so
// their moves may not exist in this one: each is handed out only if it is
// pseudo-legal here and still a quiet move. Every move is handed out once:
// a later stage skips any move an earlier stage already handed out.
//
// When the side to move is in check, the generated stages hold only the
// evasions: every stage is generated with the evasion mask (movegen.h), so
// a piece other than the king moves only to capture the checking piece or
// to block it, and a killer or the countermove is handed out only if it
// does one of the two or is a king move. The TT move is handed out as
// always. Every legal move is still handed out, in the same stages: the
// moves left out could only leave the king in check.
//
// CapturePicker -- quiescence search out of check, and ProbCut -- has stage
// 2 alone: the captures and queen promotions that do not lose material,
// best first. The captures that do are dropped, not deferred: both callers
// search only captures that can win something.
//
// Both pickers order lazily. A call to next() finds the best remaining move
// of the current stage and swaps it to the front, instead of sorting the
// whole list up front; the exchange (SEE) of a capture is computed only
// when it is about to be handed out, and only if its attacker is worth more
// than its victim (otherwise the capture cannot lose material). A stage's
// moves are generated when the picker reaches it, and the quiet moves not
// at all once the search has given up on every one of them (skip_quiets()).
// Between equal scores, captures go out in descending move encoding (their
// score is packed above the move's bits, see movepick.cpp) and quiet moves
// in the order found.
//
// Facon 1.8 -- Cabo
//   - New file. The search used to generate every move of a node, score
//     them all (move_score() in search.cpp) and sort them before trying the
//     first one. The pickers replace that, with the same order of tiers:
//     the TT move, the good captures, the killers, the countermove, the
//     quiet moves, the bad captures. Underpromotions, which used to sit
//     with the good captures, come last, and quiescence search and ProbCut
//     no longer see the capturing ones. The quiet moves are scored by the
//     sum of their two history entries, read when their stage begins.
//   - Static exchange evaluation, see(), moved here from search.cpp
//     unchanged: the pickers are its only users.
//   - Check evasions: MovePicker takes whether the side to move is in check
//     and, if it is, generates every stage with the evasion mask and hands
//     out a killer or the countermove only when it can be an evasion.
//     Quiescence search uses it for its positions in check, which
//     CapturePicker does not serve.
//   - skip_quiets() takes keep_checks. The search can now give up on the
//     quiet moves that give no check and still want the checks: the
//     killers, the countermove and the quiet stage then hand out only the
//     quiet moves that give check. gives_check() tells whether a move does,
//     with the check information computed once per picker, on first use.
//
// Facon 1.9 -- Vaina
//   - see() replaced by see_ge(), which tells whether a capture's exchange
//     reaches a threshold -- the question the pickers ask -- and answers as
//     soon as that is settled.
//   - Comment of usable_quiet(): a castling move's destination may hold its
//     castling rook (Chess960).
// =============================================================================

#pragma once

#include "types.h"
#include "board.h"
#include "movegen.h"

// =============================================================================
// STATIC EXCHANGE EVALUATION (SEE)
// =============================================================================
// Whether the capture sequence that move m starts on its destination square
// -- both sides recapturing with their least valuable piece, each free to
// stop when continuing would cost it -- leaves the side making m at least
// `threshold` ahead in material (0: it does not lose material). Defined in
// movepick.cpp, where the algorithm is documented.
bool see_ge(const Board& board, Move m, int threshold);

// =============================================================================
// MOVE PICKER (main search)
// =============================================================================

class MovePicker {
public:
    // board       -- the position; must stay unchanged between calls to
    //                next() (the search makes and unmakes each move before
    //                asking for the next).
    // in_check    -- whether the side to move is in check (board.in_check()),
    //                which every caller knows already. In check the picker
    //                generates only the evasions (see the file comment).
    // tt_move     -- the transposition table move, or MOVE_NONE. Must be
    //                MOVE_NONE or pseudo-legal in this position: the caller
    //                vets it with is_pseudo_legal(), because it needs the
    //                vetted move for its own decisions too.
    // killer1/2   -- this ply's killer moves (MOVE_NONE when empty). Vetted
    //                here.
    // countermove -- the remembered refutation of the opponent's previous
    //                move, or MOVE_NONE. Vetted here.
    // butterfly   -- the butterfly history of the side to move, indexed
    //                [from][to].
    // ch_row      -- the continuation-history row for the opponent's
    //                previous move, indexed [piece][to]; nullptr when there
    //                is no previous move (the root, after a null move).
    MovePicker(const Board& board, bool in_check, Move tt_move, Move killer1,
               Move killer2, Move countermove, const int (*butterfly)[64],
               const int (*ch_row)[64]);

    // The next move, or MOVE_NONE when every move has been handed out.
    Move next();

    // The caller will prune the quiet moves from here on -- every one, or
    // every one that gives no check (keep_checks) -- so the picker stops
    // producing them: the killers, the countermove and the quiet stage
    // hand out only the quiet moves still wanted, and when none is wanted
    // the quiet moves are not generated at all, if that stage has not
    // begun. The bad captures and the underpromotions still follow. The
    // search calls it when late move pruning or futility pruning prunes a
    // quiet move, since its tests then hold for every later quiet move
    // too, or for every later one that gives no check when the pruning
    // spares checks. The filter only narrows: after a call without
    // keep_checks, one with it does not bring the checks back. As for
    // next(), the board must be in the picker's position.
    void skip_quiets(bool keep_checks);

    // True when m, a pseudo-legal move of this position, gives check --
    // exactly so when m is legal (see gives_check() in movegen.h). The check
    // information is computed on the first call, once per picker, so a node
    // that never asks does not pay for it. The board must be in the
    // picker's position: m not made yet.
    bool gives_check(Move m) {
        if (!check_info_ready_)
            init_check_info();
        return ::gives_check(board_, check_info_, m);
    }

private:
    // The stages, in the order they run (see the file comment). The *_INIT
    // stages generate and score a list and fall through to the stage that
    // hands it out.
    enum Stage {
        TT_MOVE,
        CAPTURES_INIT,
        GOOD_CAPTURES,
        KILLER_1,
        KILLER_2,
        COUNTERMOVE,
        QUIETS_INIT,
        QUIETS,
        BAD_CAPTURES,
        UNDERPROMOTIONS_INIT,
        UNDERPROMOTIONS,
        DONE
    };

    // Which quiet moves the caller still wants (skip_quiets()), from the
    // widest to the narrowest; the filter only moves down this list.
    enum QuietFilter {
        ALL_QUIETS,     // every quiet move
        QUIET_CHECKS,   // only the quiet moves that give check
        NO_QUIETS       // none
    };

    // True when m can be handed out as a killer or as the countermove: not
    // MOVE_NONE, not the TT move, a quiet move here (nothing on its
    // destination, not en passant, not a promotion; or castling, whose
    // destination may hold the castling rook in Chess960), in check an
    // evasion (a king move, or a move to the evasion mask), and
    // pseudo-legal in this position.
    bool usable_quiet(Move m) const;

    // True when the killer or countermove m goes out: usable_quiet(), and
    // wanted by the quiet filter.
    bool wanted_quiet(Move m);

    // Drops from the quiet moves still to hand out, [cur_, end_), every
    // move that gives no check; the rest keep their scores and their order.
    void keep_only_checks();

    // Computes check_info_ for gives_check(). Kept out of line
    // ([[gnu::noinline]], movepick.cpp): it runs at most once per picker,
    // and inlined at its call sites -- the search's move loop among them --
    // it would only add to their code.
    void init_check_info();

    const Board& board_;
    const int  (*butterfly_)[64];
    const int  (*ch_row_)[64];

    // The squares a piece other than the king may move to: the evasion
    // mask (movegen.h) when the side to move is in check, every square
    // otherwise. Passed to every stage generator.
    const Bitboard evasion_mask_;

    // The special moves. A killer or the countermove that fails
    // usable_quiet() is reset to MOVE_NONE, so that later stages skip only
    // the moves actually handed out (generated moves are never MOVE_NONE).
    Move tt_move_;
    Move killer1_;
    Move killer2_;
    Move countermove_;

    Stage       stage_        = TT_MOVE;
    QuietFilter quiet_filter_ = ALL_QUIETS;

    // The check information of this position, valid once check_info_ready_
    // is set (gives_check()).
    CheckInfo check_info_;
    bool      check_info_ready_ = false;

    // One list serves every generated stage. The captures fill it first,
    // packed with their scores as in CapturePicker below (the selection
    // compares whole entries); the bad captures found among them move,
    // unpacked, to its front, into slots already handed out
    // ([0, end_bad_)). The quiet moves are generated after them, with
    // their scores in scores_, parallel to the list: a history score does
    // not fit beside a move in 32 bits. The underpromotions, last,
    // overwrite the list from the start. Bad captures plus quiet moves are
    // at most all the moves of a position, so MAX_MOVES always suffices.
    // cur_ is the next move to consider and end_ the end of the current
    // stage's moves.
    MoveList list_;
    int      scores_[MAX_MOVES];
    int      cur_     = 0;
    int      end_     = 0;
    int      end_bad_ = 0;
};

// =============================================================================
// CAPTURE PICKER (quiescence search and ProbCut)
// =============================================================================

class CapturePicker {
public:
    // Generates and scores the captures and queen promotions of the
    // position; board must stay unchanged between calls to next(). The side
    // to move must not be in check: a side in check needs all its evasions,
    // quiet ones included, which a MovePicker provides.
    explicit CapturePicker(const Board& board);

    // The next capture or queen promotion that does not lose material, best
    // first; MOVE_NONE when there are no more.
    Move next();

private:
    const Board& board_;

    // The captures and queen promotions, each entry packed with its
    // ordering score (see pack_capture_scores() in movepick.cpp): the move
    // in bits 0..15 and its MVV-LVA score above them. The selection
    // compares whole entries, so no score array is needed beside the list.
    // That halves the picker, and with it the stack frame of every
    // quiescence node -- one frame per ply of a capture line.
    CaptureList list_;
    int         cur_ = 0;
};
