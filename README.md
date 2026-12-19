# Facón Chess Engine
<!-- Last modified: 2026-12-19 11:40 -->

<p align="center">
  <img src="assets/logos/facon-banner.png" alt="Facon Chess Engine" width="640"/>
</p>

A UCI-compliant chess engine written in C++17.

*by Carlos M. Canavessi*

![Version](https://img.shields.io/badge/version-1.9%20Vaina-8B0000)
![Language](https://img.shields.io/badge/language-C%2B%2B17-blue)
![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20Windows-lightgrey)
![Protocol](https://img.shields.io/badge/protocol-UCI-green)
![Elo](https://img.shields.io/badge/Ordo%20Elo-~3350-yellow)

---

## About

Facón is a chess engine built from scratch in C++17, designed as a learning project and long-term development platform. The name comes from the *facón* — a traditional Argentine gaucho knife, forged by hand, raw and functional.

Each version carries a codename that follows the knife-making process: from rough rusty iron to a sharp, precise blade.

---

## Current Version: 1.9 "Vaina"

> *The sheath. Cut to the blade and stitched by hand -- where a finished knife is ready to be carried.*

The tenth release, and the evaluation release. It rewrites most of the hand-crafted evaluation -- mobility by number of squares, threats by attacker and victim, one king danger per king with a non-linear transform, pawn structure, passed pawns in play, minor pieces and rooks, the complexity of the position, and the king and pawn against king ending known exactly --, fits each new group of weights and then every weight together, and tunes the search's parameters by SPSA. It also fixes what a full audit of 1.8 found, corrects the time management for fixed times, repeating controls and the last seconds of the clock, and adds Chess960 -- Double Fischer Random included --, MultiPV, pondering, `searchmoves`, `go mate` and a `Move Overhead` option. Measured at approximately **+140 Elo** over version 1.8 (Ordo ~3350).

### What's new in 1.9

- **Audit fixes** -- every bug a full audit of 1.8's code found is fixed. The ones a user can meet: a mate reported that no line had ("mate 169" in a position with a mate in 11), and mates against that no search had proved, kept in the transposition table; node counts that included the nodes handed to quiescence twice, a fifth to a quarter of the total, so that `go nodes` stopped that much early; option names now matched in any case; `go depth 0`, `go movetime 0` and `go nodes 0` reported, where they were dropped in silence; a `SyzygyPath` ending in a separator no longer makes the probing library read memory that is not its own; a single legal move is searched to depth 1, so that its info line gives a real score, where it gave a placeholder 0 that match runners adjudicating by score read as real.
- **Time management** -- `go movetime` uses the time asked less the move overhead, where `go movetime 1000` searched 801 ms and `go movetime 100` almost nothing; with `movestogo`, the time left is spread over the moves to the control, where up to 60% of the clock could be left unused at it; without increment, the last second and a half of the clock is no longer played at 2 ms a move. A new `Move Overhead` option sets the margin kept for the communication with the GUI, 100 ms by default.
- **Speed** -- with the same tree: an exchange's verdict answered as soon as it is settled, whether the side to move is in check passed down by the caller, the evaluation's weight pairs packed in one integer and a smaller reduction table, for 16% fewer instructions, 10% more nodes per second and **about +17 Elo**; then each king's shelter and storm kept in a cache of their own, and tropism read from a table, for 15% fewer instructions. With all the new terms in it, the evaluation costs 14% fewer instructions than 1.8's.
- **Mobility and threats** -- mobility by the number of squares a piece reaches, over a new mobility area, a pinned piece counted by its legal moves; threats by attacker and victim, the victim held or loose, with restricted squares, squares from which the enemy queen can be hit and overloaded defenders. **About +39 Elo** together.
- **King danger** -- one danger sum per king -- attackers and attacks on its zone, weak squares, safe and unsafe checks, pins and discovered checks, the flank, the defenders, the open files -- turned into a penalty that grows with its square in the middlegame; shelter and storm count only the pawns on the king's rank or ahead of it. **About +13 Elo**.
- **Pawn structure** -- pawns side by side and defended pawns by rank, isolated and backward pawns exposed on their file, weak levers and pawn islands. **About +21 Elo**.
- **Passed pawns in play** -- each king's distance to the square in front of the passer, that square and the path to promotion, the rook or queen behind it, and candidate passers, all by rank. **About +29 Elo**.
- **Minor pieces and rooks** -- knights one jump from an outpost, minor pieces behind a pawn of their side or blocking an enemy one, a bishop's pawns on its colour, the long diagonal, rooks defending each other, a rook trapped by its own king, and the seventh rank only with enemy pawns on it or the enemy king on its back rank. **About +6 Elo**.
- **Complexity** -- how much play the position has left shrinks or widens the endgame score, never past zero. **About +9 Elo**.
- **King and pawn against king** -- known exactly, from a bitbase worked out at startup in 24 KB, which agrees with the Syzygy tables on every one of the 662,704 legal positions.
- **Every weight fitted together** -- after each new group had been fitted alone, every weight of the evaluation fitted at once. **About +32 Elo**.
- **The search's parameters tuned by SPSA** -- the 50 parameters of the pruning, the reductions, the singular extension, the aspiration window, the history and the correction history, tuned together. **About +55 Elo**, the largest single gain of the release.
- **Chess960 and Double Fischer Random** -- the `UCI_Chess960` option: castling with the king and the rooks on any files of the back rank, each side's its own, positions in standard FEN, X-FEN or Shredder-FEN, and castling written as the king taking its own rook.
- **MultiPV** -- up to 256 lines, the best first.
- **Pondering** -- the `Ponder` option, `go ponder` and `ponderhit`; `bestmove` names the move to ponder on.
- **`go searchmoves` and `go mate`** -- the search restricted to the moves given, and a search for a mate in a given number of moves.

### Features attempted and rejected in 1.9

- **Pieces aiming at the king zone** -- -1.22 over 16,008 games.
- **Closedness, space, and four more complexity terms** -- fitted, and dropped: the fits found almost nothing to gain, for 0.6% to 1.9% more instructions.

---

## Version History

| Version | Codename   | Ordo Elo | Gain |
|---------|------------|----------|------|
| 1.9     | Vaina      | ~3350    | +140 vs 1.8 |
| 1.8     | Cabo       | ~3210    | +280 vs 1.7 |
| 1.7     | Filo       | ~2930    | +130 vs 1.6 |
| 1.6     | Temple     | ~2800 | +250 vs 1.5 |
| 1.5     | Espiga     | ~2550    | +220 vs 1.4 |
| 1.4     | Hoja       | ~2330    | +430 vs 1.3 |
| 1.3     | Yunque     | ~1900    | +200 vs 1.2 |
| 1.2     | Rojo Vivo  | ~1700    | +340 vs 1.1 |
| 1.1     | Herrumbre  | ~1360    | +140 vs 1.0 |
| 1.0     | Oxido      | ~1220    | baseline |

Gauntlet methodology: 26 opponents, 40 games each (1040 total), 2min+1sec, each opening played with both colors, from a balanced two-move opening book. Ordo rating computed across all versions in a combined rating list. 1.8 and 1.9 played with one thread and 6-man Syzygy tablebases. 1.9 played two gauntlets, 2080 games: it scored 71.4% against a field averaging ~3215 (range ~3085-3330), and 41.3% against one averaging ~3405 (range ~3305-3505). Over the two gauntlets, 1.9 scores 50% against opponents rated ~3350, and that is its rating here: its performance is higher against weaker fields and lower against stronger ones. On the first field 1.9 scored more than 1.8 against every one of the 26 opponents; 1.8 scored 49.1% there, Ordo ~3210, where the ~3230 published with it rested mostly on a weaker field. Direct self-play vs 1.8 measured +210.49 Elo (n=10000, +/- 5.80). On the CCRL lists, 1.8 is rated ~3210 in Blitz (1018 games) and ~3205 at 40/15 (500 games), and 1.7 ~2955 in Blitz (1024 games) and ~2950 at 40/15 (459 games).

---

## Build

### Requirements
- C++17 compiler (GCC 10+ or Clang 12+)
- CMake 3.16+

### Linux
```bash
mkdir build-linux && cd build-linux
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

### Linux (optimized for your CPU, not distributable)
```bash
mkdir build-linux && cd build-linux
cmake .. -DCMAKE_BUILD_TYPE=Release -DNATIVE=ON
make -j$(nproc)
```

### Windows (cross-compile from Linux)
```bash
sudo apt install mingw-w64
mkdir build-windows && cd build-windows
cmake .. \
  -DCMAKE_TOOLCHAIN_FILE=../cmake/windows-cross.cmake \
  -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

The Windows binary (`facon-1.9.exe`) is statically linked and has no external dependencies. The Linux binary (`facon-1.9`) links dynamically to the system's C and C++ runtime libraries.

---

## Usage

Facón communicates via the UCI protocol. Any UCI-compatible GUI works: [Arena](http://www.playwitharena.de/), [Cute Chess](https://cutechess.com/), [Banksia](https://banksiagui.com/).

### Quick start
```
$ ./facon-1.9
uci
id name Facon 1.9 - Vaina
id author Carlos M. Canavessi

option name Hash type spin default 16 min 1 max 67108864
option name Threads type spin default 1 min 1 max 1024
option name MultiPV type spin default 1 min 1 max 256
option name Ponder type check default false
option name Move Overhead type spin default 100 min 0 max 5000
option name SyzygyPath type string default <empty>
option name SyzygyProbeDepth type spin default 1 min 1 max 100
option name SyzygyProbeLimit type spin default 7 min 0 max 7
option name UCI_Chess960 type check default false
uciok
isready
readyok
position startpos
go movetime 2000
info depth 1 seldepth 1 score cp 60 nodes 25 nps 0 time 0 hashfull 0 pv e2e3
...
bestmove e2e4
```

### Supported UCI options

| Option | Type | Default | Description |
|--------|------|---------|-------------|
| `Hash` | spin | 16 | Transposition table size in MB (1-67108864) |
| `Threads` | spin | 1 | Search threads (1-1024) |
| `MultiPV` | spin | 1 | Lines the search reports, the best first (1-256) |
| `Ponder` | check | false | Whether `bestmove` names a move to ponder on; `go ponder` searches on the opponent's time whatever its value |
| `Move Overhead` | spin | 100 | Milliseconds kept back from every move for the communication with the GUI (0-5000) |
| `SyzygyPath` | string | `<empty>` | Folders holding the Syzygy tablebase files, separated by `:` on Linux and `;` on Windows; empty or `<empty>` turns the tables off |
| `SyzygyProbeDepth` | spin | 1 | Remaining depth from which positions with as many pieces as the largest tables are probed (1-100); smaller endings are probed at any depth |
| `SyzygyProbeLimit` | spin | 7 | Most pieces, kings included, of a position the search probes (0-7); 0 turns the probes off with the tables still loaded |
| `UCI_Chess960` | check | false | Chess960 rules, Double Fischer Random included: positions in standard FEN, X-FEN or Shredder-FEN, and castling written as the king taking its own rook |

`go` takes `wtime`, `btime`, `winc`, `binc`, `movestogo`, `movetime`, `depth`, `nodes`, `mate`, `infinite`, `ponder` and `searchmoves`.

### Non-UCI commands

| Command | Description |
|---------|-------------|
| `eval`  | Print a per-component breakdown of the static evaluation for the current position. |
| `trace` | Print the linear coefficient decomposition of the evaluation (the per-weight multipliers used by Texel tuning) and an engine-vs-trace fidelity check. |
| `bench` | Run the benchmark on 10 hand-crafted positions; reports per-position nodes and total NPS. Optional, in any order: `verbose` for full search output, a depth (default 25; also `depth N`), and a thread count as a second number (`bench 25 4`; also `threads N`). Also available as a command-line invocation (`./facon-1.9 bench`) which runs the benchmark and exits without entering the UCI loop. |
| `perft N` | Count leaf nodes to depth N from the current position. `perft divide N` for per-first-move breakdown. |
| `d` | Print the current board state. |

---

## Project Structure

```
facon/
├── src/
│   ├── types.h         — Core types: Square, Piece, Move, Bitboard, mate and tablebase scores, move_to_uci()
│   ├── bitboard.h/.cpp — Magic bitboards, attack tables
│   ├── board.h/.cpp    — Board state, make/unmake, FEN, X-FEN and Shredder-FEN, Chess960 castling, Zobrist hashing (position, pawn and piece-class keys), repetitions, all_attackers_to()
│   ├── movegen.h/.cpp  — Pseudo-legal move generation by stage, gives_check()
│   ├── movepick.h/.cpp — Move pickers (staged ordering), SEE
│   ├── eval.h/.cpp     — Tapered, Texel-tuned evaluation in one walk for evaluate, eval and trace: material+PST (incremental), mobility by count, threats by attacker and victim, king danger, shelter/storm, pawn structure, passed pawns, minor pieces and rooks, tropism, complexity, mopup, endgame scaling, pawn and king-pawn caches
│   ├── kpk.h/.cpp      — King and pawn against king bitbase, worked out at startup
│   ├── tt.h/.cpp       — Transposition table (64-byte buckets of four entries, lockless validation, any size, generation/aging, cached static evaluation)
│   ├── timeman.h/.cpp  — Time management
│   ├── search.h/.cpp   — Lazy SMP thread pool and vote; PVS, NMP, LMR, futility, razoring, LMP, IIR, ProbCut, singular extensions, mate distance pruning, history (butterfly + continuation), correction history, countermove, ID, quiescence with the TT; MultiPV, pondering, searchmoves, mate search
│   ├── tune.h          — The search's parameters as UCI options, for SPSA tuning (tune build only)
│   ├── syzygy.h/.cpp   — Syzygy tablebases: loading, WDL probes, the root ranked by DTZ
│   ├── pyrrhic/        — Pyrrhic, the Syzygy probing library (third party, MIT license)
│   ├── uci.h/.cpp      — UCI protocol handler, bench, eval, trace, perft commands
│   ├── main.cpp        — Entry point
│   ├── version.h.in    — Version header template (CMake-generated)
│   └── version.rc.in   — Windows version resource template
├── cmake/
│   └── windows-cross.cmake
├── assets/
│   └── logos/
│       ├── facon-banner.png  — Repository banner (2:1)
│       └── Logo.svg          — Source vector logo
├── docs/
│   ├── v1.0.md         — Technical documentation for v1.0
│   ├── v1.1.md         — Technical documentation for v1.1
│   ├── v1.2.md         — Technical documentation for v1.2
│   ├── v1.3.md         — Technical documentation for v1.3
│   ├── v1.4.md         — Technical documentation for v1.4
│   ├── v1.5.md         — Technical documentation for v1.5
│   ├── v1.6.md         — Technical documentation for v1.6
│   ├── v1.7.md         — Technical documentation for v1.7
│   ├── v1.8.md         — Technical documentation for v1.8
│   └── v1.9.md         — Technical documentation for v1.9
├── CMakeLists.txt
├── CHANGELOG.md
└── README.md
```

---

## Author

**Carlos M. Canavessi**

---

## Acknowledgements

- [Chess Programming Wiki](https://www.chessprogramming.org/) — reference for all chess engine techniques
- [CCRL](https://www.computerchess.org.uk/ccrl/) — computer chess rating list
- [Gediminas Masaitis' texel-tuner](https://github.com/GediminasMasaitis/texel-tuner) — the Texel tuning framework used to optimize Facon's evaluation weights in 1.6, 1.7 and 1.9
- [Pyrrhic](https://github.com/AndyGrant/Pyrrhic) by Andrew Grant — the Syzygy tablebase probing library in `src/pyrrhic/` (MIT license), built on Fathom by Basil and Jon Dart and on Ronald de Man's original probing code
- [Syzygy tablebases](https://github.com/syzygy1/tb) by Ronald de Man — the endgame tablebases Facón reads
