# Changelog
<!-- Last modified: 2026-12-19 11:40 -->

All notable changes to Facon will be documented here.

---

## [1.9] "Vaina" -- 2026-12-19

The evaluation release. It rewrites most of the hand-crafted
evaluation -- mobility, threats, king danger, pawn structure, passed
pawns, minor pieces and rooks, the complexity of the position, and the
king and pawn against king ending known exactly --, fits its weights,
and tunes the search's parameters by SPSA. It also fixes what a full
audit of 1.8 found, corrects the time management, and adds Chess960
(Double Fischer Random included), MultiPV, pondering, `go searchmoves`,
`go mate` and a `Move Overhead` option. Approximately **+140 Elo over
1.8**; direct self-play vs 1.8: **+210.49 Elo** (n=10000, +/- 5.80) at
10+0.1.

As in 1.8, every change was added alone and measured in self-play
against the previous accepted build, most by an SPRT at 10+0.1, and
kept only if it measured well; corrections stay when they measure
neutral. Each new evaluation item came in twice: first with weights set
by hand, then with its groups of weights fitted alone, every other
weight held, and it was judged by the fitted build. Four checkpoint
matches against 1.8 kept the accumulated total honest: +9.49 (n=5750)
after the first corrections, +85.97 (n=800), +123.14 (n=6380) and
+125.94 (n=10000) during the evaluation work. The changes that measured
negative or neutral, and those dropped after their fit, are listed at
the end of this section.

### Robustness

- **Node counts** (`search.cpp`, `search.h`): a node that the main search handed to quiescence at depth 0 was counted by both, so the nodes and nps the engine reports were too high by a fifth to a quarter, depending on the depth, and `go nodes N` stopped that much early. Each node is counted once now. The tree is the same; the counts printed, the bench's totals included, are smaller.
- **Option names** (`uci.cpp`): matched without regard to case, as the UCI specification asks: `setoption name hash value 64` sets `Hash`. A name in another case was ignored in silence.
- **`go depth 0`, `go movetime 0` and `go nodes 0`** (`uci.cpp`): reported as invalid and ignored, like any other value that cannot be used. A 0 read as "not given", so the search ran without the limit the command seemed to set.
- **`SyzygyPath` ending in a separator** (`syzygy.cpp`): the separators at the end are dropped before the path reaches Pyrrhic, which counted one folder too many for such a list and read past the end of its copy of the text looking for it.
- **A single legal move** (`search.cpp`): searched to depth 1 before it is played, so that its info line gives a real score where it gave a placeholder `score cp 0`, which match runners that adjudicate by score read as a real one. A single move the tablebases keep is still played at once, with their verdict.
- **The move of an interrupted iteration** (`search.cpp`, `search.h`): a root move that had beaten alpha before a fail-high of the aspiration window is no longer played once the search after the fail-high finds it below alpha. It was, whenever the search stopped before another move beat alpha: about one stop in 4,750. The tree is the same.
- **A search stopped inside depth 1** (`search.cpp`): no longer printed as a completed depth 1 with the 0 the aborted search returned; its summary says that no iteration completed, and the move played is the same as before.
- **`perft`** (`uci.cpp`): tests legality as the search does, with the same counts and about thirty times faster. Its depth is read from 1 to 255, with one message for anything else, where the old parser overflowed on numbers above 2,147,483,647.
- **The command-line `bench`** (`main.cpp`, `uci.h`, `uci.cpp`): exits with code 1 when it refuses one of its options, where it exited with 0, as after a bench that ran.
- **Output** (`search.cpp`, `board.cpp`, `uci.cpp`): the "new best" line only for a move that beat alpha; the aspiration window's lines print a mate as `mate 2`, not `+28997cp`; the singular verification no longer leaves its line behind, which a node that then failed low passed to its parent as the tail of its line; a line's first move is printed even when it repeats a position of the game, where the line was left empty; `d` no longer leaves the columns of a later `eval` or `trace` padded with zeros; SAN is disambiguated with the least that tells the moving piece apart (`N1c3`, not `Nb1c3`).

### Time management

- **`go movetime`** (`timeman.cpp`): searches the time asked less the move overhead, and at least half of it, with no grace before the limit: 900 ms for `go movetime 1000`, 51 ms for `go movetime 100`, and the whole of it with no overhead. It searched 0.9 times the time less 100 ms: 801 ms and 1 ms.
- **Repeating controls** (`timeman.h`, `timeman.cpp`): with `movestogo`, the soft limit is 0.7 of the time left over the moves to go, plus three quarters of the increment, and the hard limit keeps sudden death's proportion to it, within 90% of the time left and what the later moves of the period need; the complex position path does not apply. The old cap of two fifths of the clock left up to 60% of it unused at the control: with 60 s and one move to go, the hard limit was 24.0 s, and it is 53.9 s.
- **The end of the clock** (`timeman.cpp`): the grace before the hard limit is at most half of it. With a limit of 100 ms or less the grace took all of it, and the last 1.5 s of a game without increment went at 2 ms a move; with 1.4 s left, a move now takes 38 ms.
- **`Move Overhead`** (`uci.h`, `uci.cpp`, `timeman.h`, `timeman.cpp`): a new option, 0 to 5000 ms, 100 by default -- the margin for the communication with the GUI that the time manager always kept, now adjustable.
- No game was lost on time in the tests of these changes (16 games at 10+0, 8 at 40/60 and 13 at 40/120). At 10+0.1 the engine plays as before except in the last second of the clock, so these changes were not measured by self-play there.

### Speed

- **Fewer instructions, the same tree** (`movepick.h`, `movepick.cpp`, `search.h`, `search.cpp`, `board.h`, `board.cpp`, `eval.cpp`): `see_ge()` in place of `see()` -- whether an exchange reaches a threshold, answered as soon as that is settled --; whether the side to move is in check, passed down by the caller; the reduction table in bytes; the repetition scan from four plies back; unmake without the hash updates it threw away; the length of the game's history kept beside the state every move touches; the evaluation's weight pairs packed in one 64-bit integer, so that a term costs one multiplication and one addition; each side's passed pawns kept in the pawn cache. The same tree; about 15.7% fewer instructions on the bench and 10% more nodes per second. **About +17 Elo** (n=1740).
- **The kings' pawn terms cached, tropism from a table** (`eval.h`, `eval.cpp`): each king's shelter and storm kept in a second cache of the evaluation context, under the pawns' key mixed with that king's square; tropism reads a piece's bucket from a table of every pair of squares, built when the program is compiled. The same scores; about 15% fewer instructions on the bench at depth 11.
- With every new term in it, an evaluation costs 14% fewer instructions than 1.8's (2,423 against 2,830).

### Search -- correctness

- **The null move does not cut on a decisive score** (`search.cpp`, `search.h`): when the search after the pass returned a mate or a tablebase result at or above beta, the node returned beta, which could be the edge of an aspiration window widened that far: the root then reported a mate that no line had (`mate 169` in a position with a mate in 11), and the time manager cut its time as for a mate found. Such a node is searched now; a decisive result after a pass can also rest on a zugzwang the pass creates. Neutral (-1.67 over 13,970 games), and kept as a correction.
- **Mate distance pruning** (`search.cpp`): at every node but the root, the window is narrowed to what the node can reach -- no better than mating at the next ply, no worse than being mated at the node itself --, and a node with nothing left of it returns at once. Without a mate score in the window it changes no decision; with one, on 240 positions with a mate searched to depth 16, the tree shrinks to a sixth, every mate still found. 1.8 had screened the test alone and dropped it.
- **No pruning before a line that does not lose** (`search.cpp`): late move pruning and futility pruning skip quiet moves only once the node has a line that does not lose by force. While every move searched had been mated they pruned the defenses, and the node returned a mate against that no search had proved, kept in the transposition table as a bound: 43 nodes on the bench at depth 16, 536 at depth 22. Neutral (-1.22 over 9,120 games), and kept as a correction.
- The checkpoint after these three corrections and the first robustness fixes: **+9.49** over 1.8 (n=5750, +/- 5.69).
- **Internal iterative reductions and futility's bound** (`search.h`, `search.cpp`): the reduction applies when the node has no move from the transposition table, not only when it has no entry -- an entry without a move gives the move ordering no hint either --; and a node that prunes quiet moves by futility returns at least their bound, the static evaluation plus the margin.

### Evaluation

- **Mobility by number of squares** (`eval.h`, `eval.cpp`): each knight, bishop, rook and queen scores the weight pair of the number of squares it reaches, from its kind's table, in place of one weight per square. The squares counted leave out those an enemy pawn attacks, as before, and those of our own pawns that are blocked or still on their second or third rank, and of our king and queens; the squares of our other pieces count now. A piece pinned to its king counts only its moves along the pin.
- **Threats by attacker and victim** (`eval.h`, `eval.cpp`): each enemy piece a side attacks, and each enemy pawn it attacks that the enemy does not hold, scores once -- by the cheapest kind of piece attacking it, its own kind, and whether its square is held. New terms score loose pawns, restricted squares, the squares from which a knight or a slider would hit the enemy queen, and overloaded defenders. They replace 1.7's six threat families. Mobility and threats, fitted together: **about +39 Elo** (n=1250). With weights set by hand they had read +3.88 (n=2060) and -1.48 (n=6820): the fit was what they lacked.
- **King danger** (`eval.h`, `eval.cpp`, `uci.h`, `uci.cpp`): a new kind of weight group, whose terms add up to a sum of their own for each king, which a transform turns into a penalty: the square of the sum over 1024 in the middlegame, the sum over 16 in the endgame. The sum gathers the enemy pieces that reach the king zone and their attacks on it, the weak squares next to the king, the safe and the unsafe checks, a missing enemy queen, pins and discovered checks, the enemy's attacks on the king's flank, our knights and bishops in the zone, and the open files at the king; a king has a sum only when two enemy pieces reach its zone, or one does and the enemy still has a queen. It replaces both layers of king safety. Shelter and storm count only the pawns on the king's rank or ahead of it -- the pawns a king had left behind sheltered it --, and a storm pawn that one of ours blocks has weights of its own. `eval` prints each king's danger sums. **About +13 Elo** (n=4010).
- **Pawn structure** (`eval.h`, `eval.cpp`): pawns side by side and defended pawns, each by rank; isolated and backward pawns exposed on their file; weak levers, the pawns two enemy pawns attack and none of ours defends; pawn islands. All of them in the pawn cache. **About +21 Elo** (n=2406).
- **Passed pawns in play** (`eval.h`, `eval.cpp`): every term by the passer's rank -- each king's distance to the square in front of it; that square held by an enemy piece, or safe to advance to; the whole path to promotion safe; the rook or queen behind it, of either side --, and candidate passers. They replace 1.6's passed-pawn refinement. **About +29 Elo** (n=1806).
- **Minor pieces and rooks** (`eval.h`, `eval.cpp`): a knight one jump from an outpost that a pawn of its side defends; a knight or bishop behind a pawn of its side, or blocking an enemy pawn; a bishop's pawns on its colour, and the fixed ones among them; a bishop on a long diagonal that sees the centre; rooks defending each other along a file and along a rank; a rook trapped by its own king; and the seventh rank only for a rook with enemy pawns on it or the enemy king on its back rank. **About +6 Elo** (n=11300).
- **Complexity** (`eval.h`, `eval.cpp`, `uci.h`, `uci.cpp`): a third kind of weight group, for the whole position: the pawns on the board, pawns on both flanks, no pieces but pawns, and a constant make one sum, added to the size of the endgame value or taken from it, but never past zero. `eval` prints it. **About +9 Elo** (n=6098).
- **King and pawn against king, known exactly** (`kpk.h`, `kpk.cpp`, `eval.h`, `eval.cpp`, `main.cpp`, `CMakeLists.txt`): a bitbase of every such position, worked out at startup in about 14 ms (24 KB). A won position gets a bonus of 200 for the side with the pawn, a drawn one is scaled almost to 0. Checked against the Syzygy tables on all 662,704 legal positions: no difference. Measured without tablebases, +2.11 over 12,200 games, and kept.
- **Every weight fitted together** (`eval.cpp`): after the items, all of the evaluation's weights were fitted at once, from their values; the folded material moved most, from the middlegame to the endgame. **About +32 Elo** (n=1506).
- The evaluation has 1,336 weights, where 1.8's had 946.

### Search -- parameters

- **The tune build** (`tune.h`, `search.h`, `search.cpp`, `uci.h`, `uci.cpp`, `CMakeLists.txt`): with the CMake option `FACON_TUNE`, off by default, the search's 50 parameters become UCI spin options, each with its range and its step, and a `spsa` command prints them as the list an SPSA tuner starts from. The binary's name and its version string end in `-tune`. The normal build was left unchanged by it, down to its machine code.
- **The search's parameters tuned** (`search.h`, `search.cpp`): all 50 -- of the pruning, the reductions, the singular extension, the aspiration window, the history and the correction history -- take the values of an SPSA tune of all of them together, rounded. The aspiration window went from 50 to 25; reverse futility reaches depth 4, at 83 per ply; the null move starts at depth 2 and internal iterative reductions at depth 3; ProbCut reduces by 5, from depth 6; futility is 47 plus 52 per ply; late move reductions take two plies more at expected cut nodes and no less for a move that gives check. The bench at depth 25 takes 30% fewer nodes. **About +55 Elo** (n=928), the largest gain of the release.

### Chess960

- **Chess960 and Double Fischer Random** (`board.h`, `board.cpp`, `movegen.cpp`, `movepick.h`, `movepick.cpp`, `search.cpp`, `types.h`, `uci.h`, `uci.cpp`): the `UCI_Chess960` option, off by default. On, `position` reads its position under the rules of Chess960: the king and the rooks it castles with may stand on any files of the back rank, each side's its own, and the castling field may be in standard FEN, X-FEN or Shredder-FEN. Castling takes both pieces off before placing either, the squares the king crosses are tested for attacks with its rook off the board, and a castling move is written as the king taking its own rook -- in `bestmove`, `pv`, `currmove`, the moves of `position` and perft's divide. Off, standard chess is as before.

### Commands and output

- **MultiPV** (`search.h`, `search.cpp`, `uci.h`, `uci.cpp`): the `MultiPV` option, 1 to 256. With more than one line, each iteration searches the lines one after another, each without the moves of the lines before it and with an aspiration window of its own, and prints them as one block, the best first. One line, the default, searches and prints as before.
- **Pondering** (`search.h`, `search.cpp`, `timeman.h`, `timeman.cpp`, `uci.h`, `uci.cpp`): `go ponder` searches on the opponent's time, with the limits of any `go` with a clock, and nothing stops it on time until `ponderhit` turns it into a normal search, which stops at once if its time is already spent. With the `Ponder` option on, off by default, `bestmove` names the move to ponder on.
- **`go searchmoves`** (`uci.cpp`, `search.h`, `search.cpp`, `syzygy.h`, `syzygy.cpp`): the root restricted to the moves given. A token that is not a legal move is reported and skipped, and with none left every move is searched. At a root the tablebases hold, the tables rank those moves alone.
- **`go mate N`** (`uci.cpp`, `search.cpp`, `timeman.h`, `timeman.cpp`): the search stops after an iteration whose score is a mate in N moves or fewer, for either side, and says so; it probes no tablebases, whose wins carry no distance to the mate. Without a clock it has no time limit. The keyword used to be ignored.
- Neither `go searchmoves` nor `go mate` plays a single legal move at once: an analysis searches to its limits.
- **`eval` and `trace`** (`uci.h`, `uci.cpp`): `eval` prints each king's danger sums, the complexity and the verdict of the king and pawn against king bitbase; `trace` dumps each king's danger counts and the complexity's, in columns wide enough for the new tables.

### Build

- **The Windows version resource** (`version.rc.in`, `CMakeLists.txt`): its `OriginalFilename` is the name of the file actually built.
- **`windows-cross.cmake`** no longer sets a C compiler, which the project, written in C++ alone, never read.

### Attempted and not shipped

Each of these was implemented, fitted, and dropped.

- **Pieces aiming at the king zone**: -1.22 over 16,008 games.
- **Closedness**, an index of the fixed pawns with a weight per level for knights and rooks: the fit found almost nothing to gain, for 0.60% more instructions. Dropped without a match.
- **Space**, the safe central squares on a side's own half: the fit set its middlegame weights to zero, for 1.88% more instructions. Dropped without a match.
- **Four more complexity terms** -- the passed pawns of both sides, the kings' distances by file and by rank, kings in the enemy half --: the fit found almost nothing to gain, for 0.89% more instructions. Dropped without a match.

### Known limitations

- **Ratings are single-threaded.** Every figure above was measured with one thread. With several lines of MultiPV, the helper threads search a single line and do not vote.
- **The time manager's complex position path** can still give one move a large share of the clock at long time controls, and its rules depend on the depth the search reaches.

---

## [1.8] "Cabo" -- 2026-11-03

The search release. It fixes every bug a full audit of 1.7 found, makes
the engine about 70% faster before touching the search, rebuilds the
search, and adds parallel search and endgame tablebases. The evaluation
is 1.7's, term by term and weight by weight. Approximately **+280 Elo
over 1.7**; direct self-play vs 1.7: **+346.7 Elo** (n=10000, +/- 7.3)
at 10+0.1.

Every change was added one at a time and validated by self-play against
the previous accepted build before the next was included. Three long
checkpoint matches against 1.7 kept the accumulated total honest along
the way: +135.3 (n=10000) after the speed and correctness phases, +189.0
(n=3220) and +219.6 (n=8120) during the search work. The changes that
measured negative or neutral are listed at the end of this section.

### Robustness

- **`go` followed by `stop`** (`timeman.cpp`): with a clock, a `stop` sent right after `go` was ignored until the hard time limit. Fixed.
- **`position` is validated and atomic** (`board.cpp`, `board.h`, `uci.cpp`): a malformed FEN, or one describing a position the engine cannot search safely, and an illegal move in the move list leave the previous position untouched and say why (`info string FEN invalid (<reason>), position unchanged`, `info string move <m> illegal, position unchanged`). Previously the FEN was not validated, and an illegal move was skipped while the moves after it were applied with the wrong side to move.
- **Clocks** (`uci.cpp`, `timeman.h`, `timeman.cpp`): times are 64-bit and parsed with saturating arithmetic, so clocks beyond 24 days parse and the time allocation no longer overflows past 12.4 days; a clock at zero or below is a clock, where it used to read as no clock at all; out-of-range values are clamped and reported.
- **`go movetime`** uses the time requested: no extensions and no early stops, except on a found mate or a single legal move.
- **`go nodes N`** is parsed and enforced, at every node with one thread.
- **`go infinite`** holds `bestmove` until `stop` or `quit`, even when the search ends on its own (a single legal move, a mate in one).
- **End of input during a search** stops it cleanly; a blank line with a CRLF ending no longer triggers a second `bestmove`; the usage text names the binary actually built.
- **`Hash`** (`tt.h`, `tt.cpp`, `uci.cpp`): the table gets exactly the size requested, up to 64 TiB (67108864 MB). The cap to the available RAM, which made a re-sent value oscillate, and the halving on allocation failure are gone: if the system refuses the memory, the engine says so and exits. A change of size, and `ucinewgame`, clear the table at the next `isready`, shared among the search threads.

### Speed

- **One evaluation walk** (`eval.cpp`, `eval.h`): `evaluate()`, the `trace` decomposition and the `eval` breakdown are now one walk instead of three hand-kept copies, and every piece's attack set is computed once and shared by mobility, threats, king safety, tropism and the bishop outpost. Bench signature unchanged; +17.3% NPS, **about +41 Elo** (n=1296).
- **Incremental material and piece-square sums** (`board.h`, `board.cpp`, `eval.cpp`): kept up to date by the same code that maintains the hash keys, instead of a loop over every piece at each evaluation. Bench signature unchanged; +4.7% NPS.
- **Per-thread search state** (`search.h`, `search.cpp`): the search is split into a worker that owns its tables and stacks and a pool that owns the workers -- the ground parallel search builds on. Bench signature unchanged.
- **Staged move generation** (`movegen.h`, `movegen.cpp`, `movepick.h`, `movepick.cpp`, `search.cpp`): the transposition table is probed before any move is generated, and a move picker hands the search its moves stage by stage -- the table's move, good captures, killers, countermove, quiet moves, bad captures, underpromotions -- generating each stage only when the search reaches it. +41.6% NPS, +71.6% over 1.7 with the steps above; **about +76 Elo** (n=728).

### Search -- correctness

- **En passant square only when a capture is legal** (`board.cpp`, `board.h`): set, and hashed, only when the side to move has a legal en passant capture. Previously every double pawn push set it, so a position could hash two ways and a repetition through such a push went undetected. **About +10 Elo** (n=4000).
- **Quiescence in check** (`search.cpp`): a side in check cannot stand pat; quiescence now searches every legal evasion, quiet ones included, and scores a side without one as mated. **About +12 Elo** (n=4600).
- **Checks in futility and late move pruning** (`movegen.h`, `movegen.cpp`, `search.cpp`): a complete `gives_check()` -- direct, discovered, castling and en passant checks -- answers without making the move; futility pruning never prunes a move that gives check, and late move pruning spares them at the last ply. Measured slightly negative (-6.9, n=4300), and kept: pruning the checks again measured worse later (-9.0).
- **The static evaluation clamped below the mate and tablebase scores** (`search.h`, `search.cpp`): every evaluation the search uses passes through one function. A scaling of the evaluation by the 50-move counter was added with it (neutral, n=4000) and later removed, after it measured worse in games that reach a high counter (+7.9 without it, n=1536, games started from positions with a high half-move counter).

### Search -- transposition table

- **Buckets** (`tt.h`, `tt.cpp`): four 16-byte entries in one 64-byte cache line, aligned to it, so a probe costs one memory access. Each entry stores its full key XOR its data, read and written as relaxed atomics, so an entry two threads wrote at once never passes for valid. The bucket of a key is chosen by a 128-bit multiply-shift, so the table can have any size; replacement within the bucket weighs depth against age; on Linux the table sits on 2 MB boundaries with huge pages requested. **About +11 Elo** (n=5164).
- **Quiescence on the transposition table** (`search.cpp`): quiescence probes and stores entries of its own, and returns fail-soft scores. **About +32 Elo** (n=1600).

### Search -- tree shape

- **Principal variation search** (`search.cpp`, `search.h`): a node with an open window searches its first move with it and every other move with a zero window first, re-searching with the open window only a move that beats alpha. Reverse futility, null-move pruning, razoring, ProbCut and late move pruning run only off the principal variation; internal iterative reductions apply at expected cut nodes too. **About +32 Elo** (n=1674). Both forms tried in 1.7 had measured negative; neither kept reverse futility and the null move off the principal variation, nor reduced at expected cut nodes.
- **Null-move pruning** (`search.cpp`, `search.h`): runs only with the static evaluation at or above beta, and reduces by 3 + depth/4 + min(3, (eval - beta)/200) plies beyond the move. **About +15 Elo** (n=3690).
- **Late move reductions** (`search.cpp`, `search.h`): reductions from a logarithmic table, int(0.5 + ln(depth) * ln(move) / 2.25), adjusted by a ply each for principal-variation and expected cut nodes, killers and countermove, checks and improvement, and up to two plies either way by the move's history; a reduced move that beats alpha is searched again one ply deeper or shallower depending on its margin. **About +18 Elo** (n=2834).
- **Futility pruning** (`search.cpp`, `search.h`): extended from depth 2 to depth 10, with a margin of 50 plus 60 per ply (60 more when improving). **About +14 Elo** (n=3582).
- **Late move reductions in check, aspiration after a score of 0, interrupted iterations** (`search.cpp`, `search.h`): quiet evasions are reduced like any quiet move; the aspiration window is used after a previous score of 0 too; and when the search stops inside an iteration where a root move already proved better than the last completed iteration's best, that move is played, reported with its score marked `lowerbound`. **About +20 Elo** (n=2542).

### Search -- learning

- **Correction history** (`search.cpp`, `search.h`, `board.h`, `board.cpp`): seven tables learn how far the static evaluation misses what the search finds, and correct it: five indexed by keys over classes of pieces -- the pawns, the minor pieces, the major pieces, each side's non-pawn pieces -- and two by the last two moves. Applied in the main search and to quiescence's stand pat; trained with a gravity update scaled by depth. **About +85 Elo** (n=2000), the largest single gain of the release. In 1.7 a pawn-only form never separated from zero; on 1.8's search, where the static evaluation decides far more, it pays.
- **Butterfly history across searches** (`search.cpp`, `search.h`): halved at each new search instead of cleared, and cleared with each new game; a cutoff now moves the history entries, butterfly and continuation alike, by 16 x depth^2 (capped), where the step was depth^2. **About +26 Elo** (n=2824).

### Parallel search

- **Lazy SMP** (`search.cpp`, `search.h`, `main.cpp`, `uci.cpp`): a new `Threads` option, 1 to 1024. Helper threads run the same iterative deepening on the shared transposition table, each with its own move-ordering tables; the main thread decides the output, the time and the end. Four threads search about 3.96 times as many nodes per second as one on the developer's machine. With one thread the search is unchanged, node for node.
- **The move chosen by a vote** (`search.cpp`, `search.h`): each thread's last completed iteration votes for its move, weighted by score and depth; a proven win decides alone. When the vote picks a helper's move, an `info string` says so.
- **Shared correction history** (`search.cpp`, `search.h`): the position tables of the correction history are one copy that every thread trains and reads, in a block of their own. **About +11 Elo** with two threads (n=4880).

### Endgame tablebases

- **Syzygy tablebases** (`syzygy.h`, `syzygy.cpp`, `src/pyrrhic/`, `CMakeLists.txt`): read through Pyrrhic, Andrew Grant's probing library (MIT license, kept in `src/pyrrhic/` with its license, unmodified except its configuration header). New options `SyzygyPath`, `SyzygyProbeDepth` and `SyzygyProbeLimit`; up to 7-man tables. The search probes win/draw/loss right after a capture or a pawn move, and scores a proven win in a band of its own just below the mates. Info lines report `tbhits`. **About +16 Elo** with two threads (n=2520).
- **The root ranked by the tables** (`syzygy.cpp`, `search.cpp`, `board.h`, `board.cpp`): when the tables hold the root, its moves are ranked by distance to zeroing (or by win/draw/loss when a distance table is missing), taking the half-move clock and any repetition into account, and every thread searches only the best-ranked moves; the scores shown are the tables' verdict, unless the search finds a mate. In 80 positions where the win only just fits the 50-move rule, 1.8 won all 80; without the ranking, none.

### Commands and output

- **`bench`** (`uci.cpp`, `main.cpp`): default depth 25, since depth 18 now takes only a few hundred milliseconds on some positions; a second number gives the threads (`bench 25 4`), to measure scaling.
- **Search output**: the summary of an interrupted iteration gives the score of the move played ("-12cp or better") instead of the completed iteration's.

### Documentation

- **v1.2 and v1.7 documentation corrected** (`docs/v1.2.md`, `docs/v1.7.md`): both pointed to a gauntlet results file that is not part of the repository. The v1.7 reference now gives the Gauntlet 5 result it was waiting for: 469.0/1040 (45.1%), Ordo ~2935.

### Attempted and not shipped

Each of these was implemented in full, measured, and dropped.

- **SEE pruning** in the main search: skipping quiet moves and bad captures whose exchange loses too much. Neutral over 8,160 games (-1.0) and 8% slower.
- **A correction to the singular-extension verification**: with only the excluded move legal, the verification out of check scores a stalemate. Fixing it measured -3.3 over 9,308 games; it is left as it was, to be measured again.
- **Check extension near the horizon only**: 38% fewer nodes, but neutral at 10+0.1 (0.0 over 2,000 games); the extension stays at every depth. Double extensions measured negative and the negative extension neutral.
- **Screened at short time controls and dropped**: capture history (two orderings), history pruning, two-ply continuation history, continuation history updated after re-searches, countermoves kept for the whole game, multicut, mate distance pruning, quiet checks in quiescence, and noisy late move reductions.

### Known limitations

- **Strength with several threads is not yet rated**: every figure above is single-threaded except where stated; the two-thread measurements were taken against the previous build, not against 1.7.
- **The time allocation is 1.7's**: at very long time controls it can spend a large share of the clock on the opening moves. A review is planned for the next version.

---

## [1.7] "Filo" -- 2026-10-04

The largest single-version gain since the engine's early days, and unlike
1.5 it comes from no single fix: roughly half from search heuristics
(history tables, singular extensions, a pawn-structure cache) and roughly
half from evaluation (threat evaluation, endgame scaling, a re-fitted
weight set). Approximately **+130 Elo over 1.6**; direct
self-play vs 1.6: **+139.1 Elo** at 10+0.1.

Every feature was added one at a time and validated by self-play before
the next was included. Six were implemented, measured and rejected or
left unshipped; they are listed at the end of this section.

### Search

- **Two-sided history heuristic** (`search.cpp`, `search.h`): the butterfly history table now applies a penalty as well as a bonus. A quiet move that causes a beta cutoff is rewarded; every quiet move searched before it at the same node -- they had their chance and failed -- is penalized by the same amount. Both updates use the gravity form, which pulls entries toward a fixed asymptote in proportion to how far they already are, so values decay as new evidence accumulates instead of saturating into indistinguishable clamps. Move ordering maps the resulting range back into the band it always occupied, leaving every other ordering tier untouched. Alters the bench signature. **About +15 Elo** (n=5380).
- **Continuation history** (`search.cpp`, `search.h`): a second history table conditioned on the opponent's previous move, indexed by (previous piece, previous destination, moving piece, destination). Where the butterfly table asks how good a move has been in general, this asks how good it has been *as a reply to that specific move* -- the generalization of the countermove heuristic, which remembers only one refutation per opponent move. Combined one-to-one with the butterfly table in move ordering. Unlike the butterfly table it persists across searches within a game (cleared on `ucinewgame`), since the signal learned earlier in a game is exactly what later moves want. Alters the bench signature. **About +25 Elo** (n=2054).
- **Static evaluation always available, cached in the transposition table** (`search.cpp`, `search.h`, `tt.h`, `tt.cpp`): every position outside check now has a static evaluation, not only the shallow ones where pruning fires. The value is taken from the transposition table when the position was seen before, computed otherwise, and refined by a usable stored score bound (a lower bound above the evaluation raises it; an upper bound below it lowers it -- the search knew better than the bare evaluation). Entries carry the evaluation at no size cost: the stored move was packed into its natural 16 bits, freeing exactly the two bytes the evaluation needs, and entries remain exactly 16 bytes (now enforced by a static assertion). Alters the bench signature. **About +20 Elo** (n=2786), and it makes the next entry possible.
- **Improving detection** (`search.cpp`, `search.h`): with an evaluation available at every node, the search can tell whether its position has been getting better since its previous move (two plies up) and modulate three pruning decisions accordingly -- in opposite directions, deliberately. Reverse futility pruning prunes *more* when improving (above beta and rising, the fail-high is trustworthy); move-level futility pruning prunes *less* (below alpha but rising, quiet moves may still recover); late move pruning tightens its threshold when *not* improving (a stalled position promises less from late moves). Measured together with the entry above.
- **Singular extensions** (`search.cpp`, `search.h`): when the transposition table already knows a node's best move to serious depth with a usable bound, the node re-searches itself with that move excluded, at reduced depth, against a window just below the stored score. If everything else fails low, that move is the only good one and is searched one ply deeper -- depth concentrated where the game is actually decided. The verification runs without consulting or writing the entry it is questioning, and hides the excluded move before counting legal moves, so a position with only one legal move is correctly treated as singular. Alters the bench signature (new: 485,984 nodes at depth 8; 239,192,708 at depth 18). **About +5 Elo** (n=16116).

- **ProbCut** (`search.cpp`, `search.h`): the capture-side counterpart to null-move pruning. At non-principal-variation nodes of sufficient depth, the engine tries its sound captures (those that do not lose material on the exchange) with a shallow search against a window set well above beta; if one of them already reaches that raised target, the full-depth search would almost certainly fail high too, so the node is cut immediately. The attempt is gated on the static evaluation being plausibly close to beta, and skipped entirely when a deep transposition-table entry already reports a score below the target, so positions with no prospect of failing high never pay for it. Alters the bench signature. Measured slightly positive over two runs totalling 17,000 games; kept because it costs no speed and the tree it produces is markedly smaller at depth.

- **Pawn structure cache** (`eval.cpp`, `board.h`, `board.cpp`): the part of the evaluation that judges pawn structure -- doubled, isolated, backward and passed pawns and their supporting terms -- depends on nothing except where the pawns are. The board now maintains a second Zobrist key covering pawn placement alone, updated incrementally by the same code that maintains the main position key, and the pawn-structure result is cached under it. Since pawn structure changes rarely during a search, most evaluations now retrieve that work instead of repeating it. The cached values are identical to the computed ones by construction, so the engine plays exactly the same moves at a given node count -- the bench signature is unchanged, which is what proves the cache correct. **About +20 Elo** (n=2468) from the speed alone.

- **Threat evaluation** (`eval.cpp`, `eval.h`): the evaluation now accounts for what each side is attacking, broken down by attacker and victim rather than as a single generic term -- pawns hitting minor pieces, pawns hitting rooks or queens, minor pieces hitting rooks or queens, rooks hitting the queen, enemy pieces that are attacked without being defended, and pawn advances that would create a threat from their new square. The attack maps this needs are the ones the mobility calculation already builds, so they are gathered there rather than recomputed, which keeps the cost to well under one percent of search speed. Alters the bench signature. **About +50 Elo** (n=1138) -- the largest single gain of this release, and measured before any tuning of the new terms.

- **Endgame recognition and scaling** (`eval.cpp`, `eval.h`): the engine no longer scores theoretically drawn material configurations at face value. A king and bishop against a lone king used to evaluate as roughly the value of the bishop -- so the engine believed it was winning a dead draw, and would decline repetitions it should have taken. The final evaluation is now multiplied by a factor chosen from the material signature: heavily reduced when the stronger side cannot force mate at all (lone minor, two knights, two same-coloured bishops), moderately reduced for a rook against a single minor with no pawns, and partly reduced for opposite-coloured bishops with a pawn difference of at most one. Combinations that genuinely win -- two bishops of opposite colours, bishop and knight, rook or queen against a lone king -- are untouched. Crucially the factor is never zero: an outright override to zero was tried in a previous version and cost about 30 Elo, most likely because it erased the difference between keeping a piece and giving it away. A small factor says "this is a draw" just as clearly while preserving that ordering. Alters the bench signature at depth 18 but not at depth 8, since no benchmark position reaches such an ending that shallow. **About +8 Elo** (n=5580).
- **Re-fitted weight set** (`eval.cpp`): all 946 evaluation weights re-optimized against a corpus of 7.15 million labelled positions, after the threat terms above were added with hand-chosen starting values. The correction was concentrated almost entirely where it was expected: the twelve threat weights moved about seven times more than the average of the other 934, and moved coherently -- middlegame values up across the board, endgame values down, which matches what a threat is worth in each phase. **About +6 Elo** (n=12136).

### Robustness

- **Hash option hardened** (`uci.cpp`, `tt.h`, `tt.cpp`): the declared range is now actually enforced, and the maximum was raised from 1024 MB to 1 TiB (1048576 MB). The value is parsed with saturating arithmetic (immune to integer overflow at any digit count), clamped to the declared range, capped to available physical RAM minus a 128 MB reserve so the table never lands in swap (`MemAvailable` on Linux, `GlobalMemoryStatusEx` on Windows), rounded down to a power of two, and allocated with a non-throwing allocation that halves on failure down to a 1 MB floor. Previously an unsatisfiable size aborted the engine (`std::bad_alloc` under `-fno-exceptions`) and a large enough numeric value overflowed the parser into undefined behavior. Every adjustment is reported as a consistent family of `info string Hash ...` lines, and the reported table size is now the size actually allocated. A `setoption Hash` during an active search stops the search cleanly before resizing (same signal-then-join pattern as `ucinewgame`).
- **Unlimited game length** (`board.h`, `board.cpp`): the in-Board history is now a compacting window instead of a fixed-capacity stack. Previously a game beyond ~450 moves combined with a deep search, or a `position` command with more than 512 moves, silently wrote past the end of the history array (undefined behavior; reproduced under AddressSanitizer, clean after the fix at any game length). Repetition detection and search unwinding are unaffected by construction; a `static_assert` ties the kept window to `MAX_PLY`.
- **`go depth` clamped** (`uci.cpp`, `search.cpp`): requests beyond `MAX_PLY - 1` are clamped and reported with an info string. Previously such a request drove a depth-indexed reduction table out of bounds (an out-of-bounds read yielding garbage reductions).
- **`MAX_PLY` raised from 128 to 256** (`types.h`): search lines truncate to a static evaluation that much later; selective depth at long time controls can exceed 128. The mate-score bookkeeping always used a 512-ply window, so no score-space change was needed, and 2D table indexing stays a power of two.

### Evaluation

- **Single-blend evaluation** (`eval.cpp`, `eval.h`): `evaluate()` previously applied the tapered MG/EG blend in four places (the main accumulation plus three helpers returning pre-blended scores); integer division does not distribute over addition, so the evaluation and its linear reconstruction could legitimately differ by up to 3 cp in intermediate phases, and the `trace` command's strict fidelity check reported those benign rounding deltas as bugs on many middlegame positions. `evaluate()` now mirrors the trace decomposition exactly -- every tuned term accumulates raw MG/EG totals, material accumulates exactly outside the blend, and one blend collapses the poles -- so `evaluate() == score_from_trace()` holds bit-for-bit and the strict check is correct as written. Alters the bench signature (new: 634,070 nodes at depth 8; 218,369,478 at depth 18); measured neutral in self-play. The `eval` command's displayed total is now bit-exact as well, and the `trace` output's additional-score label was corrected (material + mopup).

### Documentation

- **v1.6 documentation corrected** (`docs/v1.6.md`): the trace-fidelity explanation now states the real cause and bound (up to 3 cp from four blends against one, not the coefficient recording), and the Gauntlet 4 field description gives the real average (~2677).
- **Source comment corrections**: the evaluation step list and helper contracts updated with the unification; the shelter/storm weight-layout description corrected (2 file categories, 32 slots); the trace-mode notes corrected (the additional score holds material and mopup; the command operates on the current position and takes no arguments).

### Attempted and not shipped

Each of these was implemented in full, measured in self-play, and dropped.

- **Capture history**: a history table for captures, alongside the quiet-move ones. Roughly neutral over 16,250 games and slightly negative at the end. The existing capture ordering -- most-valuable-victim ordering split by static exchange evaluation -- was apparently already good enough that a learned refinement had nothing to add.
- **History pruning**: skipping late quiet moves whose accumulated history is bad enough. Killed before any games were played, by instrumentation: with efficient move ordering, genuinely bad quiet moves are rarely searched at all, so the penalty falls mostly on good-but-not-best moves and pruning on it made the tree grow rather than shrink. The signal is excellent for ordering moves and unsuitable as an absolute threshold.
- **Principal variation search** (two forms): searching later moves at a null window first. Both the textbook ladder and a restricted variant measured negative. The diagnosis is that before the change every move at a principal-variation node produced an exact score for the transposition table; scouting replaces most of those with bounds, and the lost information costs more than the saved nodes return.
- **ProbCut**: kept, but only just. Two runs of the same comparison returned opposite verdicts before a pooled estimate over 17,000 games settled it as slightly positive. It costs no speed and shrinks the tree markedly at depth, so it stayed.
- **Correction history**: learning where the static evaluation is systematically wrong and adjusting it. Its expected range was ruled out early and it never separated from zero; left unshipped.

### Known limitations resolved

- **Drawn pawnless endings evaluated as material** (carried from 1.5 and 1.6): resolved by the endgame scaling described above. King and bishop against a lone king now evaluates near zero instead of near the value of a bishop.

---

## [1.6] "Temple" -- 2026-06-11

**Ordo ~2800, +250 Elo over 1.5.** Self-play vs 1.5: +222.8 Elo (n=10000, +/- 7.0) at 10+0.1. Gauntlet 4 (high-Ordo field): 677.0/1040 (65.1%, Ordo ~2800). The gain is broad rather than concentrated: 1.6 centralizes every evaluation weight into a single tunable vector, tunes it with Texel tuning, makes the piece-square tables phase-tapered, and adds three new evaluation feature groups.

### Evaluation -- Tuning and Tapering

- **Weight centralization** (`eval.cpp`, `eval.h`): every tunable evaluation weight is collected into a single flat array `eval_weights[NUM_WEIGHTS]` (934 entries), organized into named groups by `constexpr int` offsets. Previously weights were scattered as named compile-time constants across the file. The array is deliberately non-const so it can be mutated by the tuner; the eval hot path treats it as read-only by convention.
- **Texel-tuned weight set** (`eval.cpp`): the integrated weights were produced by Texel tuning on a labeled quiet-position dataset. Material was modeled as a separate tunable during tuning and folded back into the PSTs afterward, so `PIECE_VALUE` stays fixed at 100/320/330/500/900 while the evaluation reproduces the tuned values. First change of the 1.6 cycle to intentionally alter playing strength.
- **Tapered piece-square tables** (`eval.cpp`, `eval.h`): each PST square now holds separate middlegame and endgame values (64 squares x 2 phases = 128 entries per group), blended by `game_phase()`. Previously the PSTs were single-valued. Lets the tuner express phase-dependent placement (e.g. king centralization bad in the middlegame, good in the endgame).
- **Weight-group offsets converted from `enum` to `constexpr int`** (`eval.h`): the group-base and per-group offsets were scoped enums; because they are summed in index arithmetic and were different enum types, C++20 flagged the additions as deprecated (`-Wdeprecated-enum-enum-conversion`). Plain integer constants remove the warning and generate identical code.

### Evaluation -- New Feature Groups

- **Pawn shelter / storm** (`eval.cpp`, `eval.h`): new tunable group (`SHELTER_STORM`, 32 slots at offset 868). Shelter scores the friendly pawn nearest the king on the king's file and the two adjacent files, bucketed by rank gap into {1, 2, 3, 4+} (no pawn maps to the worst bucket). Storm scores enemy pawns advancing on those same files, bucketed by advancement. Both tapered.
- **Second king-safety layer** (`eval.cpp`, `eval.h`): new tunable group (`KING_SAFETY_V2`, 16 slots at offset 900), complementing the attacker-count-based `KING_SAFETY`. Scores open/semi-open files toward the king (king's file weighted apart from adjacent files) and safe checks (squares an enemy can check from without being captured, per piece type). Tapered.
- **Tempo** (`eval.cpp`, `eval.h`): bonus for the side to move, added in the new `POSITIONAL2` group (offset 916). Added per the side to move (not per colour), so it breaks White-minus-Black symmetry; added once with the correct sign. **+19 Elo (n=860, LOS 98.5%)** -- the single most valuable feature added in 1.6.
- **Bishop outpost** (`eval.cpp`, `eval.h`): mirrors the knight outpost geometry. A bishop on relative ranks 4-6 on a square no enemy pawn can attack (now or in the future) gets a bonus, larger when supported by a friendly pawn. Bitboard masks/shifts, no per-square loops. **+6.6 Elo (n=3480, LOS 93%).**
- **Passed-pawn refinement** (`eval.cpp`, `eval.h`): four refinements per passed pawn beyond the rank-scaled bonus -- king proximity (own king near is good, enemy king near is bad, endgame-weighted), blockade (enemy piece on the stop square; a minor blockades more effectively than a major), free path (clear run to promotion), and protection (defended by a friendly pawn). All computed in a single pass over passed pawns using masks/fills, no NPS cost. **+10.6 Elo over the tempo+outpost base (n=6520, LOS 99.94%)**; king proximity alone was +5.9 (n=2420), the other three added ~+5 more.

### Evaluation -- Trace and Consistency

- **`trace_evaluate()` and the `trace` command** (`eval.cpp`, `eval.h`, `uci.cpp`): `trace_evaluate()` produces the linear coefficient decomposition of the evaluation, required for Texel tuning; its dot product with `eval_weights[]` reproduces `evaluate()` within the documented tapered-blend rounding tolerance (<=2cp). The `positional2_counts()` helper is the single source of truth shared by the scoring path and the trace path. A new `trace` UCI debug command prints the per-weight coefficients and the engine-vs-trace fidelity check.

### Infrastructure

- **Hardcoded magic numbers** (`bitboard.cpp`): the bishop/rook magic numbers, previously found at startup by a fixed-seed randomized search, are now baked in as constants (`BISHOP_MAGIC_HARDCODED[64]`, `ROOK_MAGIC_HARDCODED[64]`). `init_magic()` uses them directly, so startup only fills the attack tables. Startup time dropped from ~261 ms to ~11 ms (~96% faster) on the Ryzen 7 1700. Attacks are bit-identical (bench unchanged at 618952, depth 8). The randomized search is preserved under `#ifdef FACON_REGENERATE_MAGICS` for offline regeneration if the masks change; not compiled into the normal build.

### Build

- **Version bumped to 1.6, codename "Temple"** (`CMakeLists.txt`): the version-string and binary-name logic distinguishes development codenames (starting with `dev`, which carry the codename as a suffix) from release codenames (no suffix). The version-selection comments were generalized so they need no editing between development and release.

### Features Attempted and Rejected

- **Rook behind passed pawn (Tarrasch rule)**: -9 Elo (n=3020, LOS 2.9%). Conceptually sound but redundant with the rook PST and existing passed-pawn terms.
- **Non-linear mobility (per-count tables)**: -12 Elo (n=5300). Overfit -- tuned per-count values tracked dataset noise; the linear mobility from 1.4 is more robust at this strength.
- **Material imbalance (Kaufman-style: knight/rook/bishop-pair scaled by pawn count)**: approximately neutral to -5 Elo. The tuning itself signaled redundancy (two of three terms wrong-signed vs theory, tiny magnitudes, error barely moved, and the optimizer redistributed existing PST/bishop-pair value rather than adding signal); self-play confirmed it. Redundant with the tuned PSTs and the existing bishop-pair term.

### Known Limitations

- **Drawn pawnless endings evaluated as material** (carried from 1.5): K+B vs K, K+N vs K, K+N+N vs K, K+B+B same-color vs K return raw material rather than 0. Proper resolution requires material-signature endgame recognition or tablebase probing.

---

## [1.5] "Espiga" -- 2026-05-26

**Ordo ~2550, +~220 Elo over 1.4.** Gauntlet 3 (low-Ordo field): 800.5/1040 (77.0%, Ordo ~2550). Gauntlet 4 (high-Ordo field): 345.5/1040 (33.2%, Ordo ~2545). Combined G3+G4 Ordo: ~2550 (n=2080). CCRL 40/15 (n=20, preliminary): 2583.

### Critical Bug Fixes

- **`game_phase()` inversion** (`eval.cpp`): the function returned the opposite of its documented contract -- 0 in startpos (should have been 256 = middlegame) and 256 in pure endgame (should have been 0). Consumers (king_safety, pst_value for the king) were written assuming the documented contract, so they silently used the wrong tables since 1.1: king_safety returned 0 in the middlegame (zeroed by phase_mg=0), and pst_value used PST_KING_EG instead of PST_KING_MG from move 1, incentivizing centralizing the king from the opening. The fix inverts the counting: phase now starts at 0 and adds material present, instead of starting at TOTAL_PHASE and subtracting material absent. Consumers are unchanged. **Single largest source of strength gain in 1.5.**
- **Drawn pawnless endings -- bug acknowledged, fix attempted, fix reverted** (`eval.cpp`): when `evaluate()` detects a pawnless ending with material above `MOPUP_THRESHOLD` (300cp), it calls `mopup_eval` and adds the result to the score. `mopup_eval` correctly returns 0 for theoretically drawn endings (K+B vs K, K+N vs K, K+N+N vs K, K+B+B same-color vs K), but `evaluate()` was only ADDING that 0 to a score that already contained the strong side's material count (320cp for a lone knight, 660cp for two same-color bishops, etc.). The engine evaluates these drawn endings as decisive material advantages. An override that forced the final score to 0 in these cases was implemented and tested. Although the override was technically correct, extended gauntlet testing showed it cost ~30 Elo: the override propagated through search and demotivated the engine from reaching positions whose drawn final endings it could nevertheless often avoid in practice. The override was reverted. The bug is acknowledged and listed under Known Limitations; proper resolution requires material-signature endgame recognition or Syzygy tablebase probing, planned for a future version.

### Search

- **Late Move Pruning (LMP)** (`search.cpp`, `search.h`): at shallow depth in non-PV nodes, once enough legal quiet moves have been searched, additional quiet moves are pruned entirely. Per-depth thresholds in `LMP_TABLE`. Captures, promotions, and killers exempt. Combined with SEE-aware capture ordering for a single shipped iteration.
- **SEE-aware capture ordering** (`search.cpp`, `search.h`): captures are split into two ordering tiers. GOOD captures (SEE >= 0) score above killers and are tried before quiets. BAD captures (SEE < 0) score below history and are tried last. Replaces the single `ORDER_CAPTURE` constant. Shortcut: captures where attacker is no more valuable than victim (PxQ, NxR, etc.) skip the SEE call and are classified GOOD directly. Bench NPS decreased ~22% due to SEE computation on every uncertain capture, but Elo gain dominated.
- **Internal Iterative Reductions (IIR)** (`search.cpp`, `search.h`): when a non-PV node has no TT move at sufficient depth, the depth is reduced by 1 before searching. The next visit (after the reduced search stores a move in the TT) benefits from move ordering.
- **Countermove heuristic** (`search.cpp`, `search.h`): for each (piece, to-square) pair of the opponent's last move, the engine remembers the quiet move that caused a beta cutoff in the child node. Ordered after killers, before history. Requires passing `prev_move` through the negamax call chain.
- **Razoring** (`search.cpp`, `search.h`): at depth 1-2 in non-PV nodes, if `eval + RAZOR_MARGIN <= alpha`, drop into qsearch immediately (`RAZOR_MAX_DEPTH = 2`, `RAZOR_MARGIN = 250cp`). A position so far below alpha that a margin of pawn-and-rook still cannot reach it is unlikely to improve in a shallow search.

### Evaluation

- **Knight outpost refactor** (`eval.cpp`, `eval.h`): the single `KNIGHT_OUTPOST = 20cp` constant is replaced with two graduated bonuses. `KNIGHT_OUTPOST_REACHABLE = 10cp` for knights on squares safe from pawn attack but not pawn-supported. `KNIGHT_OUTPOST_SUPPORTED = 25cp` for knights both safe AND supported by a friendly pawn (firmly anchored).
- **Knight outpost forward_mask fix** (`eval.cpp`): the forward_mask used to disqualify outposts incorrectly included the knight's own rank, causing false-negatives when an enemy pawn sat on the same rank in an adjacent file. Pawns capture diagonally forward, so same-rank enemy pawns cannot attack the knight. Fix: forward_mask is now strictly ahead of the knight. Guarded against undefined behavior (1ULL << 64) for the edge case of a white knight on rank 8.

### Transposition Table

- **TT aging** (`tt.cpp`, `tt.h`, `search.h`): each search bumps a global generation counter (`current_generation`, wraps at 64). Replacement policy uses `(age * 4) + depth_loss`: an entry one generation old is treated as 4 plies shallower for replacement purposes. Allows fresh shallow results to replace deep stale ones from earlier positions. TT entry size unchanged at 16 bytes; generation is packed into the bound byte as `gen_bound = (generation << 2) | bound`.

### Time Management

- **`go infinite`/analysis idempotency** (`timeman.cpp`, `uci.cpp`): `start()` with no time limits sets `infinite = true`, avoiding spurious time-management activation in analysis mode.

### Infrastructure

- **`bench` default depth raised from 15 to 18** (`uci.cpp`): more meaningful per-position measurements. Bench signature: 299,881,540 nodes at depth 18 (deterministic, used as no-regression check).
- **`bench` position rebalancing** (`uci.cpp`): 6 of 10 positions replaced for better time distribution. At depth 18, per-position share went from 0.01%-38.85% (1.4 set) to 2.7%-16.7% (much more uniform). Each position now carries a label describing the search feature it stresses.
- **`bench verbose` flag** (`uci.cpp`): when present, full search output (info lines, currmove, TM messages) is emitted. Default (quiet) mode prints only per-position summary and total.
- **`bench` `TM.infinite = true` during benchmark** (`uci.cpp`): bench now forces infinite TM during the benchmark, so node counts remain reproducible across TM tuning experiments.
- **`bench` short-circuit on mate-in-1** (`search.cpp`): the bench positions occasionally trigger forced-mate sequences at depth 1 -- previously bench would log a "depth 0" line and continue at full TC. Now exits the iteration loop cleanly when a forced mate is found at depth 1.
- **`eval` command** (`uci.cpp`, `eval.cpp`, `eval.h`): new UCI command that prints a per-component breakdown of `evaluate()` for the current position. Useful for tuning and debugging. Calls `evaluate_verbose()` which reproduces `evaluate()` exactly but accumulates each term separately.
- **`evaluate_verbose()` label fixes** (`eval.cpp`): the "game_phase" line in `eval` output said "0 = endgame, 256 = middlegame", which was misleading because phase reflects non-pawn material remaining and does not distinguish opening from middlegame. Corrected to "0 = bare kings, 256 = full non-pawn material". The "skipped" reason strings for the mopup component were also clarified.
- **Mopup insufficient material guard extended** (`eval.cpp`): the guard for theoretically drawn pawnless endings now covers K+N+N vs K and K+B+B same-color vs K, in addition to the K+B vs K and K+N vs K cases already handled in 1.4. Without these the strong side's material exceeded `MOPUP_THRESHOLD` and corner-chasing activated in drawn positions, causing the engine to refuse draws and wander. K+B+B with opposite-colored bishops continues to trigger mopup correctly (winning endgame).
- **`cmd_setoption()` Hash parse safety** (`uci.cpp`): replaced `std::stoi()` with the same manual digit-parse pattern used by `cmd_perft()`. Release builds are compiled with `-fno-exceptions`, so `std::stoi` on a non-numeric value would call `std::terminate()` and crash the engine. Defensive against malformed setoption commands like `setoption name Hash value abc`.
- **Final summary on aborted iteration** (`search.cpp`): when the search is interrupted mid-iteration (hard time limit hit, `stop` command), several minutes of search activity could elapse silently between the last heartbeat and the `bestmove` output. The search now emits a final `info depth` line (raw UCI format, parseable) and an `info string aborted while searching at depth N -- M nodes, h:mm:ss,ms, M nps -- using score from depth N-1: ±Xcp` line (human readable) right before `bestmove`, capturing total work done. Only emitted when the iteration in progress was actually interrupted -- no change when the search ends cleanly at iteration boundary.
- **Command-line `bench` mode** (`main.cpp`, `uci.cpp`, `uci.h`): the binary can now be invoked as `./facon-1.5 bench [verbose] [depth N]` to run the benchmark once and exit, without going through the UCI handshake. Useful for automated NPS regression tests, CI runs, and benchmark sweeps over compilation flags. Banner and TT info are still printed when stdin is a terminal. Unknown command-line arguments produce a usage message and exit code 1.
- **Score sign convention cleanup** (`search.cpp`): the `+` prefix on the AW fail-low/high info strings and the "new best" info string is now applied only when the score is strictly positive (previously used `>= 0`, which produced `+0cp` for exact-zero scores). Zero scores now print as `0cp` without sign, consistent with the new summary line and most other engines.
- **`currmove` output gated by elapsed time** (`search.cpp`): UCI `info depth N currmove M currmovenumber K` lines from the root are now suppressed during the first 2 seconds of each search. At shallow depths (5-12) each root move completes in well under a millisecond, producing hundreds of currmove lines per second. This volume of stdout traffic can saturate the GUI's pipe-reader event loop in some setups, with knock-on effects on observed search throughput. After 2 seconds, `currmove` output resumes normally -- by that point the per-move time is typically long enough that each currmove line is useful rather than spam. Heartbeats, "new best" lines, and final iteration summaries are unaffected.

### Build

- **MSVC support removed** (`CMakeLists.txt`): the previous MSVC branch was non-functional because `bitboard.h` uses GCC/Clang builtins (`__builtin_popcountll`, `__builtin_ctzll`, `__builtin_clzll`) directly without wrappers. Keeping the dead code gave a false sense of portability. The branch has been removed and MSVC is now rejected at configure time with `FATAL_ERROR`. Native Windows builds should use MinGW-w64, either directly on Windows or via cross-compile from Linux.
- **`-fomit-frame-pointer` added to Release builds** (`CMakeLists.txt`): frees `%rbp` as a general-purpose register in the hot search/eval paths. Measured ~+2.3% NPS over the previous flag set on Ryzen 7 1700 (Zen 1). Sole flag change from a deliberate sweep over various GCC tuning options -- other candidates (`-march=x86-64-v3`, `-Ofast`, `-frename-registers`) were rejected due to either compatibility cost or no measurable benefit.


---

## [1.4] "Hoja" -- 2026-04-24

**Ordo ~2330, +430 Elo over 1.3.** Gauntlet 3: 530.5/1040 (51.0%) against 26 opponents (avg ~2310). Self-play vs 1.3: +545 Elo (95.85%, 1120 games). NPS improvement: +53% (Linux), +92% (Windows) over 1.3.

### Search

- **Check extension** (`search.cpp`): `if (in_check) depth++` before depth==0 qsearch entry. Forces check evasions to be resolved at full depth. +30 Elo.
- **Static Exchange Evaluation (SEE)** (`search.cpp`, `board.h`, `board.cpp`): full exchange simulation using `all_attackers_to(sq, occ)` with x-ray discovery. Captures with SEE < 0 pruned in qsearch. Shortcut: skip SEE call when victim >= attacker (always winning).
- **Reverse futility pruning (RFP)** (`search.cpp`, `search.h`): at depth 1-3, if `eval - 100*depth >= beta`, prune the node entirely. Like NMP without the null search.
- **Move-level futility pruning** (`search.cpp`, `search.h`): at depth 1-2, skip quiet moves if `eval + 150*depth <= alpha`. At least one move always searched.
- **LMR table precalculated** (`search.h`, `search.cpp`, `main.cpp`): `LMR_table[MAX_PLY][MAX_MOVES]` initialized at startup replaces per-move `log(depth)*log(move)/LMR_DIVISOR` in the hot path.
- **Move scores computed once** (`search.cpp`): parallel scores array computed O(n), selection sort uses precomputed scores. Eliminates O(n^2) `move_score()` calls. NPS: +9%.
- **Make/unmake legality** (`search.cpp`): `is_legal()` (which copies ~700 bytes of Board per pseudo-legal move) replaced with make, king-in-check, unmake in negamax and quiescence hot paths. NPS: +130%.
- **Quiet queen promotions in qsearch** (`movegen.cpp`, `movegen.h`): `generate_captures()` now includes queen-promotion pushes (pawn to 8th rank without capturing). A free queen was previously invisible to qsearch.
- **Forced move instant-play** (`search.cpp`): when only one legal move exists at root, play immediately with zero search time. Emits minimal `info depth 0` line for GUI compatibility.

### Evaluation

- **Piece mobility** (`eval.cpp`, `eval.h`): pseudo-legal squares per piece (excluding own pieces and enemy pawn attacks). Knight 4cp, bishop 5cp, rook 2cp, queen 1cp per square.
- **Open/semi-open files** (`eval.cpp`, `eval.h`): rook on open file (no pawns) +20cp, semi-open (no friendly pawns) +10cp.
- **Rook on 7th rank** (`eval.cpp`, `eval.h`): +20cp for rook on the opponent's 2nd rank.
- **Bishop pair** (`eval.cpp`, `eval.h`): +30cp when both bishops present.
- **Knight outposts** (`eval.cpp`, `eval.h`): +20cp for knights on ranks 4-6 (relative) that cannot be attacked by enemy pawns.

### Transposition Table

- **Depth-preferred replacement** (`tt.cpp`, `tt.h`): `store()` refuses to overwrite a deeper entry for a different position. Overwrites only if slot is empty, same position, or new depth >= stored depth.
- **TTEntry::depth int8_t to uint8_t** (`tt.h`, `tt.cpp`): `MAX_PLY` is 128, which overflows int8_t. Depth 128 would store as -128, corrupting probe comparisons.

### Time Management

- **MOVES_TO_GO 30 to 25** (`timeman.cpp`): ~20% more time per move.
- **Progressive easy-move** (`search.cpp`, `search.h`): x0.95 per stable iteration (>=5 at depth >=10), cumulative. Cancelled on PV change or score drop >=30cp. Replaces one-shot x0.40.
- **AW fail-high time extension** (`search.cpp`): `1.0 + 0.10 * count * depth_scale`, capped at x1.50. More fail-highs = more time to resolve the window.
- **EXTENSION_FULL_DEPTH 18 to 15** (`search.h`): full extension factor reached earlier, balanced by progressive easy-move.
- **Time cap relaxed** (`timeman.cpp`): `remaining/3` to `remaining*2/5`. More permissive, especially in endgames.
- **Mate reduction guard** (`search.cpp`): `reduce_time("mate found")` only fires when `last_score > 0`. Being mated no longer triggers time reduction.
- **soft_stop reorder** (`search.cpp`): TM extensions now always run before checking soft_stop().
- **go depth X fix** (`timeman.cpp`): depth-limited search without clock now sets `infinite=true`. Previously activated TM fallback.
- **movestogo UCI parameter** (`timeman.h`, `timeman.cpp`, `uci.cpp`): parsed from `go ... movestogo N`, used instead of hardcoded constant.

### Infrastructure

- **bench command** (`uci.cpp`, `uci.h`, `search.h`): 10 hand-crafted positions, depth 15 default. Reports per-position nodes + total NPS. Quiet by default; `bench verbose` shows full search output.
- **all_attackers_to()** (`board.h`, `board.cpp`): returns all attackers of both colors using parameterized occupancy. Used by SEE for x-ray discovery.
- **move_to_uci() deduplication** (`types.h`, `search.cpp`, `uci.cpp`): identical static functions moved to types.h as shared inline.
- **FACON_DEBUG build mode** (`CMakeLists.txt`, `search.h`, `search.cpp`): `cmake -DFACON_DEBUG=ON` enables LMR/NMP/TT diagnostic counters. Zero cost in release builds.
- **Dev codename detection** (`CMakeLists.txt`): handles dev, dev-rc1, dev-rc2, etc.


---

## [1.3] "Yunque" — 2026-04-11

**Ordo ~1900, +200 Elo over 1.2.** Gauntlet 2: 572.0/1040 (55.0%) against 26 opponents (avg ~1870). Self-play vs 1.2: +240 Elo (1000 games).

### Pre-work bug fixes

- **NMP depth floor** (`search.cpp`): the NMP recursive call was passing `depth - 1 - NMP_REDUCTION` without a floor. At `depth == NMP_MIN_DEPTH` (3) this produces -1, which with the corrected `depth == 0` condition no longer enters quiescence — causing infinite recursion and a search hang at depth 4+. Fixed: `std::max(0, depth - 1 - NMP_REDUCTION)`.
- **`depth <= 0` → `depth == 0`** (`search.cpp`): prerequisite for LMR. With reductions, a node can be called with a reduced depth of exactly 0; `depth == 0` enters quiescence precisely at that point. Negative depths are no longer silently absorbed — they cause a detectable hang. All reduction call sites use `std::max(0, reduced_depth)`.

### Infrastructure

- **Centralized version system** (`CMakeLists.txt`, `src/version.h.in`, `src/version.rc.in`): `PROJECT_VERSION` and `FACON_CODENAME` in `CMakeLists.txt` are the single source of truth. CMake generates `version.h` at build time via `configure_file`. Binary name, startup banner, UCI `id name`, and Windows version resource all derive from these two variables. To release: set `FACON_CODENAME "Yunque"` and recompile. `src/version.rc` (static file from 1.2) is deleted — replaced by `src/version.rc.in`.
- **`bitboard.cpp` init message gated** (`bitboard.cpp`): "Initializing magic bitboards... done." now only prints when stderr is a terminal (`isatty()`). Suppressed when launched by GUI or fastchess.
- **`perft` command** (`uci.cpp`, `uci.h`): `perft N` counts leaf nodes to depth N from the current position and reports total nodes and elapsed time. `perft divide N` breaks the count down per first legal move. Bulk-counting optimization at depth 1. Verified: startpos depth 5 = 4,865,609.
- **Build directory naming** (`CMakeLists.txt`): quick start updated from `build` to `build-linux` / `build-windows`.

### Search

- **LMR (Late Move Reductions)** (`search.cpp`, `search.h`): moves searched after the first `LMR_MIN_MOVES` (3) legal moves at depth ≥ `LMR_MIN_DEPTH` (3) are searched at reduced depth if quiet and not in check. Formula: `reduction = log(depth) × log(move_number) / LMR_DIVISOR` (2.25). Re-searched at full depth if the reduced search raises alpha.
- **History heuristic** (`search.cpp`, `search.h`): `history_[color][from][to]` incremented by `depth²` on beta cutoffs. Replaces flat `ORDER_QUIET=0` score for quiet move ordering. Capped at `HISTORY_MAX` (50,000). Reset each search.
- **Aspiration windows** (`search.cpp`, `search.h`): iterative deepening searches with a ±`ASP_WINDOW` (50cp) window around the previous score from depth 4+. On fail-low or fail-high, widens only in the failing direction and doubles delta. Full window used for depth < 4 and mate scores.
- **Aspiration window fail-low fix** (`search.cpp`): the original fail-low handler set `beta_asp = (alpha_asp + beta_asp) / 2`, squeezing the upper bound. On re-search, TT and LMR interactions can cause the score to rebound above the narrowed ceiling, triggering a spurious fail-high and forcing a third search (yo-yo effect). Fixed: on fail-low, widen alpha only; leave beta unchanged. Standard implementation.
- **Aspiration window verbosity** (`search.cpp`): fail-low and fail-high events emit `info string ASP fail-{low|high} depth D score S window [α, β] delta D` lines, consistent with TM extension/reduction verbosity.

### Evaluation

- **Pawn structure** (`eval.cpp`, `eval.h`): five terms via bitboard operations — isolated (−15cp), doubled (−15cp), backward (−12cp), passed (rank-scaled: 0/0/10/20/35/55/80cp), connected (+8cp). All computed symmetrically for both colors.
- **Mopup insufficient material guard** (`eval.cpp`): K+B vs K and K+N vs K are theoretical draws. Both positions exceed `MOPUP_THRESHOLD` (300cp) and previously activated mopup. `mopup_eval()` now returns 0 when the strong side has exactly one minor piece and no pawns.

### Time Management

- **Quadratic extension scaling** (`search.cpp`, `search.h`): `extend_time()` calls in `go()` pre-scale the factor by `(depth² / EXTENSION_FULL_DEPTH²)`. PV changes at depth 2–9 have near-zero effect; extensions at the engine's operating depth (14+) apply the full factor. `EXTENSION_FULL_DEPTH = 18`.
- **`accumulated_ext_` cap removed** (`timeman.cpp`, `timeman.h`): the old 2.0× cap caused near-zero quadratic factors at low depths to consume the extension budget before real extensions at depth 14+ could fire. The soft limit is now bounded only by the hard limit.
- **`extend_time()` guard** (`timeman.cpp`): `if (factor <= 1.0) return` — a factor ≤ 1.0 would shrink the soft limit silently. Use `reduce_time()` instead.
- **`reduce_time()`** (`timeman.h`, `timeman.cpp`): mirrors `extend_time()`. Multiplies the soft limit by a factor < 1.0, floored at `MIN_TIME_MS`. Triggers: mate found (×0.05, one-shot), forced move (×0.1), PV+score stable ≥ 7 iterations at depth > 12 (×0.4, one-shot).
- **`mate_reduction_applied_`** (`search.h`, `search.cpp`): one-shot guard for the "mate found" reduction. Without it, `is_mate_score()` is true on every subsequent iteration, collapsing the soft limit exponentially (×0.05^N).
- **`stable_iters_`** (`search.h`, `search.cpp`): counter for consecutive stable iterations (same PV move, score change < 3cp at depth > 12). Threshold raised from 3 to 7; easy-move factor changed from ×0.6 to ×0.4.
- **`cancel_easy_move()`** (`timeman.h`, `timeman.cpp`): reverses a prior easy-move reduction before applying a PV change or score drop extension. Multiplies soft limit by 1/factor. Does not touch `accumulated_ext_`.
- **Emergency hard limit** (`timeman.h`, `timeman.cpp`, `search.cpp`, `search.h`): when a depth ≥ 25 iteration completes, `TM.raise_emergency_limit()` raises the hard limit from 33.3% to 50% of raw remaining clock. Fires once per move. Allows genuinely deep, complex positions to use more time than the normal cap permits.

### Infrastructure / Bugfixes

- **Race condition in `cmd_ucinewgame()`** (`uci.cpp`): `TT.clear()` (which uses `std::memset`) could race with `TT.probe()` / `TT.store()` in the search thread if "ucinewgame" arrived while searching. Fixed by joining the search thread before clearing the TT and resetting the board.
- **`move_to_san()` castling check/mate** (`board.cpp`): the castling branch returned immediately (`"O-O"` / `"O-O-O"`) before reaching the check/checkmate detection block. Castling moves that deliver check or mate were missing the `+` or `#` suffix. Fixed by setting `san` instead of returning, so the check/mate annotation runs for all move types.
- **`seen[]` guard mismatch** (`search.cpp`): the PV repetition detection array was enlarged to `MAX_GAME_HISTORY + MAX_PLY + 2` (1154 slots) in 1.2, but the insertion guard still used `MAX_GAME_HISTORY + MAX_PLY` (1152), stopping 2 entries short. Updated the guard to match the array size.
- **Mopup insufficient material guard — implementation** (`eval.cpp`): the guard documented in 1.3 (K+B vs K and K+N vs K return 0 from `mopup_eval()`) was described in `eval.h` but never implemented in `eval.cpp`. Added the check: if the strong side has exactly two pieces (king + one minor), `mopup_eval()` returns 0.

---

## [1.2] "Rojo Vivo" — 2026-03-23

**+33.5% over 1.1** (870.0/1040 = 83.7% vs same 26-opponent field at 2min+1sec; Ordo **~1700**)

### Pre-work fixes

- **`unmake_move()` hash corruption** (`board.cpp`): `hash = st.hash` was placed *before* the piece operations (`move_piece`, `put_piece`, `remove_piece`), each of which XOR the hash incrementally. The restored hash was immediately re-corrupted by those ops, causing the board hash to differ from the saved pre-move value after every unmake. Fixed by moving `hash = st.hash` to the last line of `unmake_move()`, after all piece operations. Latent bug since 1.0 — affected TT hit rates, repetition detection, and PV display. The alternating root hash visible between iterative deepening iterations was a direct symptom.
- **`make_null_move()` full_move_number corruption** (`board.cpp`): `make_null_move()` never incremented `full_move_number`, but `unmake_null_move()` decremented it when `side_to_move == BLACK` after the flip. Every null move by Black corrupted the move counter. Fixed: added `if (side_to_move == WHITE) full_move_number++;` in `make_null_move()` after the side flip.
- **Double `generate_all_moves()` in TT probe path** (`search.cpp`): when a TT hit produced a valid `tt_move`, the code generated moves once to validate the TT move, then generated again for the main move loop. Eliminated by moving a single generation before the TT probe and reusing it. ~2-5% nps improvement.
- **Static linking Windows Defender false positive** (`CMakeLists.txt`): the global `-static` flag produced fully-static PE binaries that triggered Windows Defender's cryptominer heuristic. Replaced with selective static linking (`-static-libgcc`, `-static-libstdc++`, `-Wl,-Bstatic,-lwinpthread,-Bdynamic`).
- **Windows version resource** (`src/version.rc`, `CMakeLists.txt`): new file with `FileDescription "Facon Chess Engine"` and `CompanyName "Carlos M. Canavessi"`. Shows metadata in Explorer → Properties → Details.

### Search

- **Null Move Pruning (NMP)** (`search.cpp`, `search.h`): if the side to move can pass their turn and still cause a beta cutoff at reduced depth, the position is too good for the opponent and we prune. Guards: `do_null`, not in check, `ply > 0`, `depth >= NMP_MIN_DEPTH` (3), non-pawn material present (avoids zugzwang in pawn endings). Reduction: `NMP_REDUCTION = 3`. Zero-window search: `-negamax(board, -beta, -beta+1, depth-1-R, ply+1, false)`.
- **Triangular PV array** (`search.cpp`, `search.h`): replaced TT-based PV retrieval with an explicit `pv_table_[MAX_PLY][MAX_PLY]` / `pv_length_[MAX_PLY]`. PV is updated on every alpha raise by copying the child's line. PV is reset (`memset`) at the start of each iteration. Eliminates stale PV moves from previous iterations.
- **PV display — repetition detection** (`search.cpp`): the PV walk in `go()` seeds a `seen[]` array with all hashes from `board.history[0..history_ply-1]` (game history before the root) plus the root hash itself. After each `make_move()` in the walk, if the resulting hash appears in `seen[]` the move is not printed and the walk stops. Eliminates the `"PV continues after threefold repetition"` warning from GUIs.

### Evaluation

- **Mopup evaluation** (`eval.cpp`, `eval.h`): bonus for the winning side in pawnless endings where `|score| >= MOPUP_THRESHOLD` (300cp). Rewards pushing the losing king to the corner (`MOPUP_CORNER_WEIGHT=10` × Manhattan distance from center) and keeping kings close (`MOPUP_PROXIMITY_WEIGHT=5` × (14 − Manhattan distance)). Applied from the winning side's perspective.

### Infrastructure

- **UCI threading** (`uci.cpp`, `uci.h`): `cmd_go()` now launches the search in a dedicated `std::thread`. The UCI loop returns immediately and can process `stop` while search runs. `cmd_stop()` sets `TM.stop` and joins the thread. Previously `stop` was ignored while searching.
- **`isatty()`-gated output** (`uci.cpp`, `main.cpp`): the startup banner, `TT.print_info()`, and the interactive `> ` prompt are suppressed when stdin is not a terminal (i.e. when launched by a GUI or fastchess). Output is clean for automated use.
- **TT silent constructor** (`tt.cpp`, `tt.h`): `TT` is a global object initialized before `main()`. The constructor now calls `resize(mb, silent=true)` so no output is emitted during static initialization. `print_info()` is called explicitly from `main()` after the banner, gated behind `isatty()`. Eliminates the TT message appearing before the banner.
- **`probe_move()` removal** (`tt.h`, `tt.cpp`): dead code removed. The root no longer relies on TT probes for bestmove — `root_best_move_` is set directly in `negamax()`.

### Observability

- **currmove/currmovenumber** (`search.cpp`): at ply 0 with `depth > 1`, each root move is announced as it begins searching via `info currmove <move> currmovenumber <n>`. Provides real-time visibility into which root move is being evaluated.
- **New-best SAN info string** (`search.cpp`, `board.h`, `board.cpp`): whenever the best move at the root *changes relative to the previous completed iteration*, an `info string` is emitted: `info string new best: Nf3+ +0.31 -- move 3/20 depth 11 [0:01:23,450]`. Guarded by `prev_best_move_` member — without this, alpha resetting at the start of each depth would fire on every iteration even for the same move. Time formatted as `h:mm:ss,ms`.
- **Heartbeat** (`search.cpp`): if `HEARTBEAT_INTERVAL_MS` (5 minutes = 300 000 ms) have passed since the last output, two lines are emitted: a standard `info depth ... nodes ... nps ... time ... hashfull` line (so Arena updates its stats panel) followed by `info string still searching -- last completed depth N`. Previously combined into one line using a mixed `info ... string` format that Arena did not display.

### Time Management

- **`extend_time()` reason parameter** (`timeman.h`, `timeman.cpp`): `extend_time(double factor, const char* reason = "")` now accepts an optional reason string. When non-empty, emits `info string TM extend xF (reason) -- soft Xms -> Yms [h:mm:ss,ms]`. Call sites: `TM.extend_time(1.5, "PV change")` and `TM.extend_time(1.25, "score drop")`.
- **`start()` allocation report** (`timeman.cpp`): on `start()`, emits soft/hard limits and the effective clock (after overhead deduction) for the current move.
- **Time forfeit fix** (`timeman.cpp`): engine was losing a large fraction of gauntlet games on time due to three compounding issues. Fix: `OVERHEAD_MS = 100` subtracted from remaining clock upfront before all limit calculations; `HARD_FACTOR` lowered 3.0 → 2.0; `SAFETY_FACTOR` lowered 0.95 → 0.90; hard_limit capped at `remaining / 3` (was `/ 2`); `should_stop()` triggers `STOP_GRACE_MS = 100` before the hard limit to guarantee bestmove delivery before GUI clock expires.

### Post-release bugfixes

- **Quiescence time check** (`search.cpp`): `quiescence()` checked `stats_.nodes & 2047` to decide when to call `TM.should_stop()`, but `stats_.nodes` is only incremented in `negamax()`. During deep tactical sequences with many recursive qsearch calls without returning to negamax, the condition was frozen and the time check never fired. Fixed by switching to `stats_.qnodes & 2047`.
- **Nodes / NPS reporting** (`search.cpp`, `search.h`): all UCI output (end-of-iteration info line, heartbeat, new-best) reported `stats_.nodes`, which only counts negamax nodes. `stats_.qnodes` (quiescence nodes) was never included. In tactical positions qsearch can generate 5–10× more nodes than the main search, causing reported node count and NPS to be severely underestimated. Fixed by reporting `stats_.nodes + stats_.qnodes` everywhere.
- **PV seen[] array size** (`search.cpp`): the repetition-detection array in the PV walk was declared `seen[MAX_GAME_HISTORY + MAX_PLY]` (1152 slots). In the worst case the seed pass fills up to 1025 slots and the walk adds up to 128 more, requiring 1153. The existing overflow guard prevented an actual out-of-bounds write but silently skipped registering the last position, creating a theoretical blind spot. Fixed by declaring `seen[MAX_GAME_HISTORY + MAX_PLY + 2]`.

---

## [1.1] "Herrumbre" — 2026-03-11

**+140 Elo over 1.0** (Ordo 1360, gauntlet 1040 games at 2min+1sec vs field avg ~1358)

### Search
- **Killer move heuristic**: quiet moves that cause a beta cutoff are stored per-ply (two slots per node) and tried before other quiet moves in sibling nodes. Improves move ordering in quiet positions where MVV-LVA has no effect.
- **Dynamic time management**: replaced the fixed time budget with a soft/hard limit model. The soft limit is extended when the PV move changes between iterations (×1.5) or the score drops by ≥30 centipawns (×1.25). The hard limit acts as an absolute ceiling.
- **seldepth tracking**: maximum depth reached including quiescence search is tracked in `stats_.seldepth` and reported in the UCI info line each iteration.

### Evaluation
- **King safety**: penalty for enemy pieces attacking the king zone (king square plus adjacent squares). Attack weights: Knight=2, Bishop=2, Rook=3, Queen=5 (queens counted twice). Penalty grows quadratically with total weight and scales with game phase (middlegame only).

### Stability
- **Abort flag** (`abort_search_`): when the hard time limit is hit inside the search, a flag is set and every level of the call stack returns immediately. Ensures all `unmake_move()` calls execute, leaving the board consistent.
- **Root best move tracking** (`root_best_move_`): best move at ply 0 saved directly inside `negamax()`. Eliminates `bestmove 0000` outputs.
- **`is_legal()` piece ownership check**: verifies the from-square contains a piece belonging to the side to move before the expensive board copy. Catches ghost moves from stale TT entries.
- **TT move validation**: TT moves verified against generated move list before use for ordering. Hash collisions cannot produce garbage in the sort.
- **TT pollution prevention**: if `abort_search_` is set when returning from a child node, result discarded without TT store.
- **`safe_move` pre-seed**: first legal move stored before the ID loop as last-resort fallback. Guarantees `bestmove` is never `0000`.

### Cleanup
- `probe_move()` removed from `tt.h`/`tt.cpp` — dead code.
- Non-ASCII characters removed from all source files.

---

## [1.0] "Óxido" — 2026-03-05

Initial public release.

### Engine
- Bitboard board representation with redundant piece array for O(1) square queries
- Magic bitboards for sliding piece attack generation
- Zobrist hashing with incremental updates on make/unmake
- Full make/unmake move stack supporting any game length
- Draw detection: threefold repetition and 50-move rule

### Move Generation
- Complete pseudo-legal move generation for all piece types
- Separate capture-only generator for quiescence search
- Handles all special moves: castling, en passant, promotions

### Search
- Negamax alpha-beta with iterative deepening
- Quiescence search at leaf nodes
- Transposition table (Zobrist hash, 16 MB default, configurable via UCI)
- Move ordering: TT move first, then MVV-LVA for captures, then quiet moves
- Time management with Fischer clock support and movetime override

### Evaluation
- Material count (P=100, N=320, B=330, R=500, Q=900)
- Piece-square tables for all piece types
- King PST interpolated between middlegame and endgame tables based on remaining material

### UCI
- Full UCI protocol support
- Supported commands: `uci`, `isready`, `ucinewgame`, `position`, `go`, `stop`, `setoption`, `quit`
- Supported options: `Hash` (transposition table size in MB)
- Debug command: `d` (display current board)

### Build
- CMake build system, C++17
- Linux native build (GCC/Clang)
- Windows cross-compilation via MinGW-w64
- Statically linked Windows binary
