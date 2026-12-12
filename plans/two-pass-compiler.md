# The compiler in two passes

An implementation plan (2026-12-11). It changes how the compiler uses its room, not the language: a
program means what [the spec](../docs/spec/language.md) says, and [conforming
implementations](../docs/spec/conformance.md) says what must stay the same, errors included.

## Why

The compiler writes code as it reads, into tables it has to size before it knows the program. So it
guesses: `rio_limitsFor` shares the room out by rules of thumb, and when a table fills it tries again,
with a measuring check, a hint from the last compile, procs packed as they end, or without procs nothing
calls. Each fix is a try more:

- **Room wasted:** Maps took four tries and left about 9 KB of slots unused; tables sized from a share
  leave room code and strings could have had.
- **Bugs from guessing:** 2026-12-05's two (a string filling the room not tried again; the slots kept at
  their first guess) were both in the guessing, not the language.
- **Time:** one to four compiles (Music on the board: 4.2 s, 1.8 s with the hint).
- **Work after writing:** procs nothing calls are found after their code is written (`rio_dropUnused`),
  frames shared after (`rio_shareFrames`), and the code packed into its run form after (`rio_pack`), each
  moving what's written.

Two passes size everything exactly: the first learns what the program needs, the second writes it once,
where it goes.

## What stays

- The language, the run form (packed instructions, `rio_codeFrames`), images, the VM, the C backend
  and native code: what comes out of a compile is laid out as now, or better packed.
- Errors at the same lines (the doc examples and `tests/*.rio` say which), and the C API (`rio_compile`,
  modules, the source window, the check, the REPL).
- Most of the 20,000 lines: the lexer, parsing and checking (`expr.c`, `statements.c`, `decls.c`,
  `operators.c`) stay the front of both passes. What changes is where they write.

## The two passes

### Pass one: the survey

Reads all the source (the main file, its modules and includes, through the window as now), declares
everything, and checks everything: every compile error is found here, so the editor's check is pass one
alone. It writes no code. It keeps:

- **The declarations:** every type, field, constant, global, proc signature and module, in the tables
  pass two uses, sized as they fill (pass one has the room code would take, so they can grow: a chunk
  at a time from the bottom of the room).
- **A record per proc:** its frame (locals and temporaries, in words), its instructions counted (as
  they'd be written, unpacked: an upper bound), its constants and its strings' bytes, its line entries,
  whether it's native, and where it starts in the source (so pass two can find it again).
- **The calls:** for each proc, the procs it calls (a callee number a call site, not repeated), and the
  roots: the top-level code, what's exported or a host's (callbacks), and every proc taken as a value.

Each proc's own working state (its locals' names, scopes) is dropped as it ends; only its record stays.

### Between: the layout

From the survey, before any code:

- **What's reachable:** from the roots, through the calls. The rest is never written (and needs no
  room), though pass one has checked it.
- **Frames:** shared as `rio_shareFrames` shares them now, but from the call graph and the frames'
  sizes: each reachable proc's frame gets its final first slot, and the return stack its depth.
- **The tables, exact:** constants, slots, the string pool, the line table, each sized to what's used.
- **The code's room:** what's left, known before writing. Too little, and the compile fails here, saying
  how much more it needs ("needs 4,812 bytes more for code"), not partway through.
- **Native code:** its room from the other end of the code's, for the procs marked native.

### Pass two: writing

Reads the source again, with the declarations already there (it declares only locals, as it goes), and
writes each reachable proc's code once, at its final slots, straight into the run form: no relocation
after. It skips the bodies of procs nothing reaches. Strings go into the exact pool and line entries into
the exact table. A native proc is compiled to machine code as its bytecode ends (on ARM).

Pass two can't find an error pass one didn't (the same front, the same checks): if it does, or needs
more room than the survey counted, that's a compiler bug, stopped at once with an internal error, and
tests make sure it never happens.

### Memory, as it goes

```text
pass one:   [compiler state][declarations ->   ...free...   <- proc records, calls]
layout:     [compiler state][declarations][consts][slots][code ->     <- native][strings][lines]
pass two:   the same, the code and strings filled in their exact room
finished:   the run layout, as now (rio_finish), with nothing to move
```

The proc records and calls (about 16 bytes a proc and 4 a call: Maps, about 400 procs and 3,000 calls,
under 20 KB) live where the code will go, and are read before the code overwrites them.

## What becomes of today's mechanisms

| now | then |
|---|---|
| `rio_limitsFor`: tables from a share of the room | sized from the survey, exactly |
| tries, again and again, when a table fills | none: one survey, one write |
| the measuring check (`rio_measure`) | pass one is it |
| the hint (`rio_compileHint`) | the survey, kept, so an unchanged program skips pass one; or dropped, if pass one's cheap enough |
| `rio_dropUnused` after writing | the survey's reachability: never written |
| `rio_shareFrames` after writing, then relocation | between the passes: the code written at its final slots |
| `rio_pack` after writing | written packed, or packed as each proc ends (plans/packed-procs.md) |
| the editor's check | pass one alone |
| the REPL | the two passes for each entry, the declarations kept between entries |

## The work, in order

Each step keeps every test passing, the old way still there until the new one replaces it:

1. **The spec, thorough** (2026-12-11 started: [conforming implementations](../docs/spec/conformance.md)):
   a grammar drawn from the parser (`docs/spec/grammar.md`), each production checked by a test that
   parses with it; every compile and runtime error with an example; what's still unsaid found by the
   tests below and written down. The new compiler is written to the spec, not to the old one's quirks.
2. **The emitter behind one interface:** every write of code, a constant, a string or a line entry
   through a few calls, with a counting sink that writes nothing. Compiling with the counting sink is a
   first pass one; the old compile, with the real sink, is unchanged. *Done (2026-12-11): see below.*
3. **The survey:** the proc records and calls from the counting pass; checked on the whole corpus
   against what the old compiler ends with (each table's use, each frame, what's dropped): the same.
   *Done (2026-12-11): see below.*
4. **The layout:** reachability and frames from the survey; tables carved exactly; the code's room
   known, a too-big program failing before pass two.
5. **Pass two:** written at the final slots, unreachable bodies skipped, no `rio_dropUnused`, no
   relocation in `rio_shareFrames`; then packed as written (or as each proc ends). *Done as 5a
   (2026-12-11): unreachable bodies skipped, the rest kept: see below.*
6. **Native code** from the other end, as each native proc ends. *Done (2026-12-12), at the finish: see below.*
7. **The old way out:** `rio_limitsFor`'s shares, the tries, the measuring check, the hint (or the hint
   becomes the kept survey); the editor's check and the REPL on the passes. *Done (2026-12-11), but the REPL:
   see below.*
8. **Native procs calling host procs** (with it, from the roadmap): the JIT calling a host proc's C
   directly, its arguments laid out as the VM's, so a native loop can use random numbers, maths and
   Rinc's drawing without handing back to bytecode. *Done (2026-12-12), with step 6.*

### Steps 2 and 3, as built (2026-12-11)

- **The emitter** (codegen.c, compiler.h): `rio_emit` (each instruction, its line entry with it),
  `rio_newConsts` (room for constants), `rio_keepString` (string bytes kept), `rio_sinkStatement` (a
  top-level statement starts). The sink is a flag, `c->counting`, not a set of function pointers: the two
  sinks differ in very little. The real one is the old compile, byte for byte (the images and C of every
  .rio in the repository the same; only the compiler's state is a few bytes bigger, which moves where a
  program far too big for its room first fails).
- **The counting sink can't write nothing.** The front reads what it wrote: peepholes change the last
  instructions, jumps are patched, a loop's condition is copied, a literal of constants is undone, a
  native proc's code is checked. So it keeps the code and line entries of the top-level statement being
  compiled (a proc's whole body), lets go of them as the next starts (but the last two instructions,
  which a peephole may still fuse), and counts pcs from the program's start (`codeBase`), so the line
  table's steps come out the same. Constants and strings it keeps, as the front reads them back (constants
  shared, strings joined). Pass one's room for code is the biggest statement's: 736 instructions (5.9 KB)
  in the corpus (a Studio app).
- **The survey** (compile.c; `rio_setSurvey`, `rio_Survey` in rio.h): a record per proc (statement start,
  instructions, its code packed as it ends in units, frame words, constants, string bytes, line entries,
  native, flags), its callees once each, and the roots (callbacks, the host's names, what top-level code
  calls); then what they reach and the frames laid out as `rio_placeFrames` lays them out. The compile
  after it checks what it writes against it: each proc as it ends (and its packed units, when procs are
  packed), the tables, what `rio_dropUnused` keeps and the code left, and each shared frame and depth. A
  difference fails the compile ("survey: ..."). `rio -survey file.rio` prints one; a build with
  `-DRIO_SURVEY_CHECK=ON` checks every compile.
- **Checked:** rio's suite (52 tests: every doc example, `tests/*.rio`, the 400 random programs of the view
  tester), again with every proc packed as it ends (`rio_PACK_PROCS_ALWAYS`); Rinc's 155 tests (its apps,
  system apps, library); Studio's ten suites (Maps, Music, Paint and the rest, packing included). All
  the same; a survey made off by one fails 125 of Rinc's tests.
- **What it found:** a proc's frame can become its own after the proc ends: a caller storing a union into
  its parameter takes their address. So whether a frame is shared is known only when the source ends
  (from the address-taken slots), not from the proc's record alone.
- **Exact, and bounds:** instructions, frames, the layout and what's reached are exact, and the
  instructions written once the unreached are dropped. The constants are exact for all of the program; for
  only what's reached they're an upper bound (a constant an unreached proc made first may be one a reached
  proc shares). String bytes are counted by when they're lexed (a string token read ahead past a proc's
  end counts as the proc's), so a proc's are near, the total exact. Line entries are exact for all of
  it, an upper bound for what's reached.
- **For step 4:** code names slots from mem's start while it's compiled, so where the constants' room ends
  moves every slot; the survey ran with the compile's own limits. A layout that sizes the constants from
  the survey changes slot numbers, and with them which operands still name a slot (`rio_SLOTS_END`) rather
  than going by address: pass two should name slots from the frame (as packed code does), or pass one run
  with the room it will have. And `rio_constLiteral` folds a literal only when the pool has room to run it,
  so a fold can differ between two passes with different room: it should not depend on room.

### Step 4, as built (2026-12-11)

- **The layout** (compile.c, `rio_layoutProgram`): every compile without a `rio_Limits` (not a check's or a
  REPL's) surveys first, its records in its own room (the pool's top), its tables three quarters of the room
  as a check shares them out; a table filling reads it again with every table grown by how far it got (or,
  read to its end with no room for its records, the tables as used). Then the compile's tables are the
  survey's counts: exact for symbols, names, types, fields, procs, params, nesting, modules; constants and
  slots an upper bound (the unreached procs, passed over by `skipBig`, make none); slots counted from the
  constants' end, so the survey's numbers move down alike (`rio_SLOTS_END` crossed: surveyed again with the
  constants exact). The code's room is known: all of it unpacked, or packed as procs end when that doesn't fit,
  or too big (then tried the old way, which reports as before). No layout (an error in the program): as before.
- **The hint is gone** (`rio_compileHint`, `rio_setCompileHint`, `rio_HINT_BYTES`; Rinc's `.hint` cache).
- **Room no longer changes what's written:** a literal of constants is folded or the compile's out of room;
  a proc's packed size never falls back to all-wide.
- **Old bugs it found:** a packed proc's short `K` operand (a slot under 256) wasn't moved when frames were
  shared, so with few constants a global read as 0 (`rio_relocatePacked`); and a body passed over
  (`rio_skipBody`) read `xs[end]` as a block's end (tests/unused/tools.rio has one now).
- **Measured** (`rinc -m`, before → after): Maps, free running 772 → 3,000 bytes, room for code and strings
  166.5 → 181 KB (it no longer needs its procs packed as they end); Music and Paint, the same running, the
  room 147 → 199 and 144 → 203 KB; Help 7,852 → 8,480 bytes free, Edit 10,504 → 11,084. One survey each.
- **Left for step 5:** slots named from the frame; constants and slots exact rather than bounds (the
  unreached procs' share counted apart); pass two writing only what's reached, at its final slots.

### Step 5a, as built (2026-12-11)

The user's choice instead of the full step 5: today's finish kept (constants kept only if used, slots packed
after them, shared frames, the whole program packed at the end), so running memory is as it was.

- **Pass two skips each unreached proc outright:** no jump around it (`rio_beginProcAt`), its body passed
  over (`rio_skipBody`), its code dropped as it ends. Which: `vm->written`, a bit a proc, which the survey
  leaves at the very top of its room (`rio_carveRecords`) and the compile's room ends below
  (`rio_startCompiler`): any number of procs (the old `dropBig` held 1024).
- **`rio_dropUnused` is only the marking** from those bits; the cutting and renumbering are gone.
- **Constants and slots as what's written needs:** each proc's record has its head (the frame its
  parameters take, all a body passed over leaves) and what its literals took for a while (`constsOver`,
  `slotsOver`, with room for a fold's words); each constant its maker and whether it was made with the one
  before; and each use of a constant another proc made, and each run found that its maker may not make
  the same way (`rio_surveyConsts`). From them `rio_surveyFinish` counts the constants the written code makes
  (an unreached proc's that a reached one uses, made by that one) and the slots (the unreached bodies'
  left out). What there's no room to note is counted as made: a bound, never short. Maps: 1,845 constants
  written, 1,965 counted (the runs found, and the literals' room on top); the slots 6,452, 6,840 counted.
- **Fixed on the way:** an unreached proc's lines dropped with its code read past the line table when no
  jump was before it (statements.c); a literal fold needs room for its words above what the constants come
  to (`rio_constLiteral`); a host's proc (a builtin's check, a thunk) is compiled whatever's reached, so its
  constants count as made.
- **Measured** (`rinc -m`, step 4 → 5a; free running and the room for code and strings: the instructions'
  capacity, which counts the pool's free middle, and the pool's strings and lines). Free running: the same
  (Maps 3,000, Music 2,332, Paint 5,160, Help 8,480, Edit 11,084). Room, with the name hashes below (1 byte
  a symbol) taken out of it: Maps 167,589 → 167,813 bytes, Music 171,776 → 172,896, Paint 172,659 → 172,291,
  Help 216,820 → 218,148, Edit 202,250 → 203,138.
- **Not the 12 KB hoped for:** "slots 3670 of 7342" compared the slots after frames are shared with the
  table's size before; written code needs about 6,450 before sharing. And the room in step 4's notes
  (181 KB for Maps) counted the pool's free middle twice. The 12 KB is in the slot tables (2.4 bytes a slot
  before sharing): writing each frame at its shared place (step 5 as planned) would make them ~3,700.

### Compile speed (D), as built (2026-12-11)

Profiled on the desktop (a sampling profiler over `rinc -m`, Maps 30 times; its reads of the source taken
out, being rinc's: the desktop opens the file at each read). Pass one, of its time: names looked up and
declared 35%, lexing 20%, packing each proc to count its units 12%, finding constants 7%, emitting code
(instructions, line entries, peepholes, jumps) 1.5%, the rest (parsing and checking) 25%. Pass two alike,
but the packing at the end. So writing no code in pass one would save almost nothing: the front is the cost.

- **Names hashed:** each symbol's name hashed to a byte (`symHashes`, 1 byte a symbol), the lookups reading
  them four at a time (`rio_hashBefore`) and comparing names only where they match.
- **Pass one's units a bound:** each instruction in the short form its operands allow, but jumps and a
  constant's slot wide, with no pcs worked out (`rio_surveyUnits`); 11-13% over the exact count, and only
  for a program that needs its procs packed as they end. The check build checks written ≤ counted.
- **Lexing:** a keyword looked for only among those of its length; a two-character operator only when the
  next character can end one; name characters in one test.
- **One survey, not three:** a survey has no slot map (it never finishes), so its first tables are big
  enough for Maps, Music and Paint at once.
- **Measured** (desktop, median of 25, the source's reading taken out; before → after, ms, pass one + pass
  two): Maps 16.4 + 12.2 → 11.1 + 8.2; Music 14.1 + 10.8 → 9.4 + 7.6; Paint 15.1 + 11.7 → 10.5 + 7.9; Help
  4.9 + 3.6 → 3.7 + 2.7; Edit 7.5 + 5.9 → 5.5 + 4.3 (about a third less). Reading the source, each pass:
  Maps 87 reads, 140 KB (Music 112 KB, Paint 156 KB, Help 65 KB, Edit 110 KB); on the desktop 4-6 ms a pass,
  most of it rinc opening the file each read.
- **Reading on the board** (2026-12-12): a read that gets fewer bytes than asked is the text's end (no more
  reads past it), and the text's length is found only when a table fills. In Rinc (sd.c) a run of blocks is
  one command (CMD18; the card's wait before each command, a third of a millisecond, was most of a block's
  time), and the files a compile reads are kept open (four, FatFs's state for each) as it goes between
  them. Reading during a compile, board, before → after (ms): Music 1015 → 798, Paint 972 → 763, Maps
  1105 → 876, Help 295 → 242, Edit 532 → 419. The rest is the card's wait and its transfer at 21 MHz.
- **Left, a choice:** chaining each name hash's symbols (2 bytes a symbol and 512 for the heads: Maps 2.5 KB
  less room) takes 14% more off (Maps 16.6 ms from 19.3); finding constants (7-10%) by an index would cost
  room too.

### Steps 6 and 8 (native procs), as built (2026-12-12)

- **Never bytecode:** with `rio_jit(vm)` called before compiling (ARM only; Rinc's board in `rinc_start`),
  each native proc's body is held out of the code as it ends (`rio_holdNative`, statements.c): its
  instructions and line entries go to `nativeBodies`, a table the layout carves (`rio_Limits.native`: the
  bodies and the scratch making the biggest's machine code, counted by the survey, both passes alike), and
  the code keeps its entry only, `jit k` and `ret`. Frames are laid out from the held bodies' calls too,
  and their slots renumbered with the rest (`rio_mapOperands`).
- **Made from its own code, at the finish** (`rio_nativeCode`, compile.c; `rio_jitProc`, jit.c): once the
  slots and the code's pcs are final, each body (callees first) becomes Thumb-2 at the end of the block of
  tables, a word for each entry then the code. No unpacked copy of the program, no room taken from what's
  free running but the machine code itself. The code is position-independent (branches and `bl` relative,
  the instructions handed to `rio_jitOp` found by `adr`), so it moves with the block, and an image keeps
  it (version 19: `jitAt`, and `jitStamp`, the build it's for).
- **A compile error when it can't be:** the rules (`rio_nativeWhyNot`, on every machine), then on ARM no room
  for the machine code in the compiler's pool, or the program not fitting running ("out of memory: the
  program needs N bytes more (its native procs' machine code takes M)"), at the proc's line where there is one.
- **Failures:** machine code returns kind << 24 | native proc << 16 | line; the vm reports it in that
  proc's file (its entry's).
- **Host procs and Random:** a host proc's C called directly (it was); a `Random`'s numbers through
  `rio_jitOp` (`rio_Op_rnd`, memory: its state is in mem).
- **Smaller code:** a proc whose frame is past r0's 4 KB reach has r11 at its frame (`ldr rt, [r11, #]`
  instead of `movw` and an indexed load); bounds compared with an immediate when the length's a constant
  that fits; an element at offset 0 of 1, 2, 4 or 8 bytes loaded and stored by register. Paint's five native
  procs: 7.1 KB, which didn't fit (456 bytes short), to 5.2 KB.
- **Measured** (board): Paint compiles with its native procs as machine code, 1,456 bytes free running (it
  was 5,160 with them bytecode: the machine code is bigger than the bytecode it replaces); a whole picture's
  bucket fill, its frame 0.62 s against 1.1 s with them bytecode (the firmware console's `jit off`).
- **Tested** under `qemu-arm` (`rio -j`, ARMv7 and ARMv8, the survey-check and pack-always builds too):
  `tests/*.rio` and the doc examples the same with and without, `tests/jit_procs.rio` (now with a `Random`,
  a host proc and a frame past 1,024 slots), `tests/native_error.rio` (a failure's line through a call),
  images with machine code loaded again.
- **Not:** the desktop can't count machine code, so a program that fits there may not on the board (said by
  the board's compile). A REPL's native procs stay bytecode.

### Step 7, as built (2026-12-11)

- **The check is pass one** (`rio_check`: the survey alone, no records), its first tables as a check's room
  shares them out (`rio_checkLimits`), a table filling read again with each table as the most any read
  used, and a little, the one that filled twice as big: Studio's 73 checks read their sources 133 times,
  the old check 241.
- **A compile's errors are pass one's,** reported as it finds them; a table filling (never after an error)
  reads it again quietly. Pass two finding a table full is the compiler's mistake, said as one.
- **A program too big fails before it's written:** "out of compiler memory: the program needs N bytes
  more".
- **Gone:** the tries (`rio_compileTry`), the measuring check (`rio_measure`, `rio_findUncalled`, the noted
  calls), compiling again without big locals (`dropBig`, `skipBig`), `rio_limitsFor`'s shares for a compile
  and a check (it stays for a REPL and a host's own tables), `retryLimits`, `rio_Table_dropped`.
- **A host's tables** (`rio_compileWith` with a `rio_Limits`): surveyed with them, then compiled with them,
  writing what's reached (or, with no room for the survey's records, everything).
- **The REPL** is as it was: an entry is compiled into tables that last the session, so there's nothing for
  a survey to size, and nothing dropped.
- **Fixed on the way:** a proc type's 16 parameters at most was reported as a table filling (decls.c); a
  window with no room to read through is the room filling, read again with tables that leave room.

## Testing it

- **Differential:** the old compiler and the new on the same corpus (`tests/*.rio`, every doc example,
  Rinc's apps, tests and library, Studio's apps): the same output and the same errors at the same lines;
  the VM-vs-C differential tester and the fuzzers on the new one.
- **Exactness:** each compile checks, in a test build, that pass two used exactly what the survey said
  (each table, each frame, the code within its room), so a counting mistake fails a test, never a user.
- **Room and time, before and after,** on the board: Maps, Music, Paint, Help and Edit, each its free
  room, its instructions' limit and its start (cached and not). Expected: more room for code and
  strings (Paint at 94% of its instructions now), one write instead of one to four compiles.

## Risks

- **The passes disagreeing:** the same front code for both, and the exactness check above.
- **Reading the source twice:** from the card on the board; measured in step 4. If it's slow, the source
  window keeps what it can, or the kept survey skips pass one for an unchanged program.
- **Generic procs:** compiled once for every T now; the survey counts them once, as now.
- **Constant folding and strings:** pass one must count exactly what pass two writes: both fold the same
  way, in the same front.

## What we learned (2026-12-12)

What the work showed, with its numbers, for whoever picks the compiler up next:

- **Room while running was already near exact; room while compiling wasn't.** The finish (constants
  kept only if used, slots packed after them, frames shared, the whole program packed once) left little
  for the passes to win at run time: Maps 772 to 3,000 bytes free, Help and Edit about 600 more, Music
  and Paint the same. The win was while compiling: tables sized from the survey instead of shares
  (Maps' constants and slots had held about 20 KB they never used), and no more tries.
- **Code made only to count is cheap: lookups and lexing aren't.** Pass one's profile (desktop): name
  lookups 35%, lexing 20%, packing each proc to count it 12%, the constant search 7%, parsing and
  checking 25%; writing code 1.5%. So a pass one that emits nothing saves almost nothing; counts may be
  upper bounds (pass two writes into their room, the slack is packed away).
- **Desktop speed isn't board speed.** Pass one and two were cut by about a third on the desktop
  (Maps 16.4 and 12.2 ms to 11.1 and 8.2), and the board's compiles hardly moved. The board's compute
  (Music about 1.9 s against about 17 ms on the desktop) is mostly the compiler's 180 KB of code running
  from flash through the 16 KB XIP cache (Music: 130M fetches, 96.8% hits, about 4M misses); -Os was
  slower, and no SRAM is left to put hot code in. Measure on the board (the firmware's `frame` prints a
  start's phases) before calling anything faster.
- **The board's start, by phase** (Music, about 3.7 s compiling): compute about 1.9 s, reading the
  source about 0.8 s (1.0 s before reading runs of blocks at once: the card waits about 0.33 ms before
  each command), saving the image 0.3 to 0.9 s (the card's speed varies, about 3 times over a day),
  top level 0.1 to 0.2 s. A cached image starts in 0.2 to 0.45 s.
- **Still worth trying, cheapest first:** a symbol table chained by name hash (14% faster on the
  desktop for 2 bytes a symbol and 512 more, about 2.5 KB of Maps' compile room: not taken, as the board
  didn't follow the desktop); keeping the survey for an unchanged program (most of the old hint's
  1.8 s start, without its guesses); the full step 5, each frame written at its shared place (about 12 KB
  more compile room in Maps, but a large rework, and slower to write).
- **Not worth it:** a pass one that writes nothing (1.5% of its time); packing per proc instead of once
  at the end (wide forms for every global: Maps' code 2.1 KB bigger, as much less free); slots named from
  the frame before step 5 needs them (only past 32,640 slots, which nothing comes near).
- **Native code is bigger than its bytecode.** Paint's five native procs take 5,212 bytes of machine code
  (7.1 KB before the JIT's code was tightened), and Paint's free room went from 5,160 to 1,456 bytes; a
  fill runs in 0.63 s instead of 1.1. Only the board can count machine code, so a program can fit on the
  desktop and not on the board.
- **A survey checked against the real compile catches what tests don't:** a survey made off by one
  failed 125 of Rinc's tests, and the check found a frame's sharing known only at the source's end, a
  global's short operand not relocated, and a body skip misreading `xs[end]`.

## Open questions

- The editor's check as pass one: should it also say how much room the program needs (from the
  survey), as the "fits in the app space" line does now?
- Native code's size counted on the desktop too (a Thumb-2 size count, without running it), so a
  program that won't fit the board says so everywhere.
