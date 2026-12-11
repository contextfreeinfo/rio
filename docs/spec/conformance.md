# Conforming implementations

What an implementation of Rio must do, what it may choose, and the rules the other pages rely on without
saying each time: the order things are evaluated in, which errors there are and when, and what's the
same on every machine.

## What conforms

An implementation conforms when, for every program:

- **It accepts and rejects the same programs.** A program the spec says is an error fails to compile
  with an error at the same line, in the same file; any other program compiles. The words of a message
  needn't match. Past the first error, an implementation may report more or stop.
- **It runs them the same.** The same output (what `log` and `format` give, byte for byte), the same
  values from every operation, and the same runtime errors at the same lines, in the same order of
  events: what ran before an error ran, and nothing after it.
- **It runs out of room only where this page allows.** A program too big for the implementation (its
  [limits](#limits)) fails to compile with an error saying so, or, past the memory a host gave it,
  fails to start; it never runs wrongly.

How it does that is its own: an interpreter, compiled code, native code for some procs (`native proc`
changes speed only), one pass over the source or several.

## Order of evaluation

Everything is evaluated left to right, each part once, and a part's effects are done before the next
part starts:

- **Operators:** the left side, then the right (`a() + b() * c()` calls `a`, `b`, `c`), except that
  `and` and `or` skip their right side when the left decides.
- **Calls:** the proc (a proc value, or a method's receiver: `xs[i()].m(j())` evaluates `xs[i()]`, then
  `j()`), then the arguments in order, then the call.
- **Assignment:** the place assigned to first (its indexes and the references it goes through), then
  the value, then the store. `a[i()] = v()` calls `i`, then `v`. `a[i()] += v()` evaluates the place
  once: `i`, then `v`, then the sum is stored where `a[i()]` was.
- **Literals:** a struct's fields, an array's elements and a vector's parts in the order written (a
  struct literal's named fields as written, not as declared).
- **Ranges:** both ends (and a `by` step) once, before a `for` runs: changing them in the loop changes
  nothing.
- **`for` over an array or slice:** walks the array itself, reading each element as it comes to it, so
  a change to a later element in the loop is seen (it isn't a copy). Over a builder, its length when the
  loop starts.
- **Destructuring:** the value once, then each variable from it.
- **Top-level code:** each module's statements in order, as [modules](modules.md#order) says when.

```rio
trace: Blob[..64]
t :: proc(c: Int, v: Int) -> Int
  _ = trace.push(c)
  return v
end
f3 :: proc(a: Int, b: Int, c: Int) -> Int do return a + b + c
x := f3(t('a', 1), t('b', 2), t('c', 3))
_ = trace.push(' ')
arr: [4]Int
arr[t('i', 1)] = t('v', 5)
_ = trace.push(' ')
arr[t('j', 2)] += t('w', 1)
_ = trace.push(' ')
y := t('l', 1) + t('r', 2) * t('m', 3)
_ = trace.push(' ')
for i in t('s', 0)..<t('e', 2)
  _ = trace.push('.')
end
_ = trace.push(' ')
b := t('A', 0) == 1 and t('B', 1) == 1
log(trace.asString(), x, y, arr[1], arr[2], b)
```

```output
abc iv jw lrm se.. A 6 7 5 1 false
```

## Errors

### When a program is checked

Every proc is checked, whether anything calls it or not: a type error in a proc nothing calls is still
an error. So is every branch, whatever a condition is (a constant `false` too). What an implementation
leaves out of the running program (procs nothing calls, code after a `return`) it still checks.

```rio
never :: proc()
  x: Int = "text"  # error: type mismatch
end
log(1)
```

### Compile errors

Each page says which programs are errors, with an example of each. Kinds of them, to look for:

- **Source text:** what isn't a token, a statement or expression not ended where it must be, a block
  not ended (`end`), a comment with `//` ([source text](lexical.md)).
- **Names:** a name not declared before its use, declared twice in one scope, or a keyword
  ([declarations](declarations.md#before-use)).
- **Types:** a value where another type is needed, an operator or method its operands don't have, a
  call's arguments not matching its parameters ([types](types.md), [expressions](expressions.md)).
- **Constants:** what's known when compiling and wrong then: an index outside a fixed array, a step of
  0, a bit size not 8, 16, 24 or 32, a `toInt` base not 2 to 36, `fromInt` of no value of its enum, a
  constant dividing by zero. (A slice with constant ends outside a fixed array is a runtime error, and a
  shift by a constant uses its low 5 bits, as any shift does.)
- **Views:** a view kept where it could outlive what it views ([types](types.md#where-views-can-live)).
- **Modules:** a module not found, imported in a cycle, or a name not exported
  ([modules](modules.md)).
- **Limits:** a program bigger than the implementation can compile ([limits](#limits)).

### Runtime errors

A runtime error stops the program at its line: what ran before it ran, nothing after it runs, and the
host is told the line and the file. These are all of them; each page has its own example:

| | |
|---|---|
| an index outside its array, slice, `String`, `Blob` or builder | [indexing](expressions.md#indexing-and-slicing) |
| a slice not inside what it slices | [indexing](expressions.md#indexing-and-slicing) |
| dividing an `Int` by zero (`/` and `%`) | [Int arithmetic](expressions.md#int-arithmetic) |
| a range's step of 0 | [ranges](expressions.md#ranges) |
| `E.fromInt(n)` when `E` has no value `n` | [conversions](expressions.md#conversions) |
| calling a proc value that was never set | [proc values](expressions.md#proc-values) |
| `pop` from an empty builder; `remove`, `swapRemove` outside it | [builders](builtins.md#builders) |
| `getInt`, `setInt`, `pack` and `unpack` outside their `Blob`, or a bit size not 8, 16, 24 or 32; unpacking a value its type doesn't have | [packing](builtins.md#packing) |
| `toInt(base)` with a base not 2 to 36 | [conversions](expressions.md#text-as-numbers) |
| `assert` of a false condition | [assert](builtins.md#assert) |
| a host proc's own errors (the host says when) | [host procs](host.md#host-procs) |

What isn't an error: `Int` arithmetic wraps, a `Float` past its range is an infinity, `0.0 / 0.0` is
NaN, `toInt` of a `Float` out of range gives the nearest end, a builder's `push` when full gives
`false`, and text that isn't a number gives `nil`. A host may also stop a program from outside (an
interrupt): that's the host's, not the program's.

## The same everywhere

These are the same on every machine, so a program gives the same results on a microcontroller and a
desktop:

- `Int` is 32 bits, two's complement, and wraps; `Float` is IEEE 754 single precision, with
  round-to-nearest-even for `+`, `-`, `*`, `/` and `sqrt` ([expressions](expressions.md)). The other
  math builtins (`sin`, `log`'s of numbers aside) may differ in their last digit, as C libraries do.
- `String`s are bytes, compared byte by byte; `log` and `format` print numbers as their pages say.
- `Random` gives the same numbers from the same seed ([Random](builtins.md#random)).
- Memory: the program's globals and frames are laid out as [memory](host.md#memory) says, sizes as
  [sizes and offsets](builtins.md#sizes-and-offsets) say: `size` and `offset` are the same everywhere.

## Limits

An implementation may limit how big a program it compiles and runs: its names, types, procs, constants,
code, strings and nesting, and the memory a host gives it. Past one, compiling fails with an error saying
which (never a wrong program), or, past the host's memory, the program doesn't start. Limits must not
depend on what's run, only on what's compiled: a program that compiles and starts runs to its end or to
a runtime error, never to a limit.

What a program needs, at most, is known when it compiles: no recursion, no heap. So an implementation
says before running whether a program fits. The reference implementation's limits, and how it uses its
room, are in [memory and limits](../guide/memory.md).
