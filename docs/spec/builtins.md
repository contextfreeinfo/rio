# Builtins

The builtins are module `core`, there in every module without an import, and reachable as `core.name`
too, which still finds a builtin when a program's own name hides it (`import core.{max as biggest}`
works as for any module):

```rio
abs :: proc(x: Int) -> Int  # this program's own abs
  return x
end
log(abs(-3), core.abs(-3))
```

```output
-3 3
```

[`src/core.rio`](https://github.com/contextfreeinfo/rio/blob/main/src/core.rio) declares each one with
its types, and the tests check those declarations against the compiler. The ones that would need
generics are written there in comments for now.

Builtins may take more than one type under one name: `abs` takes an `Int` or a `Float`, `log` any
values, `len` any sequence, and the math builtins arrays of numbers too. That's for builtins only. A
program's own procs have one name each, one set of parameter types, so a name always means one proc
(for proc values, images and host procs alike); give the variants names of their own.

## log

`log(a, b, ...)` writes its arguments as text on one line, with spaces between, to the host's log (the
CLI prints it). It takes any value: numbers, `Bool`s, `String`s, `Blob`s, enums, and structs, arrays,
slices, builders and unions:

```rio
Dir :: enum
  north, east
end
log("n", 42, 1.5, true, Dir.east)
log()
log(-0.25, 100.0, 1e9, 1.0 / 3.0, 0.00001, 123456789.0)
```

```output
n 42 1.5 true east

-0.25 100.0 1.0e9 0.333333 1.0e-5 123456792.0
```

Structs, arrays, slices, builders and unions are written as Rio writes them, with text inside them quoted:

```rio
Point :: struct
  x, y: Int
end
Shape :: union
  nil
  Point
end
s: Shape
log(Point{x = 1, y = 2}, s)
s = Point{x = 3, y = 4}
names := [2]String{"Ann", "Bo"}
log(s, names, names[1..<2])
big: [40]Int
log(big)
```

```output
Point{x = 1, y = 2} nil
Point{x = 3, y = 4} {"Ann", "Bo"} {"Bo"}
{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, ... 30 more}
```

Each shows as the source writes it: a struct with its name and fields, an array, slice or builder its
elements in braces (a long one's first ten, then how many more), a `String` inside one quoted.

Bytes that aren't printable text show as escapes in a log (but `print` keeps them as they are):

```rio
Tag :: struct
  name: String
end
raw := hexBlob("1b 5b 32 4a ff 48 69")
zeros: Blob[2]
log(raw, "caf\xc3\xa9", Tag{name = "a\tb\x01"}, zeros)
b: Blob[..8]
_ = b.print(raw)
log(b.len(), b[0], b)
```

```output
\x1b[2J\xffHi café Tag{name = "a\tb\x01"} \x00\x00
7 27 \x1b[2J\xffHi
```

A log line keeps it short: a long array, slice or builder shows its first 10 elements and how many more,
text inside a value its first 40 bytes, and a value nested more than 8 deep `...`. A line is cut at the
host's log size too (256 bytes on most hosts). `print` and `format` write all of a value, or none of
it when it doesn't fit.

How values become text, in `log`, `print` and `format` (unless format's settings say otherwise):

- `Int`: decimal, with `-` when negative.
- `Bool`: `true` or `false`. Enums: the value's name.
- `String` and `Blob`: in `print` and `format`, their bytes as they are. In `log`, as shown: other
  control bytes (but line breaks, tabs and `\r`), byte 127 and bytes that aren't UTF-8 as `\xHH`, so
  binary data can't upset a console; UTF-8 text shows as itself. Inside another value, quoted, with `"`,
  `\`, line breaks, tabs, `\r` and zeros escaped as in Rio's strings, and the rest as `log` shows them.
- Structs: `Point{x = 1, y = 2}`. Arrays, slices and builders: `[1, 2, 3]` (of bytes: as text). Unions: the
  value they hold, or `nil`. Proc values: `proc`.
- `Float`: `nan`, `inf` or `-inf`, or else digits with one decimal point. Values from `1e-4` up to
  (not including) `1e9` are written plainly; others as a number from 1 to 10 and `e` with a power of
  ten, like `1.5e12`. Either way: about 7 significant digits, at most 6 after the point, rounded, with
  trailing zeros dropped down to one.

## dbg

`dbg(x)` logs `x` as it's written, ` = ` and its value (as `log` shows it), on a line of its own, and is
`x`: so it drops into an expression to see a value along the way, and comes out again without changing
anything. Its text is the source's, spaces and line breaks one space, cut at 60 characters.

```rio
a := 3
b := dbg(a + 1) * 2
P :: struct
  x, y: Int
end
p := dbg(P{x = 1,
           y = a})
log(b, p.y)
```

```output
a + 1 = 4
P{x = 1, y = a} = P{x = 1, y = 3}
8 3
```

It takes one value. Inside a `log` it's an error (`log` writes each value as it's worked out, and shows
it already):

```rio
log(dbg(1) + 1)  # error: dbg inside log: log shows the value already
```

## Math

| | |
|---|---|
| `sqrt sin cos tan asin acos atan exp ln floor ceil round` | `(x: Float) -> Float` |
| `atan2(y, x)`, `pow(x, y)`, `fmod(x, y)` | `(Float, Float) -> Float` |
| `abs(x)` | `Int` or `Float` |
| `min(a, b)`, `max(a, b)` | two `Int`s or two `Float`s |
| `clamp(x, lo, hi)` | three `Int`s or three `Float`s: `x` kept between `lo` and `hi`, as `max(lo, min(x, hi))` |

`ln` is the natural log; `round` rounds halves away from zero; `fmod` is the `Float` remainder, with
the sign of `x`. A number literal argument becomes a `Float` where one is needed, so `min(2, 3.5)` is
`2.0`. Results are as from the C library's single-precision functions, so the last digit may differ
between hosts. Each also works on arrays of numbers, element by element (see
[arithmetic on arrays](expressions.md#arithmetic-on-arrays)).

```rio
log(sqrt(16), floor(-2.5), round(2.5), round(-2.5), abs(-3), min(2, 3.5), pow(2, 10))
log(clamp(15, 0, 10), clamp(-2.5, 0, 1), clamp([2]Float{-1, 7}, 0, 5))
```

```output
4.0 -3.0 3.0 -3.0 3 2.0 1024.0
10 0.0 {0.0, 5.0}
```

## Random

`Random` is a stream of random numbers: a struct of four `Int`s, its state, and these methods, each one
instruction (no code of its own in a program). Each `Random` is a stream of its own, so a game's level
and its sparks can each have one, each the same every time from its seed.

| | |
|---|---|
| `Random.seeded(seed: Int) -> Random` | a new one from a seed (any: 0 too) |
| `r.next() -> Int` | 32 random bits |
| `r.within(range: Range) -> Int` | one of the range's `Int`s, each as likely: `r.within(1..=6)`; an empty range, its first |
| `r.float() -> Float` | from 0 to just under 1 |
| `r.chance(p: Float) -> Bool` | `true` `p` of the time (`p` from 0 to 1) |
| `r.normal(mean, spread: Float) -> Float` | bell-shaped round `mean`, `spread` its standard deviation |
| `r.weighted(weights: []Float) -> Int` | an index, each as likely as its weight, at any scale (`{1, 3}` as `{0.25, 0.75}`); weights of 0 or below never; none above 0, -1 |
| `r.shuffle(xs: []T)` | `xs` in a random order, in place |
| `r.mix(n: Int)` | `n` stirred into its state: what follows depends on it |

The numbers are xoshiro128\*\* 1.1's (David Blackman and Sebastiano Vigna, 2018: 128 bits of state,
its period 2^128 - 1), seeded through SplitMix32, so a seed's numbers are the same on every host; only
`normal`'s last digits may differ, as `sin`'s may, from the C library's `log` and `cos`. `Random{}`, all
zeros, is `Random.seeded(0)`: a program that never seeds one gets the same numbers every run. There's no
clock to seed from; numbers no one can foresee come from what the player does, mixed in (`r.mix(frames)`
as a key is pressed). A native proc can use one too.

```rio
dice := Random.seeded(7)
log(dice.within(1..=6), dice.within(1..=6), dice.within(1..=6))
r := Random{}
log(r.next(), Random.seeded(0).next())
cards := [5]Int{1, 2, 3, 4, 5}
r.shuffle(cards[])
weights := [3]Float{1, 0, 3}
log(cards, r.weighted(weights[]), r.chance(0.5))
```

```output
2 4 3
-485958568 -485958568
{5, 4, 3, 1, 2} 2 true
```

## assert

`assert(condition)` or `assert(condition, why)` is a runtime error, at its line, when the condition is
false:

```rio
assert(1 + 1 == 2)
assert(2 + 2 == 5, "math")  # runtime error: assertion failed: math
```

## hexBlob

`hexBlob("...")` is the bytes the hex digits spell, as a writable `Blob`, decoded while compiling.
Spaces and line breaks can go between pairs of digits (a string over more lines gives it line breaks);
anything else, or an odd number of digits, is a compile error. It takes only a literal. The bytes are stored once, like a global, so each time the same
call runs it gives the same bytes:

```rio
b := hexBlob(
  "48 69
  "21"
)
log(b.len(), b[0], b)
```

```output
3 72 Hi!
```

## Sequences

Every array, slice, builder, builder view, `String` and `Blob` has:

- `xs.len()`: how many elements (for a builder or builder view, how many it has now).
- `xs.cap()`: how many it can hold (the same as `len` for the fixed-length kinds).

And every one that can change (not a `String`) has `xs.swap(i, j)`: elements `i` and `j` trade places,
whatever they are (in a [generic proc](declarations.md#generic-procs) too). An `i` or `j` outside it is
a runtime error.

### Sorting

Every array and slice that can change (not a `String`) sorts in place:

| | |
|---|---|
| `xs.sort(keys)` | puts the elements in order by the keys |
| `xs.argSort(indices, keys)` | fills `indices`, a `[]Int` as long as `xs` (else a runtime error), with the elements' places in that order; the elements stay where they are |

A key is a path into an element, as `offsetOf` takes: fields, nested fields and constant indices,
`.count`, `.pos.x`, `.pos[0]` or `[1]` (checked against the array's length when compiling), with `>`
before it to sort that key down (`<`, up, is the default). A [swizzle](expressions.md#members) of
several letters is a key for each, in turn: `.pos.xz` is `.pos[0], .pos[2]`, and `>.xz` sorts both
down. The first key decides, the next breaks its ties, and so on (8 at most, a swizzle's letters
each counting). A key may go through one `?&T` field (`.item`, `>.who.score`): it's the key of what
that field views, and a nil one sorts after every value, either way. A key is an `Int` (a bitfield too), `Float`, `String`, `Blob` or enum. With
no keys the elements are their own: `Int`s, `Float`s, `String`s, `Blob`s, enums or a `Blob`'s bytes.
Structs and arrays need keys, and `Bool`s don't sort. `Int`s and enums go by value, `Float`s by value
with NaN after every number, and `String`s and `Blob`s by their bytes, a prefix first, as `<` has them.

Both are stable: elements whose keys tie keep the order they had, so `argSort`'s indices for them
rise. They take no memory beyond the elements and indices, and O(n log n) time: the sort is WikiSort,
a block merge sort. Calls with paths for arguments are built in, like `offsetOf`: a proc can't take
one.

```rio
Player :: struct
  name: String
  score: Int
end
players := [_]Player{{name = "ann", score = 7}, {name = "bo", score = 9}, {name = "cy", score = 7}}
players.sort(>.score, .name)
log(players[0].name, players[1].name, players[2].name)
counts := [_]Int{4, 1, 4, 2}
ids: [4]Int
counts.argSort(ids[])
log(ids, counts)
```

```output
bo ann cy
{1, 3, 0, 2} {4, 1, 4, 2}
```

## Builders

These change a builder `[..N]T` or a builder view `[..]T` (`Blob[..N]` and `Blob[..]` too):

| | |
|---|---|
| `xs.push(x) -> Bool` | adds one element at the end; `false`, and no change, when full |
| `xs.pushAll(ys) -> Bool` | adds every element of an array, slice or builder of the same type (a `String` for byte builders): all or none; `ys` may view the memory it's written into, and moves as if copied out first |
| `xs.pop() -> T` | removes the last element and gives it, to copy (not `&xs.pop()`: the next push reuses its slot); a runtime error when empty |
| `xs.clear()` | removes them all |
| `xs.remove(i)` | removes element `i`, keeping the order of the rest |
| `xs.swapRemove(i)` | removes element `i`, moving the last one into its place |
| `b.print(...) -> Bool` | for byte builders: appends its arguments as text, as `log` would but without spaces; all or none |
| `b.format(settings, ...) -> Bool` | as `print`, as its settings say (see [format](#format)) |

`remove` and `swapRemove` with `i` outside the builder are runtime errors.

```rio
xs: [..4]Int
for i in 0..<5
  _ = xs.push(i * 10)            # the fifth doesn't fit
end
xs.remove(0)                 # 10 20 30
xs.swapRemove(0)             # 30 20
last := xs.pop()             # 20; leaves 30
title: Blob[..16]
_ = title.print("hp ", 7, " ", 2.5)
log(xs.len(), xs[0], last, title[])
```

```output
1 30 20 hp 7 2.5
```

```rio
xs: [..2]Int
log(xs.pop())  # runtime error: pop from empty builder
```

```rio
xs: [..4]Int
_ = xs.push(1)
xs.remove(1)  # runtime error: index 1 out of bounds (length 1)
```

## format

`b.format(settings, ...)` appends its values as `print` does, but as its first argument, a `Format`,
says. A struct literal there needs no type name:

```rio
Format :: struct    # (built in)
  width: Int        # numbers: at least this many bytes, padded with spaces (negative: on the right)
  digits: Int       # numbers: at least this many digits before the point, padded with zeros
  places: Int       # Floats: exactly this many digits after the point, rounded
  base: Int         # Ints: 2 to 16, of the bits
  textWidth: Int    # text, Bools and enums' names: as width does for numbers
end
```

Each field's 0 is as `print` writes it. The settings apply to every value after them, and to every
number and name inside a struct, array, slice, builder or union (text inside a value stays quoted, and
isn't padded). A `Format` after the first argument is just a value. For different settings, use
another call:

```rio
b: Blob[..120]
_ = b.format({width = 4}, 7, ":", 42, " ")
_ = b.format({textWidth = -6}, "hp", true)
_ = b.format({digits = 2, places = 1}, 3.14159, " ", -0.25, " ")
_ = b.format({base = 16, digits = 4}, 48879, " ", 10, " ", -1)
log(b[])
b.clear()
_ = b.format({digits = 3}, [3]Int{1, 20, 300})
hex := Format{base = 16}
_ = b.format(hex, hex)
log(b[])
```

```output
   7:  42 hp    true  03.1 -00.3 beef 000a ffffffff
{001, 020, 300}Format{width = 0, digits = 0, places = 0, base = 10, textWidth = 0}
```

`base` writes an `Int`'s 32 bits, so a negative one has no `-` (`-1` is `ffffffff`). It's ignored for
`Float`s, as `places` is for `Int`s.

A builder view `b: [..]T = array` (or a slice of one) builds into that memory, starting empty. Its length
lives in a hidden word next to `b`, which every copy of `b` shares:

```rio
mem: [4]Int
b: [..]Int = mem
_ = b.push(7)
fill :: proc(out: [..]Int)
  _ = out.push(8)
end
fill(b)
log(b.len(), mem[0], mem[1])
```

```output
2 7 8
```

A builder view needs a declaration to hold its length, so passing an array straight to a `[..]T`
parameter is an error. A builder view can't be made over read-only bytes, such as a `String`.

## Packing

Values go into and out of bytes as they are in memory, for files and other binary data. Each of
`Int`, `Float` and `Bool` is 4 bytes, little-endian (a `Bool` is 0 or 1); a struct or array is its
fields or elements in order, nested ones inline, and a `Blob[N]` field is its bytes, padded to whole
words:

| | |
|---|---|
| `b.pack(at, x)` | `x`'s bytes into Blob `b`, from byte `at` |
| `b.pack(x) -> Bool` | for byte builders: appends them; `false`, and no change, when they don't fit |
| `b.unpack(at, &x)` | the bytes at `at` into `x` (it changes `x`, so it takes `&x`) |
| `b.getInt(at, bits) -> Int` | an int of 8, 16, 24 or 32 bits at `at`; negative `bits`: signed |
| `b.setInt(at, bits, n)` | `n`'s low bits at `at` |

```rio
Header :: struct
  tag: Blob[4]
  count: Int
  scale: Float
end
h := Header{count = 1000, scale = 0.5}
h.tag[0] = 82
file: Blob[16]
file.pack(2, h)
back: Header
file.unpack(2, &back)
log(file[2], file[6], file[7], back.count, back.scale)
file.setInt(0, 16, -2)
log(file.getInt(0, 16), file.getInt(0, -16), file.getInt(0, 8))
```

```output
82 232 3 1000 0.5
65534 -2 254
```

Only plain data packs: nothing holding a view (a slice, `String`, `Blob` or builder view) or a proc value,
which are addresses, or a builder, whose length (how much of it is there) mustn't come from bytes. A
view's own elements do pack, though, a builder's too: `b.pack(at, xs[2..<5])` writes three
elements, and `b.unpack(at, xs[])` fills `xs`'s elements (without `&`, as a view already lets its
elements change). For a byte builder, `at` counts within its length.

```rio
xs := [3]Int{5, 300, 70000}
out: Blob[..16]
_ = out.pack(xs[1..<3])
ys: [2]Int
out.unpack(0, ys[])
log(out.len(), ys[0], ys[1], out.pack(xs[]), out.len())
```

```output
8 300 70000 false 8
```

`unpack` and `getInt` read a `String` too; `pack` and `setInt` need a `Blob`. Bytes outside `b` are
a runtime error, as are `bits` other than those (and, when it's a constant, a compile error). So is
unpacking a value its type doesn't have, as with `E.fromInt`: an enum that isn't one of its values
(a bitfield's too), a `Bool` other than 0 or 1, or a union's tag past its types. Whatever `unpack`
leaves in `x`, then, is a value of `x`'s type.

```rio
b: Blob[4]
at := 2
log(b.getInt(at, 32))  # runtime error: getInt out of bounds
```

```rio
b: Blob[4]
bits := 12
log(b.getInt(0, bits))  # runtime error: getInt takes 8, 16, 24 or 32 bits
```

```rio
b: Blob[4]
log(b.getInt(0, 12))  # error: the bits are 8, 16, 24 or 32
```

```rio
Dir :: enum
  north, south
end
b: Blob[4]
b[0] = 5
d: Dir
b.unpack(0, &d)  # runtime error: unpacked a value its type doesn't have
```

### Sizes and offsets

`sizeOf(T)` is how many bytes a `T` takes, which is what `pack` writes for one. It takes a value
too, `sizeOf(x)` for `x`'s type, but not a view's, whose bytes are its elements: `s.len() *
sizeOf(T)`. `offsetOf(S, .field)` is the byte in struct `S` where a field starts, through nested
structs, constant array indices and one-letter swizzles too (`offsetOf(S, .a.b)`,
`offsetOf(S, .pos[1])`, `offsetOf(S, .pos.y)`), and
`bitOffsetOf(S, .field)`, the bit, 8 to a byte. A bitfield's
`offsetOf` is the byte holding its lowest bit, and `bitOffsetOf(S, .f) % 8` is where in that byte
it starts. Each is a constant, so it can size a `Blob` or a `::` constant, and it lets code read or
change one field of a packed record without unpacking all of it:

```rio
Shape :: enum
  circle, box, tri
end
Rec :: struct
  kind: Shape[2]
  solid: Bool[1]
  height: Int[5]
  count: Int
  name: Blob[6]
end
SIZE :: sizeOf(Rec)
file: Blob[SIZE * 2]
file.pack(SIZE, Rec{kind = .tri, height = 9, count = 40})
file.setInt(SIZE + offsetOf(Rec, .count), 32, 41)
r: Rec
file.unpack(SIZE, &r)
log(SIZE, sizeOf(Blob[6]), offsetOf(Rec, .name), bitOffsetOf(Rec, .height), r.count)
log(file.getInt(SIZE + offsetOf(Rec, .height), 8) >> (bitOffsetOf(Rec, .height) % 8))
```

```output
16 8 8 3 41
9
```

## Enums

For an enum `E`, `E.fromInt(n)` is the value `n` (a runtime error if `E` has no such value, or a
compile error if `n` is a constant), `E.has(n)` says whether it has one, and `e.toInt()` is `e`'s
number:

```rio
Tile :: enum
  nil
  wall
end
n := 1
log(Tile.fromInt(n), Tile.has(2), Tile.wall.toInt())
```

```output
wall false 1
```

```rio
Tile :: enum
  nil
  wall
end
n := 2
log(Tile.fromInt(n))  # runtime error: not a value of that enum
```

```rio
Tile :: enum
  nil
  wall
end
log(Tile.fromInt(2))  # error: not a value of this enum
```

## Conversions

`toInt`, `toFloat`, `toBool` and `asString`: see [conversions](expressions.md#conversions), and
[text as numbers](expressions.md#text-as-numbers) for `toInt` and `toFloat` on text.
