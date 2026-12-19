// =============================================================================
// Last modified: 2026-11-12 13:50
// tbconfig.h -- Pyrrhic's configuration for Facon
//
// Pyrrhic asks the engine that hosts it for a few bitboard helpers through
// the macros below, and each engine writes this file for itself: Pyrrhic
// ships it with another engine's definitions as an example. These are
// Facon's, on its own functions (bitboard.h). Every other file of this
// folder is Pyrrhic as published, kept apart from Facon's own code, under
// its own license (LICENSE); Pyrrhic's notice for this file follows this
// header.
//
// Pyrrhic numbers the squares as Facon does, A1 = 0 to H8 = 63, so a square
// passes through as it is. The colors differ: Pyrrhic's white is 1
// (PYRRHIC_WHITE, api.h), Facon's is 0 (WHITE, types.h), so the pawn
// attacks translate the color.
//
// tbprobe.c is compiled as C++ (CMakeLists.txt), so these macros can call
// Facon's inline functions.
//
// Facon 1.8 -- Cabo
//   - Initial implementation.
//
// Facon 1.9 -- Vaina
//   - Header: the note on the folder's other files says how they are kept
//     (apart from Facon's own code, under Pyrrhic's own license) and refers
//     to LICENSE alone. The macros are unchanged.
// =============================================================================

/*
 * (c) 2015 basil, all rights reserved,
 * Modifications Copyright (c) 2016-2019 by Jon Dart
 * Modifications Copyright (c) 2020-2026 by Andrew Grant
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#pragma once

#include "../bitboard.h"

#define PYRRHIC_POPCOUNT(x)              (popcount(x))
#define PYRRHIC_LSB(x)                   (lsb(x))
#define PYRRHIC_POPLSB(x)                (pop_lsb(*(x)))

#define PYRRHIC_PAWN_ATTACKS(sq, c)      (pawn_attack((c) == PYRRHIC_WHITE ? WHITE : BLACK, Square(sq)))
#define PYRRHIC_KNIGHT_ATTACKS(sq)       (knight_attack(Square(sq)))
#define PYRRHIC_BISHOP_ATTACKS(sq, occ)  (bishop_attack(Square(sq), (occ)))
#define PYRRHIC_ROOK_ATTACKS(sq, occ)    (rook_attack(Square(sq), (occ)))
#define PYRRHIC_QUEEN_ATTACKS(sq, occ)   (queen_attack(Square(sq), (occ)))
#define PYRRHIC_KING_ATTACKS(sq)         (king_attack(Square(sq)))
