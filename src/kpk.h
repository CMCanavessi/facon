// =============================================================================
// Last modified: 2026-11-26 11:05
// kpk.h -- King and pawn against king: the bitbase
//
// Whether the side with the pawn wins, for every position of a king and a
// pawn against a lone king, with either side to move: one bit a position,
// 24 KB in all, which init() works out when the program starts -- no file
// is read. The answer is the result with best play, the 50-move rule
// aside, and it is exact. The evaluation reads it (eval.cpp): a won
// position gets a bonus for the side with the pawn, a drawn one is scaled
// almost to nothing (KPK_WIN_BONUS and SCALE_KPK_DRAWN, eval.h).
//
// Facon 1.9 -- Vaina
//   - Initial implementation: init() and wins().
// =============================================================================

#pragma once

#include "types.h"

namespace KPK {

// Works the bitbase out (kpk.cpp tells how). Once, when the program starts,
// after init_bitboards(): it reads the attack tables. Before it has run,
// wins() answers false for every position.
void init();

// True when the side with the pawn wins with best play. `strong` is the
// colour of the pawn and `side_to_move` the side to move; the squares are
// the board's own. The position must be legal: three different squares,
// the kings not side by side, the pawn on ranks 2 to 7, and the side not
// to move not in check.
bool wins(Color strong, Color side_to_move, Square strong_king,
          Square weak_king, Square pawn);

} // namespace KPK
