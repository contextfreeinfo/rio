# Native procs

`name :: native proc(...)` (or `T.name :: native proc`, `static native proc`) says the proc must be
machine code, so its speed doesn't depend on what else the program has. Nothing else is: what's native is
what the program says, so adding code never makes something slower by leaving it out. `native` is a
word only right after `::`: it's still a name anywhere else.

```rio
sum :: native proc(xs: []Int) -> Int
  s := 0
  for x in xs do s += x
  return s
end
```

## What a native proc may hold

Integer and float math (math builtins included), compares, branches (loops, nested ones, `break`,
`continue` and labels, and `for` over arrays and ranges, but not `for ... by`), array and field reads and
writes, `log`, a `Random`'s numbers, calls to host procs and to other native procs, and whole arrays and
structs. Not calls through proc values, nor strings, builders and unions as values. Small whole values
(a vector, a `pc.Blit`) are made, passed to a proc or a host proc, returned and kept a word at a time, so
a native loop can draw with `pc.rect({x, y}, {8, 8}, 3)`; stored into an array (`spots[i] = {x, y}`) or
read from one, they're copied in memory, as big ones (over 16 words) are: passed, returned, kept, cleared
and swapped. Whole arrays' math (`a + b`, `a * 2.0`, `a += b`) is native too.

Compiling checks it on every machine, the same way, and fails with the reason on its line if the body
can't be native: something it can't hold (a call through a proc value, for one), a call to a proc that
isn't itself `native`, a body over 1,024 instructions, fields or elements too far for its loads, or more
than 255 native procs.

## On each platform

- **ARM with Thumb-2** (the RP2350's Cortex-M33; ARM Linux): the host calls `rio_jit(vm)` once, after
  `rio_init`. From then on each native proc becomes machine code as part of compiling: its body is held
  out of the code as it ends, and made machine code once the program's finished (its slots final). It's
  never bytecode: what's left of it in the code is its entry, an instruction that runs the machine code,
  and the `ret` that code returns to. The machine code goes in `mem` with the program's tables (the usage
  report's `native code`), so `mem` must be memory the CPU can run code from (any SRAM on the RP2350), and
  it takes room while running: a program that doesn't fit with it fails to compile, saying how much more
  it needs and how much the machine code takes. A body that can't be machine code (no room to make it, a
  branch too far) is a compile error at its line too. An image keeps the machine code, for that build of
  rio only (loading one from another build, or into a vm without `rio_jit`, is an error: compile it
  again); an image made without `rio_jit`, its native procs bytecode, won't load into a vm with it. A
  REPL's pieces stay bytecode. `rio -j` does all this on ARM Linux, which is how it's tested: under
  `qemu-arm`, as ARMv7 and ARMv8, `tests/*.rio` and every doc example agree with and without it.
- **Everywhere else** (the desktop, the web): there's no machine code. `rio_jit` returns -1, and native
  procs compile to bytecode, checked by the same rules, so a program that compiles here compiles on the
  board too (but for room: the machine code takes more than the bytecode, which only the board's compile
  can say). Rinc's desktop meters what the board would run as machine code (`rio_jitPlan`), for its
  board-speed estimate.

## Same behavior

Values stay in the VM's memory (a proc's busiest constants, and its busiest values when it touches no
memory, sit in registers while it runs), so the interpreter and machine code mix freely. A runtime error
in machine code is reported with its line and file, as if the VM had run it, and `rio_interrupt` stops
machine code too (each backward branch checks). A native proc calls another directly (one frame per
proc: a call is just a branch), and a host proc's C directly, its arguments in the slots as the VM lays
them out (`pc.pset` in a loop, say). `sqrt`, `abs`, `floor` and `ceil` are single instructions (`floor`
and `ceil` on ARMv8, such as the M33); the other math builtins, `log`, a `Random`'s numbers, a whole value
copied, cleared or swapped in memory, and math on whole arrays of over 4 numbers call into C (the VM's own
work, its `memmove` among it: smaller than inline code, and as quick for a big copy).

## Measured

On the Fruit Jam at 252 MHz, native vs the VM: `for n < 10_000_000 / n += 1` 0.33 s vs 1.75 s; a million
`n += i % 7` 0.09 s vs 0.28 s; 300,000 calls to a small proc 0.087 s vs 0.168 s; 500 particles (structs
of floats) for 100 steps 0.015 s vs 0.042 s; filling the screen with `pset` 0.019 s vs 0.040 s; 100,000
`sin` calls 0.078 s vs 0.090 s (mostly `sin` itself). Studio's Paint, a whole picture's bucket fill (its
five native procs): the frame 0.62 s vs 1.1 s. Machine code is bigger than the bytecode it replaces
(Paint's five: 5.2 KB), so it's for the code that's hot: mark those procs, not all of them.
