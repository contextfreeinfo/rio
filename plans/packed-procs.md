# Procs packed as they end

The problem (2026-12-10): a compile holds every instruction at 8 bytes (rio_Instr) until rio_finish
packs them all (rio_pack: about 5.3 bytes on average). Its tables are with them. So a program that runs
in its room can't always compile there: Rinc's Maps on the ui library runs in 256 KB with 8.6 KB free
but needs about 270 KB to compile (16,000 instructions: 128 KB of code while compiling, 85 KB packed).
No extra RAM, no slower compile or run.

The idea: as each proc ends (rio_endProc), its code packed into its run form, moved out of the code
array, the array rewound to its entry (as a dropped proc's already is). The array then only ever holds
the top-level code and the proc being compiled, at 8 bytes; the procs done, at their packed size.
About 2.7 bytes saved an instruction in procs: some 40 KB for Maps.

## What's known when a proc ends, and what isn't

- Known: its own slots relative to its frame (rio_shareFrames moves a frame whole, shared or not, so
  `slot - frameStart` stays); jumps inside it (relative in short forms); constants' numbers (K);
  immediates (I); the procs it calls, if calls name procs by number.
- Not known: where globals end up (the slots that stay are packed after the constants used, counted only
  at the end); where its frame ends up (frames shared by the call graph, and procs called through values
  depend on every proc used as a value, some declared later); where its code ends up (absolute pcs, in
  wide jumps); whether it's dropped (rio_dropUnused, at the end).

So a proc packed early:
- Short S fields only for its own frame's slots (others: the wide form).
- Wide slot operands written absolute (not frame-relative), every one; the end walks the packed code
  (each instruction's length from its first byte: a short op, 4 bytes; else 8, a data word 8 more) and
  makes them frame-relative from the final map (rio_slotOperands says which fields are slots).
- G fields (absolute, from mem's start) renumbered by the same walk; data words' slots too.
- Wide jumps written proc-relative; the walk adds the proc's final pc.
- Calls name the proc by number from the start (expr.c, statements.c: `p->entry` now): rio_procAt goes
  from rio_placeFrames, rio_dropUnused, rio_pack, aot.c.

## Its parts

1. Calls by number at emission (all readers changed). Testable alone, no packing yet.
2. A packed proc's store: at the top of the code array, growing down, the active code growing up to
   meet it (rio_moreCode moves it with the pool). Each: its code, then its lines (packed pc, line).
3. rio_endProc: pack it (rio_pack's rules for one proc, its jump widths settled within it), store it,
   rewind, take its line entries off the table into its store.
4. rio_finish, with packed procs: rio_dropUnused and rio_placeFrames read calls by walking the packed
   code; rio_shareFrames' operand pass walks it too; the top-level code packed as now; the procs put
   after it, in their compile order (the store is newest-first: the whole store reversed, then each proc
   reversed back, in place); entries and ends set; the line table rebuilt in pc order (top-level
   entries, then each proc's); modules' code ranges: a module's top-level range and its procs (the
   runtime proc table, or a per-proc module index, says which file a pc is in for errors).
5. Not for: a REPL (what's typed next may call anything, code kept as it is), a check (no code), the C
   backend (rio_aot reads the compiler's form, in a scratch that stays). They compile as now.

## As built (2026-12-10)

- Only when the code needs it: a compile in mem runs as before, and one that runs out of room is compiled
  again with its procs packed as they end (vm->packProcs). Packed early, a proc's wide forms can't use a
  short form for a global its frame lands next to (known only at the end): Music's code was 3% bigger
  packed (2.5 KB), which it hadn't room for; compiled as before it's as tight as it was. Maps, which
  needed 270 KB to compile, compiles in 256 KB packed (780 bytes free running).
- `rio_PACK_PROCS_ALWAYS` packs from the first try: for testing (Rio's suite and difftest run with it).
- Calls name their proc by number from the start (part 1): rio_procAt is gone.
- The jump around a proc is gone with it (it was just before its entry): an instruction less a proc.
- A proc with no line of its own at its start (a one-line proc, on the line its declaration's jump had)
  gets one, so its errors name its line.
- The record's lines go back onto the table at the end, after the top-level code's; the room the procs
  left is given to the pool first (the store moved down onto the code, the pool's strings down onto it).
- Small procs gain little (a record's header and padding, 8 to 22 bytes): a program of 260 procs of 10
  instructions, about 3 KB; of 120 procs of 30 statements, about a quarter of its room.

## Always, and made short again (2026-12-20)

- Packing only when the room ran short made the code depend on the room: Rinc's Maps compiled packed with
  its library's files from a card (their names a few bytes longer in its tables), and unpacked with them
  built in, 1.7 KB apart, so it fit one way and not the other. A compile in mem now always packs its procs
  as they end; a compile with scratch of its own (a REPL's, a check's, rio_aot's) never does (unless
  `rio_PACK_PROCS_ALWAYS`, for testing). Same program, same code, whatever the room: tests/errors.c compiles
  one in its room and in 1 MB.
- Packed, the code was bigger (a proc's globals, and other frames' slots, in wide forms): Maps no longer
  fit. So once the frames are placed (rio_relocatePacked), each packed proc is made short again
  (rio_tightenPacked): every wide instruction a short form now fits (rio_shortForm, from the final slots),
  its jumps re-aimed, the proc's code moved down in its record. Packed code is now no bigger than unpacked
  (it has no jump around each proc): tests/errors.c compares the two.
- The room's estimate counts the procs' lines once (they're on the table and in their records together
  only at the end, when the code's room is free for them).
- With `rio_COMPILER_ROOM` set (rio.h), the compiler's header takes the same room on every port (a 64-bit
  host's, bigger, in the vm), so a compile's tables and pool fall alike: Rinc sets it for the board, the
  desktop and the web, and checks the desktop against wasm32 (its tests/fitsame.py).

## Tests first

- The fuzzer (tests/fuzz.c) and the differential tests (difftest.py): every program the same output
  either way; run with early packing forced on and off.
- shortforms: each short form still chosen where it fits (in-frame), counts compared.
- Programs at the edges: globals read and written from procs (wide forms), procs used as values and
  callbacks (frames placed late), procs dropped at the end (a host name, a value), runtime errors' lines
  and files in procs of imported and included modules, big values, generics, JIT on the board.
- Room: a program that compiles only with it (Maps), and the measure of what it saves.
