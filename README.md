# Facón Chess Engine
<!-- Last modified: 2026-11-03 13:20 -->

<p align="center">
  <img src="assets/logos/facon-banner.png" alt="Facon Chess Engine" width="640"/>
</p>

A UCI-compliant chess engine written in C++17.

*by Carlos M. Canavessi*

![Version](https://img.shields.io/badge/version-1.8%20Cabo-8B0000)
![Language](https://img.shields.io/badge/language-C%2B%2B17-blue)
![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20Windows-lightgrey)
![Protocol](https://img.shields.io/badge/protocol-UCI-green)
![Elo](https://img.shields.io/badge/Ordo%20Elo-~3230-yellow)

---

## About

Facón is a chess engine built from scratch in C++17, designed as a learning project and long-term development platform. The name comes from the *facón* — a traditional Argentine gaucho knife, forged by hand, raw and functional.

Each version carries a codename that follows the knife-making process: from rough rusty iron to a sharp, precise blade.

---

## Current Version: 1.8 "Cabo"

> *The handle. Fitted to the tang and riveted fast -- where a sharp blade finally becomes a knife.*

The ninth release, and the search release. It fixes every bug a full audit of 1.7 found, makes the engine about 70% faster before touching the search, then rebuilds the search -- principal variation search, a transposition table on cache-line buckets that quiescence uses too, correction history, and reworked null-move pruning, late move reductions and futility pruning -- and adds parallel search (Lazy SMP) and Syzygy endgame tablebases. The evaluation is 1.7's, unchanged. Measured at approximately **+300 Elo** over version 1.7 (Ordo ~3230), the largest gain since 1.4; +346.7 Elo in direct self-play vs 1.7 (n=10000).

### What's new in 1.8

- **Audit fixes** -- every bug a full audit of 1.7's code found is fixed. The ones a user can meet: `go` followed at once by `stop` no longer hangs, `position` checks its FEN and moves and leaves the board untouched when they are invalid, `go movetime`, `go nodes` and `go infinite` do what they say, and clock values of any size, or at zero and below, are handled. None of these triggered in rating conditions; the fixes that change play are among the corrections below.
- **Speed** -- the evaluation computes every piece's attacks once, in a single pass; material and piece-square sums are kept up to date as moves are made; moves are generated in stages, only as the search reaches them. About 70% more nodes per second than 1.7 before any change to the search. +41 and +76 Elo in the two measured steps.
- **Exact en passant and evasions** -- the en passant square is set only when a legal capture exists, so a position hashes one way and repetitions through a double pawn push are detected; quiescence searches every evasion when in check instead of standing pat. +10 and +12 Elo.
- **Transposition table** -- four entries per 64-byte cache line, validated without locks, any size rather than a power of two, huge pages on Linux; quiescence now reads and writes it. +11 and +32 Elo.
- **Principal variation search** -- the open window only for the principal variation and the moves that challenge it, with reverse futility, null-move pruning, razoring, ProbCut and late move pruning kept off it. +32 Elo; both forms tried in 1.7 had measured negative.
- **Pruning and reductions reworked** -- null-move pruning only when the evaluation is at or above beta, with a reduction that grows with depth and margin; late move reductions from a logarithmic table, adjusted by node type, improvement and history, with deeper or shallower re-searches; futility pruning extended to depth 10. +15, +18 and +14 Elo. Later, late move reductions at nodes in check too, the aspiration window after a score of 0, and the better move of an interrupted iteration played: +20 Elo.
- **Correction history** -- seven tables learn where the static evaluation misses what the search finds -- by pawn structure, minor pieces, major pieces, each side's other pieces, and the last two moves -- and correct it in the main search and in quiescence. About +85 Elo, the largest single gain of the release; on 1.7's search it had never separated from zero.
- **History across searches** -- the butterfly history is halved at each new search instead of cleared, with a larger bonus for a cutoff. +26 Elo.
- **Lazy SMP** -- `Threads` up to 1024. Helper threads search the same position on the shared transposition table and a shared correction history, and the move played is chosen by a vote of the threads. Four threads search almost four times as many nodes per second as one.
- **Syzygy tablebases** -- read through Pyrrhic (MIT license), set with `SyzygyPath`, `SyzygyProbeDepth` and `SyzygyProbeLimit`: win/draw/loss probes in the search, and the root's moves ranked by the distance to the next capture or pawn move, so that wins close to the 50-move limit are converted. +16 Elo for the probes; the root ranking converted 80 of 80 such wins, where the probes alone converted none.

### Features attempted and rejected in 1.8

- **SEE pruning** in the main search -- neutral over 8,160 games, and 8% slower.
- **A correction to the singular-extension verification** -- -3.3 Elo over 9,308 games; left out.
- **Check extension near the horizon only** -- neutral (0.0 over 2,000 games); the extension stays at every depth.
- **Screened and dropped** -- capture history, history pruning, two-ply continuation history, multicut, mate distance pruning, quiet checks in quiescence, double and negative extensions.

---

## Version History

| Version | Codename   | Ordo Elo | Gain |
|---------|------------|----------|------|
| 1.8     | Cabo       | ~3230    | +300 vs 1.7 |
| 1.7     | Filo       | ~2930    | +130 vs 1.6 |
| 1.6     | Temple     | ~2800 | +250 vs 1.5 |
| 1.5     | Espiga     | ~2550    | +220 vs 1.4 |
| 1.4     | Hoja       | ~2330    | +430 vs 1.3 |
| 1.3     | Yunque     | ~1900    | +200 vs 1.2 |
| 1.2     | Rojo Vivo  | ~1700    | +340 vs 1.1 |
| 1.1     | Herrumbre  | ~1360    | +140 vs 1.0 |
| 1.0     | Oxido      | ~1220    | baseline |

Gauntlet methodology: 26 opponents, 40 games each (1040 total), 2min+1sec, each opening played with both colors, from a balanced two-move opening book. Ordo rating computed across all versions in a combined rating list. 1.8 played with one thread and 6-man Syzygy tablebases. It was measured on Gauntlet 5 -- the field 1.7 scored 45% against (26 opponents averaging ~2970) -- where it scored 80% (Ordo ~3225), and on Gauntlet 6, a stronger field (26 opponents averaging ~3215), still running at release and close to the same rating. Direct self-play vs 1.7 measured +346.7 Elo (n=10000, +/- 7.3). On the CCRL lists, 1.7 is rated ~2955 in Blitz (960 games) and ~2950 at 40/15 (440 games), and 1.6 ~2800 in Blitz (1055 games).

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

The Windows binary (`facon-1.8.exe`) is statically linked and has no external dependencies. The Linux binary (`facon-1.8`) links dynamically to the system's C and C++ runtime libraries.

---

## Usage

Facón communicates via the UCI protocol. Any UCI-compatible GUI works: [Arena](http://www.playwitharena.de/), [Cute Chess](https://cutechess.com/), [Banksia](https://banksiagui.com/).

### Quick start
```
$ ./facon-1.8
uci
id name Facon 1.8 - Cabo
id author Carlos M. Canavessi

option name Hash type spin default 16 min 1 max 67108864
option name Threads type spin default 1 min 1 max 1024
option name SyzygyPath type string default <empty>
option name SyzygyProbeDepth type spin default 1 min 1 max 100
option name SyzygyProbeLimit type spin default 7 min 0 max 7
uciok
isready
readyok
position startpos
go movetime 2000
info depth 1 seldepth 1 score cp 32 nodes 51 nps 0 time 0 hashfull 0 pv g1f3
...
bestmove d2d4
```

### Supported UCI options

| Option | Type | Default | Description |
|--------|------|---------|-------------|
| `Hash` | spin | 16 | Transposition table size in MB (1-67108864) |
| `Threads` | spin | 1 | Search threads (1-1024) |
| `SyzygyPath` | string | `<empty>` | Folders holding the Syzygy tablebase files, separated by `:` on Linux and `;` on Windows; empty or `<empty>` turns the tables off |
| `SyzygyProbeDepth` | spin | 1 | Remaining depth from which positions with as many pieces as the largest tables are probed (1-100); smaller endings are probed at any depth |
| `SyzygyProbeLimit` | spin | 7 | Most pieces, kings included, of a position the search probes (0-7); 0 turns the probes off with the tables still loaded |

### Non-UCI commands

| Command | Description |
|---------|-------------|
| `eval`  | Print a per-component breakdown of the static evaluation for the current position. |
| `trace` | Print the linear coefficient decomposition of the evaluation (the per-weight multipliers used by Texel tuning) and an engine-vs-trace fidelity check. |
| `bench` | Run the benchmark on 10 hand-crafted positions; reports per-position nodes and total NPS. Optional, in any order: `verbose` for full search output, a depth (default 25; also `depth N`), and a thread count as a second number (`bench 25 4`; also `threads N`). Also available as a command-line invocation (`./facon-1.8 bench`) which runs the benchmark and exits without entering the UCI loop. |
| `perft N` | Count leaf nodes to depth N from the current position. `perft divide N` for per-first-move breakdown. |
| `d` | Print the current board state. |

---

## Project Structure

```
facon/
├── src/
│   ├── types.h         — Core types: Square, Piece, Move, Bitboard, mate and tablebase scores, move_to_uci()
│   ├── bitboard.h/.cpp — Magic bitboards, attack tables
│   ├── board.h/.cpp    — Board state, make/unmake, FEN validation, Zobrist hashing (position, pawn and piece-class keys), repetitions, all_attackers_to()
│   ├── movegen.h/.cpp  — Pseudo-legal move generation by stage, gives_check()
│   ├── movepick.h/.cpp — Move pickers (staged ordering), SEE
│   ├── eval.h/.cpp     — Tapered, Texel-tuned evaluation in one walk for evaluate, eval and trace: material+PST (incremental), king safety (two layers), shelter/storm, mopup, pawn structure, tropism, positional2 (tempo, bishop outpost, passed-pawn refinement), threat evaluation, endgame scaling, pawn-structure cache
│   ├── tt.h/.cpp       — Transposition table (64-byte buckets of four entries, lockless validation, any size, generation/aging, cached static evaluation)
│   ├── timeman.h/.cpp  — Time management
│   ├── search.h/.cpp   — Lazy SMP thread pool and vote; PVS, NMP, LMR, SEE, futility, razoring, LMP, IIR, ProbCut, singular extensions, history (butterfly + continuation), correction history, countermove, ID, quiescence with the TT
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
│   └── v1.8.md         — Technical documentation for v1.8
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
- [Gediminas Masaitis' texel-tuner](https://github.com/GediminasMasaitis/texel-tuner) — the Texel tuning framework used to optimize Facon's evaluation weights in 1.6 and 1.7
- [Pyrrhic](https://github.com/AndyGrant/Pyrrhic) by Andrew Grant — the Syzygy tablebase probing library in `src/pyrrhic/` (MIT license), built on Fathom by Basil and Jon Dart and on Ronald de Man's original probing code
- [Syzygy tablebases](https://github.com/syzygy1/tb) by Ronald de Man — the endgame tablebases Facón reads
