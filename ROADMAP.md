# Rio roadmap

The goal is a Rio 1.0 that's robust, nearly complete, and specified well enough that anyone could
implement it from the [spec](docs/spec/language.md). The language itself isn't meant to change after
1.0: there's no 1.1, so each language item below is decided as now or never. Everything around it
can keep growing: bug fixes, the implementation, tools, hosts and their modules (the `rio` program's
`os` included). Releases may stay 0.x, or a 1.0 beta, until Rio has more users.

This is the list of everything still being considered. Each item says where it stands and which way
it leans. Rio means to stay small, so some of these will end up as no. Ideas already turned down,
with the reasons, are in [REJECTED.md](REJECTED.md).

## Decide first: changes that would break existing source

- **Classes (the user, 2026-12-12; rinc's plans/compatibility.md):** `Box* :: class`, a value type as a
  struct is, its fields private unless marked `*`, made only by its own module (outside: zero values,
  copies, its exported methods). Structs stay data, their fields public. Decided before 1.0.
  Done (2026-12-12): `class` a word only after `::` (ending its line, or before `[T]`); docs/spec/modules.md#classes;
  tests in tests/modules.c (each rule across modules), errors.c, test.rio, complete.c, fmt.c, repl.c.
- **Enums another module can grow (2026-12-12, for the user; done: a switch on one needs an else):** a switch over an enum needs a case for
  each value or an `else`, so a value added to a library's enum (or Rinc's `pc.Button`) breaks every
  program switching over it. Recommended: an enum from another module needs an `else` in a switch (or
  is declared open), so libraries can add values; decided before 1.0 (rinc's plans/compatibility.md).


Each other change here was decided against, keeping Rio as it is: `a[]` for a whole slice,
`a[i..]` the one spelling of an open-ended slice, `end` for the last index (not C#'s `^1`), and
`format` staying, with no formatters. [REJECTED.md](REJECTED.md) has the reasons. A
change that would break existing source goes here first, since programs already written, such as
Rinc's and Studio's apps, would change with it.

## Next
- **Highlighting a word only where it's one (the user, 2026-12-20):** the words Rio reads only in a place
  of their own (`native`, `class`, `static`, `callback`, `host` after `::`; `by` in a `for`; `as` in an
  `import`) colored there and nowhere else, the same everywhere Rio's code is shown: `rio_highlight`
  (fmt.c), so `rio fmt -k`, the REPL and the LSP; the docs' rio-highlight.js (tests/dochighlight.py holds
  it to `rio fmt -k`); Rinc's Edit and console; the VS Code grammar (which colors them anywhere now).
  Elsewhere they stay names, as they are to the compiler.
- **2026-12-11: the spec, thorough, then the compiler's implementation plan** (the user: two passes is how
  the compiler uses its room, not the spec). Started: [conforming implementations](docs/spec/conformance.md)
  (what conforms, the order of evaluation, when a program's checked, every runtime error, what's the same
  everywhere, limits), generics' line in language.md made right; the plan: [plans/two-pass-compiler.md](plans/two-pass-compiler.md).
  Next for the spec: a grammar drawn from the parser (docs/spec/grammar.md), each part tested.
- **Friday 2026-12-11: the compiler redone in two passes** (the user, 2026-12-05). Not for names used
  before they're declared (that works now) but to size everything exactly. Pass one makes no code at
  all: it gathers the declarations and their types, and counts each table's entries, the string pool,
  each proc's frame and the shared frames' layout, which procs are reachable (the rest never compiled)
  and which are native (no bytecode for them). Pass two sizes every table exactly, knows the room the code
  has, and writes it in place: bytecode from one end, native code from the other. It replaces the
  guessing that's there now (tables sized from a share of the room, a measuring check, tries again with
  procs packed, the hint's sizes, relocation after frames are shared): Maps took four tries and left
  about 9 KB of slots unused, and the bugs of 2026-12-05 (a string filling the room not tried again, the
  slots kept at their first guess) came from the guesses. Expected: more room for code and strings, and
  usually a faster compile (two passes always, against one to four now; a small program pays the
  second). The editor's check becomes pass one. First, the spec made thorough enough to say exactly what
  a conforming compiler accepts and does, with tests for each part, so the new compiler is written to it
  rather than to the old one's quirks; then the two compared, side by side, by the differential and
  fuzz tests.
  2026-12-11: the plan's steps 2 and 3 done: the emitter's counting sink and the survey (`rio -survey`,
  `-DRIO_SURVEY_CHECK=ON`), checked against the old compile on rio's, Rinc's and Studio's tests: the same.
  Step 4 done: the layout (tables from the survey, the unreached passed over, the code's room known), the
  hint dropped; Maps 2 KB more free running, Music and Paint 50 KB more room for code and strings compiling.
  With it, to consider (the user, 2026-12-05): native procs calling host procs (core's random numbers,
  maths, Rinc's drawing), so a native loop needn't hand its work back to bytecode for them; the JIT
  calling the host proc's C directly, with its arguments laid out as the VM's.

- **Big values by value: done (2026-12-04, plans/big-values.md).** A value over 16 words is passed and
  returned by value; underneath, by address: the caller passes its own value's address, or a copy's when
  the callee changes its parameter (or takes a reference or view of it), the value is a global or
  reached through a reference or view, or another argument could reach it; a big result is filled in
  where the caller says (a hidden parameter), and `x := f()` takes that room as x. Host procs: struct
  results of any size (no views). The threshold is `rio_BY_ADDRESS_WORDS`, 16: measured at 4, 8 and 16,
  16 was fastest in the VM, and 4 halved the C backend's speed (an address taken keeps slots out of C
  locals and frames from sharing). Left: what the copies cost on the board; a method that doesn't change
  self needn't count as changing a parameter called on (now it does, so its caller copies).
- **Faster starts for big apps: done (2026-12-04)** (the user, 2026-11-30): a compile's hint
  (rio_compileHint, rio_setCompileHint: its tables' sizes and the procs it never called, ~184 bytes the
  host keeps), so the next compile of the program, its cached image gone (a new build, a library
  changed), is one pass, not three. Music on the board: 4.2 s more than its cached image to start, now
  1.8 s. A stale hint costs a try and is found out (a call, a callback or a host name it had dropped).
  Next: the one pass itself (1.8 s for Music: reading its files from the card, the compile's own speed).
- **A table filling hides the real error: done (2026-12-04)**: the measuring check grows its tables as a
  compile does, and an error it finds is reported once, at its line; a full table in a try that's done
  again no longer reports each statement after it (Rinc's Paint against an older library said "too many
  procs" after a long pause, with hundreds of reports).
- **Priorities (2026-11-14), in order** (what's open now; the items below are the history of this list):
  1. **A static (global) lifetime marker** (the user's idea): done (2026-11-14), below; next, using it
     in Cloudlamp's `say`, rinc's Song (one buffer) and tm.Map (arrays of its own, thing names as
     Strings).
  2. The memory spec, then the full spec (Before 1.0), with tests drawn from them; with them, the items
     below still open (rinc's points and sizes, Rio+ scripts, more than one error in the editor).
  3. Maybe, later: a declaration before a condition (Maybe, below); compile-time `when`.
  - Assessed, for later (2026-11-20; the user: written up, not done yet): **code packed while compiling**.
    - Why: while compiling, an instruction takes 8 bytes (rio_Instr); packed (rio_pack, at the end) one
      takes 1.3 units of 4 bytes on average (Maps: 12,663 instructions, 16,655 units), about 5.3 bytes.
      The code is most of the compiler's room (Maps: about 125 KB of 255), so packing each proc as it
      ends would hold about a third more code.
    - What it gains, really: then the app space running binds instead. Maps has about 29 KB free running
      (data 146 KB, its arrays, is most of the 256), about 5,000 instructions more at 5.3 bytes: Maps
      from about 15,900 to about 21,000. Trimming Maps' data frees running room directly, so look there
      first when Maps needs more.
    - Why it can be done (rio_shareFrames, rio_dropUnused, rio_pack read 2026-11-20): what a short form
      depends on stays as it was decided at a proc's end:
      - S (a slot by its frame): frame sharing moves a proc's whole frame as a block (a shared one to
        keep + sharedStart + its offset; one not shared packed down with the slots that stay, its own
        slots contiguous), so offsets within the proc's own frame don't change. Rule needed: S only for
        slots in the proc's own frame [frameStart, frameEnd); any other slot (a global's) takes the wide
        form or G (absolute: remapped in place, as wide operands are now).
      - P (a proc by its index, < 256): dropping unused procs only makes indices smaller, so a short call
        stays short; its index rewritten in place.
      - J (a jump, -128 to 127 units): jumps stay inside their proc, and procs are dropped whole, so a
        distance doesn't change. (Decided at the proc's end, with the same loop as now: a short jump too
        far made wide, until none change.)
      - I and K (immediates, constants): constant indices don't move (starting data aside, kept with the
        constants: check that its K uses stay < 256 after its move).
    - What changes: the code generator emits a proc's instructions at 8 bytes as now, and at its end packs
      them in place to units (its own pc map from rio_pack's first two loops, for that proc alone); the
      code after it goes on from the end of its units. Top-level code (statements outside procs) packs at
      the end, as one more proc. Then each pass that walks vm->code by instruction walks units: dropUnused
      (cuts in units; procDefs' entry and end in units), shareFrames (remapping wide and G operands in
      place; S left alone), the line table (rio_markLine in units), rio_finish's moves (codeSize: units),
      rio_codeFrames (the run form), the image format (already units at the end), and the board's native
      compiler (jit.c: reads the run form, so likely unchanged). rio_pack's own work moves to each proc's end.
    - Tests: every program in tests/ compiled both ways (the image the same, or as fast and as small);
      a proc with a jump just past 127 units; a global next to a frame (S not used for it); procs
      dropped between shorts; Maps' instruction ceiling measured before and after.
    - Size: medium to large (a day or two, with care: the most delicate part of the compiler).
  - Done (2026-11-20): **the tables sized from a check's exact counts**, when one fills: symbols, names,
    types, fields, procs and params as a check counted them (an eighth more); constants and the slots'
    map as they were (a check makes fewer constants; packing uses the slots' map). Maps: about 15,900
    instructions, 397 procs. Guessing stays for when the check can't count (1,300 procs: too many for
    the check's own tables).
  - Begun (2026-11-20): **compiled again when a table fills** (docs/guide/memory.md): the full table
    twice as big, the rest from what they'd used (1.5 times, down to half), a few tries, quiet, then as
    at first if none fit; the slots' map kept (packing the code uses it, an entry an instruction: shrunk,
    every instruction went wide, and Maps no longer fit). Studio's Maps: 397 procs compile (was 300),
    and 240 more lines (instructions about 15,000, was about 14,800). tests/errors.c: 400 procs in 256 KB,
    and an error past them reported once. Rinc: a file read again by a retry takes the reader it had
    (tests/retryfiles). Not converging for a program far past its room (1,300 procs: the guesses go round
    in circles, a try stopped early having used less than it needs). Next: **the tables sized from a
    check's exact counts**: on the first table filling, a check (statement at a time, no code kept: the
    editor's) counts what every table needs, then one compile with just that, the code and strings
    getting the rest. Also seen: what binds Maps now is the code itself (8 bytes an instruction while
    compiling, 4 when packed), more than the tables.
  - Was next, first (the user, 2026-11-15; for when there are credits again, Friday): **the compiler's
    tables share their room**, as code and strings do since 8158967. Today, compiled without
    `rio_Limits`, the tables get a fixed half of the room, each a fixed share of it, and code and strings
    share the other half; so one table fills while another sits nearly empty. Studio's Maps (rinc, 256 KB
    app space): procs 277 of 300 (92%) and instructions 13,758 of 14,868 (92%), while slots are 2,804 of
    16,384 (17%) and names 50%. Recommended: the tables grow as they're needed, from one room the code
    and strings share too, so nothing runs out until all of it has; the usage report (-m) then says how
    much of the whole room is used, and each table's own count. (Rather than rinc setting `rio_Limits`
    to suit its apps: quicker, but retuned as apps change.) Before Maps is trimmed (rinc's ROADMAP, 9).

In this order:

- **Static views:** done (2026-11-14): `static` claims a view lasts the whole program (a literal's, a
  constant's, a global's), on a parameter (`s: static String`, so the proc may keep it), a result (`->
  static String`, so a caller may), a field (`name: static String`, stored only so, so what's read
  lasts) and a method's self (`self: static`, called on globals only, so it may keep views of itself).
  Checked at each call and store against the claim, never against what a body does. Met in Cloudlamp
  (`say` copying a literal into a Blob) and tm.Map (no arrays of its own). A proc with a static
  parameter or self isn't a proc value yet: a proc type would need the claim too (Maybe, if it's met).

- **Host procs' builders and places:** done (2026-11-06): a `Blob[..]` parameter (`B` in a sig), so
  pc's reads add to a builder; `&` for points and sizes as for structs (`&[2]Int`, `&(ii)` in a sig);
  and a host proc's `&` parameter may be optional (left out: address and size 0, nothing written).
- **More than one compile error:** done (2026-11-06) for the command line and `rio lsp`
  (`rio_setErrorFn`: on from the next line at column 1, a failed declaration's "undefined name"s left
  out). Not yet: rinc's editor (one error, from its check), and errors in imported or included files
  (the first stops it).
- **In rinc, points and sizes:** tried (notes/pc-points.md): Rio passes `[2]Int` parameters as words,
  and `pc.rect`, `pset`, `pget` and `print` take them. Left: deciding the names, `Blit`, the pointer,
  and a `Rect` with helpers, then the rest of `pc`.
- **Rio+, scripting with the `rio` program:** in: the `rio` program has module `os` ([the guide's
  page](docs/guide/os.md)), imported by hand, for files, folders, running programs, the environment
  and arguments, text in and out (with a line editor, the REPL's too), and time; riocore, Rio as a
  library, stays without it. Next: more of the repo's scripts in Rio, for dogfooding before the spec is
  finalized (`tests/docs.rio` is the first; `tools/stats.py` and the other test runners after), and
  what they turn up. Later in `os`: serial ports (open, read with a timeout, write, close: its first
  handles, over Windows' COM ports and POSIX termios), so rinc's tools (`send.py`, `install.py`) can
  be Rio too. Found so far:
  - **Text:** no `+` for strings, so a path is built in a `Blob` builder, a few lines each time: worth
    a helper (in `os`, or for builders), or not.
  - **Views of builders:** a `String` a proc returns from a builder it keeps shows what the builder
    has when it's read, so two from the same builder in one call alias (the guide's os page says so).
  - **Views from parameters:** a proc can't keep a view it was given past the call, so it copies into
    a builder of its own (safe, and it said so clearly).
  - **No recursion:** walking folders takes a stack of paths, by hand.
  - **Big local arrays of views:** an array of over 16 words holding strings (`[20]String`, an
    argument list) must be global, so a proc building one keeps it outside itself.
  - **Declared before used:** a proc called before its declaration, further down the file, is an
    error, which comes up often in a script of many procs. Decided (2026-11-02): it stays. Compiling
    stays one pass (another, to collect procs first, would cost time, and on a board another read of
    the card), it keeps recursion out but through callbacks (whose check needs no such pass), and it
    makes an editor's check at the cursor's line see what the language does.
  - **Joining strings:** decided (2026-11-02): no `+` on strings (no hidden memory); builders stay how
    text is made, `_ =` and all (so a push that didn't fit is never forgotten), with no join shorthand
    for now. `+` for constants is a maybe (below).
- **Then the memory spec and the full spec** (Before 1.0, below), with tests drawn from them.

- **From working through Gem Hunt (the user, 2026-12-12):** an enum value as an array index without
  `.toInt()` (`level.layers[Layer.maze]`); `pi` and `tau` as constants; looping over an array's elements
  by reference (`for &s in sparks`, say) instead of `&sparks[i]`.
  Done (2026-12-12): an enum indexes an array, slice, builder, `String` or `Blob` as its number (slice
  bounds stay `Int`s); `for s in sparks` already gave each element itself (`s.life -= 1` changes
  `sparks`, nothing copied), now said with an example in statements.md, and `for &s` is an error saying
  so. `pi` and `tau` wait on the spelling (`pi`/`tau` as `nan` and `inf` are, or `PI`/`TAU` as `::`
  constants are): either is two built-in constants, as `true` and `false` are (src/compile.c), a line of
  the spec and a test, under 50 bytes of code.

- Done (2026-12-19): **`dbg`**, logging an expression with its text, as Rust's `dbg!`: `dbg(x + 1)` logs
  `x + 1 = 5` and is the value, so it drops into an expression; its text from the source (read again when
  the window's moved on); inside a `log`, an error (log writes as it goes). And bitfields' bits in square
  brackets, `Int[4]`, `Bool[1]`, `E[2]`, as every other type's size (`Int(4)`: an error saying so).

## Leaning yes

- **Switch procs on unions (the user, 2026-12-12; later):** `Shape.area* :: switch proc() -> Float` makes
  the union's method a switch on its member's type, calling each member's `area` with the same arguments
  (each member must have one, of that signature; `nil`, if the union has it, needs a case of its own or is an
  error). Today it's written out (`switch self`, a case each, `self` narrowed in each). In its own module only,
  as a union's methods are.

- **Enums to Int where an Int is wanted** (the user, 2026-11-21): an enum value assigned to an `Int`
  (a variable, a field, an element) or passed or returned as one, without `.toInt()`, as a host proc's
  sig already lets an enum stand for an `Int`. Safe that way round (every enum value is an Int); Int to
  enum stays `E.fromInt`, checked. Recommended: only where the type wanted is `Int` already; not in
  operators (`dir == 2`, `dir + 1` stay errors, the bugs they'd hide), not in inference (`x := dir` is a
  `Dir`), and not inside arrays or maybes (`[]Dir` isn't a `[]Int`: a write through it could make a
  value that's no Dir). Decided (the user, 2026-11-21): as recommended. Studio's snippets then give enums
  instead of constants.
  Done (2026-11-21): rio_coerce gives an enum's value as its number where an Int goes; comparing one
  with a maybe's Int still an error; tests (test.rio, errors.c) failing without it; docs/spec/types.md.
  Changed (the user, 2026-12-23: "all enum -> int implicit, but not the other way"; for command enums in
  place of constants, `pc.COMMAND + Cmd.save` in a command list without `.toInt()`): in operators too.
  An enum is its Int with an Int (`d + 1`, `d == 2`, `n += d`, a `?Int`'s `m == d`), in arithmetic and
  order with another enum (`Dir.north < Dir.south`), and as `-d` and `~d`; an Int is still never an enum
  (`d: Dir = 1`, `d += 1` errors), and two different enums never mix, with any operator (`Dir.east <
  Tile.wall`, `Dir.east + Tile.wall`, `==`: errors; the user, 2026-12-23). Done: rio_binaryOp
  and rio_unaryOp (operators.c); docs/spec/expressions.md's examples; errors.c's Int-to-enum cases.

- **Smaller instructions** (2026-11-09): 8 bytes each now (Rinc's Cloudlamp: 4,845 of them, 38.8 KB of
  code, most of it maps's). A denser encoding (4 bytes for the common ones, a wider form for the
  rest) would fit about twice the code in the same space, if it doesn't slow the VM much: measured
  first on the Fruit Jam, against today's dispatch. Rinc keeps its limits small on purpose: this is
  for doing more within them. The plan, with what today's code measures: plans/smaller-instructions.md.
  Under way (2026-11-13): 4-byte short forms in (24% smaller code; bytecode alone up to 18% slower on
  the Fruit Jam, accepted for the size, since apps there run hot code natively); then constants and
  globals reached short (2.3a: 35% smaller, a little faster than 2.2). Left: a constant as the second
  operand (about 2.5% more), if wanted.
- **What the JIT compiled, in the `-m` report** (rinc's, and rio's): each loop and proc that became
  native code, its size, and for those that didn't, why (an op it can't compile, a call that isn't
  native, the room run out). Now nothing says, and in a big app the loop that matters may be the one
  left out: the JIT takes what qualifies in code order until the room is gone.
- **Host procs returning views:** a host proc's struct result holding a view (`pc.imageRead` giving a
  `pc.Image`), counted as viewing what went in, as a Rio proc's is. Until then a Rio proc wraps the host
  one (pc.rio's `imageRead` around `imageLoad`); for `rio -H`, a call to a host proc the host doesn't
  have yet compiles (checked, never run).
- **Generic procs, the rest:** reference-only generics are done (see Done recently): a T is reached
  only through `&T` and `[]T`, like C's `void*` with its size, but typed. Left, if wanted:
  - **Generic host procs:** a host module declaring `sortBy* :: host proc[T](xs: []T, less: proc(a, b:
    &T) -> Bool)`, implemented in C. The C function gets each T's hidden word (its size, and the
    descriptor once there is one) after the other arguments, and calls proc values through
    `rio_callValue`. The view flag can't see into C, so a host proc must say if it stores Ts it's given
    (or the rule is that it never keeps them past the call, as with views now). Waits on two things:
    host parameters that are slices or `&T` of any type (today only `String`, `Blob`, structs and
    `&Int`/`&Float`/`&struct`), and host procs calling back (below), without which a host generic proc
    can only work on bytes (reverse, fill, rotate, hash), not sort or find.
  - **The descriptor:** each call already passes the address of (T's size, its descriptor), with the
    descriptor 0 for now. Comparing, hashing and printing come in as procs instead, so nothing needs
    it yet; it's kept for reflection (see Maybe).
  - **Where to stop:** no T by value and no constraints (no traits): anything type-specific comes in
    as a proc. `log`, `print`, `format`, `pack`, `sizeOf` and the enum builtins stay comments in
    `core.rio`, since declaring them would need constraints.
  - **Sort and find in Rio:** a small library of them, now that they can be written. Not yet.
  - **No constraints, ever:** decided. Type-specific behavior comes in as procs.
- **Faster compiling and checking:** an editor checks code as it's edited (rinc's, `rio lsp`), so
  compile time matters now: 4 ms for ~2,600 lines on a desktop, but ~600 ms of compiling on the RP2350
  (profiled on the board: bench/compile-profile.md). Of a 763 ms check: the lexer ~150 ms of its own
  (~250 cycles a byte), reading the card 150 ms, lookups only 55 ms, and half in the rest of the
  compiler, not yet split. Not started; 10x is a stretch, maybe 2-4x. In order:
  - The lexer: keywords by a switch on length and first letter rather than comparing every one (with
    `strlen`), the operator tables likewise, and (on the board) its hot loop in SRAM.
  - A finer profile of the rest (statements, expressions, declarations, the operator stack).
  - Name lookup by hash: `rio_lookup`, `rio_lookupExport` and `rio_lookupMethod` scan every symbol,
    newest first, for each name read; but they're only 7%.
  - A check that makes no code: `rio_check` still generates code (a statement at a time); with
    emitting stubbed (jump lists and patches need care) it could skip much of codegen.
  - A module's tables kept between compiles, copied in rather than compiled again (an auto-import
    like pc first, then any module whose source hasn't changed). With it, its code kept too, outside
    the program's memory: a second, read-only code segment calls can reach, so a host can keep a
    library's compiled code in flash (rinc's roadmap: libraries in its firmware).
- **Steadier bench times:** VM times move by 10% or more between rows from one machine, though each is
  already the best of 3 runs. `tools/stats.py` could take more (`--runs N`, for `--backfill` too), and
  backfilling a commit again could add samples to its row rather than a second row, so a jump in the
  chart is a real one.

## Maybe

- **A declaration before a condition** (the user, 2026-11-14), as Go's `if a := b(); a.ready`: a value
  fetched, then something about it tested, the name kept to the statement; for `switch` and loops too
  (`for line := next(); line.len() > 0`?). Not Go's spelling: `;` already parts statements on a line.
  Done meanwhile: `if name := value` and `case name := value` (a maybe's value, or a Bool), as `switch
  name := value` was.

- **Done (2026-12-05): `native proc`.** `name :: native proc` must be native code: checked as it
  compiles, on every machine (its reason and line if it can't be: docs/guide/native.md); memory reads
  and writes allowed; the JIT compiles them first, and runs out of room for one as an error. Left: a
  native loop (a loop marked so, in a proc that isn't), and the `-m` report below.
- **Done (2026-12-05): only native procs native.** The JIT compiles what's declared `native proc` and
  nothing else (it took every loop and proc that qualified before): code that was native by coincidence
  could get slower as code was added, and nothing said so (the user).
- **Done (2026-12-05): Random, built in.** A struct of four Ints (xoshiro128** 1.1's state, seeded
  through SplitMix32; Random{} is Random.seeded(0)) and its methods (next, within(range), float, chance,
  normal, weighted, shuffle, mix; Random.seeded), each one instruction, rnd, its work in random.h (one
  copy: the VM compiles it, the C backend writes its text). tests/random.rio, in the VM and as C: the
  reference code's first numbers, each method's. docs/spec/builtins.md#random. Next: the JIT doing rnd
  too (as it does m1 and m2, calling C), so native procs can draw numbers; the differential test's
  programs using Random.
- **Done (2026-12-05): finishing out of room, tried again; shrunk before packed.** A compile whose
  finishing step ran short of room (its line table and exports into the pool) wasn't tried again, as a
  room filling while compiling is: now it is, its use noted for the next try. And a room filling is
  first tried again with the tables as that try used them (the measuring check's slots were three times
  what Music used: about 15 KB the code and strings could have), and only then with procs packed as they
  end (which needs more slots: tried first, it ran Music out of memory). Shown by Studio's Music, Recent
  and Snippet tests (failing before, passing after); a Rio test of its own to come with the Friday
  compiler, which replaces this sizing.
- **Done (2026-12-05): native procs' errors say what.** "this can't be native code" now says what it is,
  at its line (a whole array or struct copied or made at once, math on whole arrays, strings, a list
  grown, a Blob packed, a proc value called, an enum named, an assert, a host proc), and what to do
  instead where there's a way (a value at a time); tests/errors.c. Whole values since (2026-12-28, below):
  no way around needed.
- **Done (2026-12-21): small whole values in native procs.** A vector or struct made, passed (to a host
  proc too: `pc.rect({x, y}, size, 3)`, `pc.blit(img, at, {from = ..., size = ...})`), returned or kept is
  rio_Op_movn, now Thumb-2 (a word at a time, ordered for overlap); before, native code could only draw
  with `cls`. Big ones (copied in memory) still error. rio_jitPlan (the desktop's count of what the board
  runs natively) took a call's operand as an entry, not a proc's index, so a native proc calling another
  was counted as bytecode; fixed. tests/jit_procs.rio (made, passed, returned, kept, swapped), errors.c;
  checked on the Fruit Jam.
- **Done (2026-12-28): whole values in memory in native procs, past the 16-word line too.** A big struct
  or array (over 16 words) passed, returned, kept or copied (rio_Op_copy), cleared (zero) or its elements
  swapped (idxv, swapv), a small whole array stored into memory or read from it (`spots[i] = {x, y}`:
  copy), and whole arrays' math past 4 numbers (vadd and the rest, `a + b`, `a *= 2.0`) are native code:
  each calls into C (rio_jitOp, as the other math does), which does what the vm does (memmove, the same
  element loop); a division by zero or an index out of bounds there comes back as a failure, reported at
  its line as bytecode's is. Inline Thumb-2 instead was weighed: as big per use (about 40 bytes) and slower
  than memmove past a few words. Whole arrays' math is one C proc now, the vm's and native code's
  (rio_elementwise, out of the interpreter's loop): the loop the board keeps in RAM 1,160 bytes smaller,
  vm.c's flash no bigger; the vm's `c := a + b` on [8]Int about a third slower (a call), which is rare
  (4 numbers or fewer are an instruction each).
  tests/jit_procs.rio (big structs passed, returned, kept, cleared; pairs stored and loaded; whole Int and
  Float arrays' math; big elements swapped), tests/jit_whole_fail.rio (a division by zero, and with
  -D SWAP=true an index out of bounds, at their lines, -j or not), errors.c (the copy that errored now
  compiles and runs, with two more); checked under qemu (ARMv8, zig cc), not yet on the Fruit Jam.
- **`native proc` on other machines** (the user, 2026-12-05): native code for ARM64, x64 and WebAssembly
  too, as Thumb-2 has it now. Where a JIT can't run (iOS's apps), the C backend's ahead-of-time code
  instead. Until then a native proc is bytecode there, as it is on the desktop.
- **`native` as a name** (the user, 2026-12-05): `native :: 4` and `a :: native + 1` work (it's a word only
  before `proc`, after `::`); worth a look whether a constant or proc called native reads badly, and
  whether any other spelling of a declaration could collide.
- **Considered, no: a whole program compiled to Thumb-2** (the user, 2026-12-05). Faster, but native code
  is about 4.3 times its bytecode's size, so an app's 256 KB would hold far less of it; native procs
  for the hot code, bytecode for the rest, keep both.
- **Modules loaded while running** (the user, 2026-12-05): a big game keeping some of its logic on disk
  and swapping it in, a level's at a time, as it can its data. A module compiled apart (its own image),
  loaded into a room the program sets aside, its exported procs called through a table (as proc values
  are), and unloaded for the next; its calls back into the program only to callbacks. Today a game can
  write its own small interpreter for that; this would be Rio's own.
- **Asking for native code** (being considered, 2026-11-13): a marker on a loop or proc that must be
  compiled to native code: it's compiled first, ahead of the rest, and if it can't be (an op the JIT
  doesn't do, a call that isn't native), compiling the app says why, on the desktop too (the check is
  the same everywhere; only the board's JIT knows the exact size, so running out of room might be an
  error when the app loads). The `-m` report (Leaning yes) comes first.
- **`+` for constant strings:** `ROOT :: "/rinc/" + "apps"`, joined while compiling: no storage
  question, as both sides are constants. Only for constants (decided: no `+` on other strings).
- **Void as a unit type:** a zero-sized value, so `proc() -> Void` is a proc with no result and a
  branch with no value a `Void` (as JavaScript's `undefined` or Python's `None`). `Bool` stays the
  name for a `?Void`, being friendlier. Generics don't need it: an empty struct already is a zero-size
  type, so a set can be a `Table[K, Empty]`.
- **`??T`, leaning no:** a program writing the inner nil, with `is` and printing telling the two apart.
  Generics never make one (a generic body never holds a T, so never a `?T`), and an empty struct names
  a second nothing in a union when one's wanted.
- **Reflection, through generics:** not now, but designed so generic procs leave room for it. A generic
  proc's hidden descriptor is all reflection needs, so it works on any value at any call, locals
  included, with no stored `Any`: the caller knows the type, as with any generic call.
  - **No recursion:** Rio has none, so a nested value isn't walked by a proc calling itself. A builtin
    `for` walks it instead, a leaf at a time, depth first: `for leaf in leaves(x)`, each leaf a
    builtin union of what can be one (`Int`, `Float`, `Bool`, `String`, an enum as its number and
    name, `nil` for an empty union), with its field's name and depth.
  - **What it would give:** printing and text serialization written in Rio (a writer of JSON, say),
    equality and hashing of whole values, and reading values back from text, field by field.
  - **Writing back** through `&x`, only leaf by leaf, from a leaf of the same kind: a view only from a
    view, an enum checked as `E.fromInt` is, so bytes never become an address.
  - **Costs:** descriptors kept for every type passed as a T, field names too (bytes in the image); a
    slower walk than code written for one type; and a reflection API frozen in the 1.0 spec, which
    every implementation must build. So it waits for a real use, such as a serializer, and builtins
    on descriptors (printing, `==`, pack, hashing) may cover most of what it would.
- **A very limited lifetime marker on `&` parameters:** one marker, nothing more, saying a `&T`
  parameter may point at the caller's locals, so views read through it count as borrowed. Unmarked
  `&T` keeps today's meaning (views read through it are global), so nothing breaks. It would let `&`
  reach locals holding views (Strings, slices, builder views, structs) without changing every `&T`.
  A method's `self` would need the same choice.
- **Layout checks for packed data:** `layoutOf(T)`, a constant hash of a struct's layout (each field's
  name and what it is, as host procs' sigs give it), to keep in a file's header, so reading records
  saved by another version of a program is an error, not misread fields. `sizeOf(T)` in the header
  covers only a change of size.
- **Compile-time `when`:** today, `if CONST` still type-checks a body it never runs. Only if
  differences between hosts need it.
- **Host procs and callbacks, two marks, each on its minority (leaning yes now, for rinc):** (a) host
  procs that call back into Rio (a sort with a comparison, a walk over a tree), marked as such: a call to
  one counts as calling through a proc value (so recursion stays impossible) and takes only callback
  procs; and (b) host procs that mustn't run from inside a callback (rinc's launch, rioEval, anything
  that starts the vm over), marked `not callback`, as most are safe there. The vm side (a host proc
  running Rio mid-call: frames, shared memory) wants a design note before code.
- **Host procs calling back into Rio while they run, leaning no:** a sort with a comparison, a parser
  handing back each element, a physics step calling back on each collision. Leaning no, since Rio's
  own idioms cover most of it: pull (a `next()` struct, or `for p.next(&ev)`), batch (the host fills a
  slice the caller gives, and Rio loops over it), and generic Rio code (sort and find with a
  comparator); and the host already calls Rio at the top level (`update*`, `draw*`). `riosys` is the
  test: if wrapping a real C API needs callbacks, decide again before the spec is final. Today a host proc is a leaf: it can't
  call into the program while it runs. What allowing it would take:
  - **No recursion still:** a host proc marked as calling back counts as calling through a proc value
    for its callers, so they can't be proc values, and no callback can come back around to them (each
    proc's one frame stays safe), by the rule proc values already follow.
  - **The VM entered again** from inside a host proc, nested on the C stack (a cap on how deep, for
    boards with a small stack), with a runtime error in a callback coming back out through the host,
    and the JIT's loops and the C output handling it too.
  - **What it's worth:** mock up the parser and physics cases first, against what already works for
    them: results as data (an array of events), iterator structs, sort in Rio once generics come, and
    proc values the host keeps and calls between runs (`rio_callValue`).

## Before 1.0

- **Compiler tables that share room:** the tables are fixed shares of the compiler's room, so a
  program unlike the guess runs out of one with room left in others (Rinc's console ran out of params
  with most of everything else free). Pairs of tables growing toward each other in one region (params
  up and fields down, types up and procs down) would split their room as each program needs, with no
  moving and nothing pointing into a moved table. Limits in the memory spec would then be pairs' counts.
- **Memory spec:** what a program can see of memory, so that two implementations agree. Cached images
  needn't be portable between implementations. Source is the portable form.
- **The full spec:** every rule written as an example that the tests run.
- **Audits and cleanup:** every compile error reachable and tested.
- **Keywords:** a last pass makes as many keywords contextual as can be, without hurting error
  messages or highlighting. Declaration words, which only follow `::` (`struct`, `enum`, `union`), are
  the easy ones. Control words at the start of a statement (`if`, `for`, `return`) are riskier, since
  `return (x)` and a call `return(x)` would look alike.
- **`rio fmt`:** one standard look for Rio source, before 1.0, so code (rinc's included) settles into it
  while the language does. Its layout is part of 1.0 too: code `rio fmt` laid out stays as it is under
  later versions, so it never shifts code that was already in the standard form. Open before then:
  - **Making alignment:** today it keeps `::`, `:=` and `=` lined up where they already are (and
    comments' columns), but never lines them up itself. Decide whether it should.
- **Tooling, soon:** before too many weeks:
  - **A language server,** and an extension for VS Code (and Codium) that uses it: in, basic (`rio lsp`
    in src/main.c; editors/vscode, platform packages with rio in them from CI's release job). It has
    errors as you type, completion, hover (with a declaration's comments), go to definition (into
    other files, parts, auto-imports and `os`), an outline and formatting; `rio.json` names a project's
    auto-imports (rinc's `pc`), whose host procs check as the host's would. Next:
    - **Tests, all of it:** a `tests/lsp.py` that ctest runs (as tests/terminal.py), speaking the
      protocol to `rio lsp`: diagnostics (an error's range, one in another file, in a part), completion
      (members, `Type.`, `module.`, words by place, a part's names), hover and definition (fields,
      methods, locals, a name on its own declaration's line, into a part, into `pc` through `rio.json`,
      into `os`, a module), the outline, formatting, and a stress run of edits and requests that
      the server survives; and for the extension, its JSON files valid and its package building.
    - References and renames (a check that reports every use of a name), signature help, and a
      `rio.json` setting for a part whose including file is further up than its folder's parent.
  - **A web playground:** riocore in the browser (the core alone: no `os`).
  - **Signed releases:** macOS (notarized, so Gatekeeper lets it run) and Windows (so SmartScreen
    doesn't warn) binaries signed in CI: which certificates, what they cost, and how the keys stay safe.
  - **The REPL as the place to start:** colors and completion are in, made to serve the language
    server too. `rio_highlight` (riocore, beside `rio_format`) gives each token's kind; the REPL's
    line editor colors with it, and the language server's semantic tokens will come from it (its
    kinds are keyword, type, function, number, string, comment, operator); VS Code's colors before
    the server starts come from a TextMate grammar with the same kinds, which the extension ships.
    `rio_complete` (riocore, src/complete.c) gives the names that fit at a cursor, from a compiler's
    tables (the REPL session's, or a document compiled in scratch) and the text: members after `x.`,
    `Type.` and `module.`, Rio's words by context, names the text declares that aren't compiled yet;
    each with an LSP-shaped kind and a type or signature. The REPL's Tab uses it; the language server's
    completions will. The REPL indents as lines are typed too (`rio_replIndent`, `rio_replOutdent`),
    pastes kept as they are. Next: exact completion in rinc's editor and console. Open in completion:
    a generic's `T` shows as `?`, and the text's own names (not compiled yet) have no types unless written `x: T` or `x := T{...}`.
- **Better printing of everything:** every value should print, and print usefully, in `log`,
  `print` and `format` alike. Known gaps:
  - **Procs:** a proc's name as an argument, `log(f)`, is "not a value", though
    `g: proc(x: Int) -> Int = f` works. A proc value prints only `proc`, not which proc; its name would
    mean keeping proc names in images, as enum names are kept.
  - **Floats:** printed to about 7 significant digits, so `1.0 / 3.0` prints `0.333333` and doesn't read
    back as the same Float. The shortest digits that read back exactly would print `0.33333334`.
  - **Types:** `log(Int)` is "not a value". A type's name could print, which would help in generic
    procs if they come.

## Done recently

- **Images with bytecode native procs load where they're only measured** (2026-12-22): an image made where
  native procs stay bytecode (a desktop's), loaded where rio_jitMeasure had set vm->native (a web player,
  a desktop: measuring for the board's fit), was refused as if it were the board ("its native procs are
  bytecode, made where there's no machine code"): Rinc's web demos with a native proc (Shapes, Fly) didn't
  start. Measuring runs bytecode, so it loads; an image with machine code there is told this vm runs none.
  tests/image.c's case.

- **Dropped procs' big locals given back** (2026-11-28): a proc nothing calls is dropped, code and all, but
  its big locals (over 16 words, stored apart) had kept their room. Now a program whose dropped procs had
  any is compiled again with none for them (vm->dropBig, by proc), so a library's procs a program doesn't
  use cost it nothing (rinc's console importing appfiles: 2.5 KB back). Not for a source in mem itself;
  and a program that doesn't fit only because of them still doesn't (the first compile fails before it
  knows what's unused). tests/errors.c.

- **`if name := value`** (2026-11-14): `if` and `case` declare a name for their branch alone and test it
  (a maybe: there, and its value inside; a Bool: its truth), as `switch name := value` already did
  (docs/spec/statements.md#if; tests/test.rio).

- **No slot map where nothing finishes** (2026-11-14): a REPL and a check never finish a program, so
  the slot map (2 bytes a slot, for sharing frames, packing and dropping unused procs) isn't carved
  for them: its room goes to the string pool. Rinc's console session: 6.2 KB of pool to 17.5 KB at the
  same size; Rinc now sizes that session's tables itself (more fields, types and params, for pc) and
  hands it 40 KB, not 44.

- **Unused procs dropped** (2026-11-13): as compiling finishes, procs nothing can call (from top-level
  code, the host's names, proc values and callbacks) lose their code and frames; `-m` says how many
  (docs/spec/host.md#unused-procs; tests/unused). A library's whole surface costs an app only what it
  calls: Rinc's Cloudlamp, 37.4 KB of code to 23.1 KB (59 procs, 2,929 instructions), 16.3 KB more
  free; Maps 5.2 KB more, Music 3.6, Sound 2.9, Paint 0.9. Still kept: globals and constants only the
  dropped code used, and dropped procs' big locals. The compiler's instruction table still holds them
  all while compiling (Maps' limit, 93% full, is unchanged).

- **`==` on arrays, structs and unions:** whole values, each part as its own `==` (a String by its text,
  a Float as a number), a union by its tag first and then its value as that type. Only what's made of
  numbers, Bools, enums, Strings, Blobs and arrays, structs, unions and maybes of those compares, so
  `==` never follows a view past a String's bytes. What equal bytes settle (no Floats, Strings, unions
  or bitfields) is one `seq` over both. Structs and arrays don't order.

- **More literals typed by their values:** a `{a, b}` where no struct, array or slice is expected is
  `[_]{a, b}` (`{p.y, p.x} * 2`, `x := {1, 2}`); field names still need a struct. And `[N]{a, b}`: N
  long, typed by its first value, zeros after. `[_]T{...}` stays, for a type with the length from the
  values.

- **Compiling in a nearly full memory:** with the compiler in the program's memory (as Rinc compiles)
  and big globals filling most of it, moving the code into place could land on the compiler's own
  state and crash; now the moves go in a safe order, or it's "out of memory". And the compiler's
  parameter table has an entry per symbol, not half (host procs take many: Rinc's `pc` has more
  parameters than symbols), so small sessions, such as Rinc's console, have room for procs.

- **Points and sizes for host procs:** an `[N]Int` or `[N]Float` parameter or result goes to the host
  as its words, one after another (a result: `">ii"`) (`rect(pos, size: [2]Int, c)` is the host's `"iiiii"`), so a host's C
  needs no change. Tried in rinc: `pc.rect`, `pset`, `pget` and `print` take `[2]Int`, with the same
  speed per call (notes/pc-points.md).

- **Callback procs:** only a proc declared `callback` (`name :: callback proc(...)`, `T.name :: static
  callback proc(...)`) can be a proc value, and its own body is checked as one: it can't call through
  proc values, or call procs that do. So changing a proc's body never changes what can be a value
  elsewhere. Host procs are values as before. Rinc and Studio needed no change (they pass host procs).

- **Static host procs:** `Pos.at* :: static host proc(x, y: Int) -> Pos` in a host module, called
  `pc.Pos.at(3, 4)` (and a proc value, as host procs are). The host registers it as `Type_name`
  (`pc.Pos_at`), so the X macro `rio -H` writes (`X(Pos_at, ...)`, `pc_Pos_at_SIG`) needs no change.
  Inside, it's declared as `Pos.at`, a name no source can write. Host methods with `self` only if wanted.

- **`_` for what's left out:** `_` is never a name. `_ = f()` drops a value on purpose, and a value
  left unused by a statement is an error (the REPL still prints one); `for _ in 0..<n` and `for _, i in
  xs` have no variable; `[_]T{...}` is sized by its values, as before. Rinc's apps and docs got `_ =`
  where they dropped results (91 places); Studio needed none.

- **Ordering Strings:** `<`, `<=`, `>` and `>=` on Strings and Blobs, byte by byte, a prefix first
  (`scmp`; images are version 15). UTF-8's bytes order as its code points do, so that's code point
  order too, with nothing decoded.

- **Comparing maybes with `==`:** `x == nil` and `x != nil` test a union or maybe for nil, narrowing
  as `is` did (`if x != nil` makes x its value; `if x == nil do return` makes it its value after).
  `x == 4` compares a maybe's value, false when nil, and two maybes are equal when both are nil or
  both hold equal values. `is` is only for types now: `x is nil` is an error saying to write `x ==
  nil`.

- **`[..]T` in generic code:** builder views of T as parameters, variables and generic struct fields.
  `xs.push(x)` copies from a place and `xs.pop()` gives a place to copy from (and `&xs.pop()` is now an
  error everywhere, since the next push reuses its slot). The builder instructions take T's size from a
  slot named in their data word, so there are no new instructions. The spec lists the ideas generics
  follow, to check new work against.
- **More on generics:** `for x in xs` and slicing over a `[]T` (T's size from its slot, with no new
  instructions); `core.rio`'s list builtins declared for real (`([..]T).push* :: host proc[T](value:
  T) -> Bool`), each checked with T standing for a type of its own; and generic struct literals typed
  by their fields (`Table{keys = ks[], ...}` is a `Table[Int, Point]`). The ways a generic body could
  let a view outlive what it views were audited and each is refused, with error rows for them.
- **Generic methods:** `Table.put :: proc[K, V](key: &K, value: &V)`, the struct's Ts first, then any
  more; static ones (`Table.make(...)`, or `Table[Int, Point].make(...)`); and generic methods on any type.
  `tests/map.rio`'s table reads `pointTable.put(&key, &p)`.
- **Generic types:** proc types, `Less :: (proc[T](a, b: &T) -> Bool)`, and structs, `Table :: struct[K,
  V]`, filled in where they're named (`Less[Point]`, `Table[Int, Point]`, or with a generic proc's Ts).
  A T goes in a field only in a `[]T` or a proc type, so a generic struct has one layout for every T,
  and a call finds T through one (`put(&m, &k, &v)` from `m: &Table[K, V]`). Only the compiler knows
  them: no VM change. The host doesn't find generic procs, even marked `*`.

- **Generic procs, reference-only:** `sortBy :: proc[T](xs: []T, less: proc(a, b: &T) -> Bool)`, each
  T found from the arguments at every call (no `sortBy[Int](...)`, which would read like indexing).
  One compiled copy for every T: a call passes, as a hidden argument, the address of the constant
  (T's size, descriptor), and instructions take a size from a slot (`idxv`, `copyv`, `swapv`; images
  are version 14). A T is only reached through `&T` and `[]T`, never held, so every slot's size is
  fixed: it's copied from place to place, swapped, and passed on, and comparing comes in as a proc. A
  proc that copies a T into memory it was given can't take a T holding views (it could keep a borrowed
  view). With it: `xs.swap(i, j)` on arrays, slices and builders, and `&T` parameters in proc types.
  `tests/map.rio`'s second map is generic procs over arrays the caller keeps.

- **Literals sized and typed by their values:** `[_]T{...}` takes its size from its values, `[_]{...}`
  its element type from the first too, and slice literals, `[]T{...}`, `[]{...}`, and `{...}` where a
  slice goes, view an array kept as a hidden variable's would be (a top-level one's starting data, or
  a proc's own memory). The literal grows a value at a time, so nothing reads ahead.

- **Literals of constants built while compiling:** a literal whose values are all constants (a table
  of Ints or Strings, nested arrays, structs) is run as it's compiled, its code dropped, and its words
  kept with the constants: one instruction copies them in where it goes. A top-level variable from one
  starts as those words, kept with the constants in memory and images, so nothing runs to set it. A
  64-Int table at the top level costs 284 bytes over an empty program, not 1,316. Seven of rinc's and
  studio's apps, unchanged, take 10.6 KB less RAM (colors 4.6 KB, sound 2.6 KB, themes 1.7 KB), once
  rinc moves to this Rio.

- **Returning values holding views:** a struct with a `String` field, a `?String`, an array or union
  of views, returned as a `String` is, so an iterator's `next` can give text. Holding a view of the
  proc's own memory is an error, and the caller's copy counts as viewing what went in. `self` or a `&`
  argument counts as its own memory only when there's an array or builder in it to view (a struct of
  views and numbers is what it holds). Returning a parameter's view from inside a loop works now too.

- **Stats as charts:** `bench/stats.svg`, drawn from `bench/stats.csv` by `tools/stats.py` (`--record`
  redraws it; CI fails when it's stale), shown in the README. Earlier commits backfilled with
  `--backfill`, each built and measured in a worktree. A row from another machine shows hollow.

- **Static procs on types:** `Rect.of :: static proc(...) -> Rect`, called as `Rect.of(...)`, with no
  `self`, and a proc value as any proc. `static` is a word only there, so it reserves nothing. Methods
  keep their implicit `self`: the marker goes on the rare kind.

- **Narrowing when a test is false:** for a maybe or a union of two types, `not n`, `n is nil` and
  `not (u is A)` narrow on the right of `or`, in the branches after (`case`, `else`), and after an `if`
  whose branch leaves (`if not n do return`: n its value from there, as Swift's `guard let`).

- **Bool as a maybe of nothing:** maybes work where Bools do: `if x` (x its value inside), `not x`, `x and e`
  (e if x is there, x its value in e; a maybe of e, unless e is a Bool: `t and t.x`), and `x or y` (x's
  value, else y: `n := s.toInt() or 0`). A `?Bool` isn't a condition
  (there, or true?). Only Bools and maybes are conditions.

- **if and switch as values:** right after `:=`, `=` or `return`, each branch's last line its value;
  an `else` required, except in a switch with a case for every value of an enum or type of a union.
  Never part of an expression.

- **No more arithmetic on structs:** only arrays of numbers do arithmetic as wholes (a struct's is a
  compile error pointing to `[2]Float` and its swizzles), so a vector has one way to be written.

- **Math on arrays:** the math builtins, `min` and `max`, and `toInt` and `toFloat`, element by element
  on arrays of numbers, a number spread over every element, and `clamp(x, lo, hi)` for numbers and
  arrays alike (`clamp(p, 0, hi)`). An array literal
  with no type takes its partner's in arithmetic (`p + {1, 0}`, `p *= {2, 1}`). Arithmetic on arrays
  of up to 4 numbers compiles to an instruction an element, so native loops have
  it (on the Fruit Jam, 256 balls' physics with `[2]Float` points: 0.52 ms a frame before, 0.25 after,
  against 0.19 with separate x and y).

- **Iterator structs:** `for x in it` (and `for x, i in it`, the turn from 0) over any struct with a
  method `next() -> ?T`, until it gives nil: a variable stepped in place, so a `break` leaves it where it
  stopped; anything else kept for the loop. A `next` can give text (`-> ?String`, the next word of a
  line) since values holding views can be returned.

- **Text as numbers:** `s.toInt()`, `s.toInt(base)` (2 to 36) and `s.toFloat()`, on Strings, Blobs and
  byte builders, each a maybe: nil when the text isn't a number (images are version 13). A Float reads
  as its literal would.

- **`>>>`:** an unsigned right shift, and `>>>=` (images are version 12). Unsigned compare, divide and
  remainder, if they come, would be builtins rather than operators.

- **Proc type aliases:** `Less :: (proc(a, b: Int) -> Bool)`, in parentheses, since a proc type alone
  after `::` starts a proc.

- **`end` in index brackets:** the last index of what's indexed, `xs[end]`, `xs[end - 2..=end]`: a
  constant for an array, the length less 1 for the rest; not for an `[E]T`, whose indexes are named.

- **Unicode escapes:** `\u{1F600}`, its code point's bytes in UTF-8 in a string, and the code point
  itself in a character literal; past 10FFFF and surrogates are errors.

- **No more `diverse union`:** any union is allowed, whatever its types' sizes; each value takes its
  biggest type's room, a cost in memory like a big array's (`rio -m` shows it). `diverse` is an
  ordinary name again.

- **Enums by name in layouts:** `Enum{game,ui,none}` (a bitfield's `Enum(2){...}`), as a struct's field
  and as a host proc's parameter in its sig, so an image made before an enum's values were reordered
  doesn't fit, while a parameter's values added at its end do. A plain `i` for an enum still works.

- **`core`, a module:** the builtins are module `core`, there everywhere unqualified as before, and as
  `core.name`, which reaches a builtin a program's own name hides. (`src/core.rio` stays its
  declarations, checked by the tests, not a source compiled into programs: that would cost every
  compile.)

- **Hosts giving their modules' sources:** `rio_addSource(vm, "pc", src, len)`, taken before the
  loader, so declarations go with the code they declare, and given back by `rio_hostSource` for help
  or an editor. `rio -H` writes the source (`pc_SOURCE`, `pc_HASH`) and the host procs as an X macro,
  `pc_HOST_PROCS(X)`, beside the structs and sigs. Images keep each source's name and hash, named in
  the message when a host proc doesn't fit: a name for what an image was made with, not a gate, since
  images are meant to survive what only adds. Images are version 11.

- **Host procs as proc values:** `f := pc.cls`, and as an argument or element. Each one used as a value
  gets a small proc of its own that calls it, made at the end of compiling, so calls through values
  stay as they are and the host call does the converting (structs by address, results placed). A host
  proc can't call back into the program, so it can always be a value. With this, what one kind of proc
  can do, the other can.

- **Host procs returning structs and maybes** (`>{...}`, `>Union{nil|Int}` in a sig): the call passes
  where the result goes first, and the host writes it with `rio_putStruct`, so a struct result may
  gain fields at its end and older images still get what they hold.

- **Host procs taking `&T`:** an `Int`, a `Float` or a struct the host may change (`&i`, `&f`,
  `&{...}` in its sig), written back with `rio_putStruct`, no more than the place holds.

- **Optional trailing parameters:** `style?: Style`, left out of a call, is zero, as a variable is: in
  procs, methods, proc values and host procs alike. Only zero, the rule images already follow for host
  procs that gained parameters at their end, so a host proc can gain options once its API is frozen
  (Rinc's `pc`) without breaking programs, in source or compiled.

- **Long argument lists, as struct arguments:** `text("hi", 3, 4, {color = 8, scale = 2})`, what's
  left out zero, as for variables. Structs holding views (a `String` field) can be locals and by-value
  parameters, borrowed like a `String` parameter's (tests/viewtest.py checks the rules with random
  programs), and host procs take structs, by address, with their layouts in the sig; `rio -H` writes
  the matching C from the module's source. Images bind only the host procs they call, and a host proc
  may gain parameters at its end, or a struct fields at its end, which older images give as zeros.

- **`sizeOf(T)`, `offsetOf(S, .field)` and `bitOffsetOf(S, .field)`:** constants, for packed records
  and binary formats.

- **Enums and Bools in bitfields:** `on: Bool(1)`, and `kind: Shape(2)`, with a compile-time check
  that 2 bits hold every Shape. They print by name. Unpacking a value its type doesn't have (an enum,
  a Bool or a union's tag, bitfield or not) is a runtime error, as with `E.fromInt`.

- **Narrowing through `and`:** in `if x is Int and x > 2`, x is an Int after the `and`, not just in
  the if's body.
- **Packing:** `pack`, `unpack`, `getInt` and `setInt`.
- **Hex escapes,** with logs escaping control bytes.
- **Bitfields:** `Int(n)` and `Int(-n)`.
- **Enums:** always 0-based and contiguous.
- **Proc values as elements.**
- **Ranges as values,** with range slicing instead of `:`.
- **Names:** `[..N]T` is a builder and `[..]T` a builder view.
- **A map in Rio:** tests/map.rio, a hash table in user code, String to Int and Int to a struct. Keys
  are copied into an arena of the map's own, since views passed in are borrowed. Each key and value
  type needs its own copy of the code until generic procs, which it's to be tried again with.
- **`do`:** one-line blocks (`if done do return`, `case .red do stop()`), and `do ... end` blocks
  for names.
- **No `@`:** `cls* :: host proc(c: Int)`. `host` is an ordinary name anywhere else.
