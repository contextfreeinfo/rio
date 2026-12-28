# Rio roadmap

The goal is a Rio 1.0 that's robust, nearly complete, and specified well enough that anyone could
implement it from the [spec](docs/spec/language.md). The language itself isn't meant to change after
1.0: there's no 1.1, so each language item below is decided as now or never. Everything around it
can keep growing: bug fixes, the implementation, tools, hosts and their modules (the `rio` program's
`os` included). Releases may stay 0.x, or a 1.0 beta, until Rio has more users.

This is the list of everything still being considered. Each item says where it stands and which way
it leans. Rio means to stay small, so some of these will end up as no. Ideas already turned down,
with the reasons, are in [REJECTED.md](REJECTED.md). What's done is in [DONE.md](DONE.md).

## Recommended next

1. Compile speed on the board
2. The memory spec, then the full spec (a test for each grammar production)
3. Audits: every compile error reachable and tested
4. Highlighting `native`, `class`, `static` only where they're words (`rio_highlight`)
5. Floats printed with the shortest digits that read back exactly
6. Contextual keywords, a last pass
7. Better printing: a proc's name, a type's name
8. Tooling: LSP references, renames and signature help; signed releases

Kept current as work finishes; the user reorders.

Try on the board: whole values in native procs past 16 words (2026-12-28: checked under qemu, not yet on
the Fruit Jam); a check stopped as a key comes, in rinc's Edit (2026-12-28: rio_setCheckStop).

## Decide first: changes that would break existing source

Nothing open: classes and enums another module can grow were decided and done (2026-12-12,
[DONE.md](DONE.md)).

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
  Next for the spec: each part of the grammar tested (docs/spec/grammar.md, drawn from the parser, is
  done: 48cef29, 2026-12-11).
- **The compiler in two passes, the last of it:** the REPL (plans/two-pass-compiler.md; steps 2 to 8
  done, DONE.md).
- **Big values by value, left (2026-12-04):** what the copies cost on the board; a method that doesn't
  change self needn't count as changing a parameter called on (now it does, so its caller copies).
- **More than one compile error, left (2026-11-06):** rinc's editor (one error, from its check), and
  errors in imported or included files (the first stops it).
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

## Leaning yes

- **Switch procs on unions (the user, 2026-12-12; later):** `Shape.area* :: switch proc() -> Float` makes
  the union's method a switch on its member's type, calling each member's `area` with the same arguments
  (each member must have one, of that signature; `nil`, if the union has it, needs a case of its own or is an
  error). Today it's written out (`switch self`, a case each, `self` narrowed in each). In its own module only,
  as a union's methods are.

- **Smaller instructions, left (2026-11-13):** a constant as the second operand (about 2.5% more), if
  wanted (plans/smaller-instructions.md; the rest done, DONE.md).
- **What the JIT compiled, in the `-m` report, left:** each native proc's size. (Only `native proc` goes
  native now, an error says why one can't, and `-m` gives the native count.)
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
  - A check's tables, when one fills: the read again sizes the others from what the partial read used,
    which can fill another and read a third time (rinc's Maps did, 2026-12-28, before a check's first
    sizes were fixed): keep their sizes, shrinking them only as the room needs.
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

- **A native loop** (left from `native proc`, 2026-12-05): a loop marked so, in a proc that isn't.
- **Random in native code** (2026-12-05; check whether it's done): the JIT doing rnd too (as it does m1
  and m2, calling C), so native procs can draw numbers; the differential test's programs using Random.
- **A static parameter's proc as a value** (2026-11-14): a proc with a static parameter or self isn't a
  proc value yet: a proc type would need the claim too, if it's met.
- **`native proc` on other machines** (the user, 2026-12-05): native code for ARM64, x64 and WebAssembly
  too, as Thumb-2 has it now. Where a JIT can't run (iOS's apps), the C backend's ahead-of-time code
  instead. Until then a native proc is bytecode there, as it is on the desktop.
- **`native` as a name** (the user, 2026-12-05): `native :: 4` and `a :: native + 1` work (it's a word only
  before `proc`, after `::`); worth a look whether a constant or proc called native reads badly, and
  whether any other spelling of a declaration could collide.
- **Modules loaded while running** (the user, 2026-12-05): a big game keeping some of its logic on disk
  and swapping it in, a level's at a time, as it can its data. A module compiled apart (its own image),
  loaded into a room the program sets aside, its exported procs called through a table (as proc values
  are), and unloaded for the next; its calls back into the program only to callbacks. Today a game can
  write its own small interpreter for that; this would be Rio's own.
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
    - References and renames (a check that reports every use of a name), signature help, and a
      `rio.json` setting for a part whose including file is further up than its folder's parent.
  - **A web playground:** riocore in the browser (the core alone: no `os`).
  - **Signed releases:** macOS (notarized, so Gatekeeper lets it run) and Windows (so SmartScreen
    doesn't warn) binaries signed in CI: which certificates, what they cost, and how the keys stay safe.
  - **Completion, left:** exact completion in rinc's console (Edit's is done, 2026-12-06: check the
    console); a generic's `T` shows as `?`, and the text's own names (not compiled yet) have no types
    unless written `x: T` or `x := T{...}`.
- **Better printing of everything:** every value should print, and print usefully, in `log`,
  `print` and `format` alike. Known gaps:
  - **Procs:** a proc's name as an argument, `log(f)`, is "not a value", though
    `g: proc(x: Int) -> Int = f` works. A proc value prints only `proc`, not which proc; its name would
    mean keeping proc names in images, as enum names are kept.
  - **Floats:** printed to about 7 significant digits, so `1.0 / 3.0` prints `0.333333` and doesn't read
    back as the same Float. The shortest digits that read back exactly would print `0.33333334`.
  - **Types:** `log(Int)` is "not a value". A type's name could print, which would help in generic
    procs if they come.
