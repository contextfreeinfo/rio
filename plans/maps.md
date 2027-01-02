# Built-in maps: `map[N, K]V` and its view `map[K]V`

A proposal (2027-01-01), from Tom's decisions so far and the design study
(tmp/riostudy/study.md, section 3). Nothing here is decided until Tom says so: ROADMAP.md and
REJECTED.md are unchanged, and REJECTED.md's "a builtin Map or Dict" entry would be rewritten only if
this goes ahead. Numbers marked ~ are estimates, not measured on the board.

## Summary

A map is a fixed-size value, as an array is: its capacity is in its type, its memory is inline (in a
local, a global, a struct field, an array element), and nothing is allocated. `map[N, K]V` owns up to
N entries; `map[K]V` views any of them, as `[]T` views any `[N]T`, and is what procs take. Entries keep
the order they were put in. A lookup, insert or delete is O(1) on average. Full is a failure, never
growth.

```rio
counts: map[64, Int]Int
for x in data do counts[x] += 1
ages: map[32, Blob[12]]Int
ages["ann"] = 31
ok := ages.put("bo", 27)
log(ages["ann"], ages.has("cy"), ages.len(), ok)
for age, name in ages do log(name, age)
```

```output
31 false 2 true
ann 31
bo 27
```

(The loop's order, value then key, is a recommendation: see [holes](#open-questions--holes), 1.)

## What it rests on

- Storage and views are the two kinds Rio already has: `[N]T` / `[]T`, `[..N]T` / `[..]T`,
  `Blob[N]` / `Blob`. A map adds one more pair, with the same rules for copies, views and `static`.
- REJECTED.md turned a built-in map down because "without generic types it would be a special case, and
  Rio never allocates". A map whose capacity is in its type doesn't allocate. It is still a special
  case (the compiler knows K, so no hash or compare procs are passed), and that's what buys speed and
  native-proc use: the study's library map makes 2+ proc-value calls per lookup (~2-4 us on the board)
  and can't be native.
- Insertion order makes iteration, printing and packing the same on every host, whatever the hash.

## Syntax and types

| | owns its memory | a view of it (what procs take) |
|---|---|---|
| keys `Int` or an enum | `map[N, Int]V`, `map[N, E]V` | `map[Int]V`, `map[E]V` |
| keys of bytes | `map[N, Blob[B]]V` | `map[String]V` |
| (later) keys in a builder | `map[N, String]V`: an error for now | `map[String]V` |

- `N` is a constant as in `[N]T`, 1 to 65535. `B` is 1 to 255 (a key's length is kept in a byte).
- `map[N, String]V` is reserved for a later key space backed by a builder. For now it's an error:
  "a map's String keys go inline for now: write `map[N, Blob[B]]V`, B the longest key".
- `map[String]V` views any string-keyed map: `Blob[B]` keys of any B now, builder-backed ones later.
  `map[Blob[B]]V` as a view is an error naming `map[String]V`.
- Keys are `Int`, enums and `Blob[B]` only. `Float`, `Bool`, structs, arrays, unions, maybes and views
  are errors, each naming what to do instead (see holes 9 and 10).
- V is any type a `[N]T` can hold, including structs, arrays, unions and maps.
- `map` is a word only where a type goes, followed by `[` (as `static` and `host` are words only in
  their places), so `b.map` and a variable named `map` still work: Rinc's Blit has a `map` field
  (apps/shapes.rio). See hole 2.
- A view is made as a slice is: `m[]`. `count(m[])` passes a `map[Int]Int`.
- A literal: `{key = value, ...}` going to a map, the keys expressions, not names: `ages: map[8,
  Blob[8]]Int = {"ann" = 31, "bo" = 27}`, `{.north = 1}`. A constant key given twice is an error. It
  prints the same way (hole 12).

## Semantics

- **Zero value:** the empty map. Every byte of an empty map is 0, so globals start empty with no code,
  as zeroed arrays do.
- **Copying:** a map is plain bytes. Entries are found by index within the map, never by address, so a
  copy is a working map, as is a packed one read back. Maps are nearly always over 16 words, so the copy
  rules apply: `x := m` is an error, `copy: map[64, Int]Int = m` and `b = a` copy, and a `map[N, K]V`
  parameter goes by address with copy semantics (plans/big-values.md).
- **Views:** a `map[K]V` is 2 words (below), under the rules for slices: one of a local map is a local
  view (not returned or kept past the call), one from a parameter is borrowed, a `static` one lasts.
  Writing through a view changes the map, as with slices. A struct field can be a view.
- **Values holding views:** a map whose V holds views (`map[16, Int]String`) must be a global, as a
  builder holding views must, and what's stored in it must last (a `static` view, a literal, a
  global's). Same rule, same reasons.
- **Fields, arrays, globals:** `map[N, K]V` goes anywhere a `[N]T` goes: a field (inline), an element
  (`[4]map[16, Int]Int`), a global. A map as V is a map of maps, inline: `m[a][b] = 1` finds or makes
  `m[a]` (an empty inner map), then puts into it.
- **Generics:** a map's K is never a type parameter: the compiler picks the hash and compare by K.
  Its V may be: `proc[T](m: map[Int]T, ...)` takes a view, and its values are places, as `[]T`
  elements are: `out[i] = m[k]`, `m[k] = x` (from a place), `for x, k in m`. `m.get` (which returns a
  `?T`) is an error there, as any T result is, and the rule about copying Ts holding views into
  memory it was given applies to puts. A generic struct may hold a `map[Int]T` field: it's 2 words
  whatever T is. A map storage type with a T in it is an error, as `[N]T` is.
- **Host procs:** a map or view can't be passed to a host proc yet (an error). If wanted later, it goes
  as (address, descriptor word), as structs go.

## Operations

| | | cost |
|---|---|---|
| `m[k]` | the value, or V's zero when missing (a read never inserts) | O(1) avg |
| `m[k] = v`, `m[k] += 1`, `m[k].hp -= 1` | a write finds or inserts (with a zero value first) then changes it; a runtime error when full or the key is too long | O(1) avg |
| `m.put(k, v) -> Bool` | as `m[k] = v`; `false`, and no change, when full or the key is too long (as `push`) | O(1) avg |
| `m.get(k) -> ?V` | the value, or nil: `m.get(k) or 0` | O(1) avg |
| `m.has(k) -> Bool` | whether it's there (recommended over `k in m`: hole 3) | O(1) avg |
| `m.delete(k)` | removes it, leaving a hole in the order; nothing when missing | O(1) avg |
| `m.add(k) -> ?Int` | (recommended addition) the entry's index, inserting a zero value if new; nil when full | O(1) avg |
| `m.indexOf(k) -> ?Int` | the entry's index, or nil | O(1) avg |
| `m.keyAt(i)`, `m.valueAt(i)` | entry i's key (`Int`, the enum, or a `String` viewing the map) and value (a place); a runtime error on a hole or past the end | O(1) |
| `m.len()`, `m.cap()` | entries there now; N | O(1) |
| `m.compact()` | closes the holes, keeping the order; indexes change | O(N) |
| `m.clear()` | (recommended addition) empties it | O(N) |
| `for v, k in m` | entries in order, skipping holes; `v` is the value itself (a place), `k` a copy (a `String` for byte keys) | O(N) |

- An insert into a map whose entries run to N but has holes compacts first, then inserts. An insert
  into a map with N entries fails (`put`, `add`) or is a runtime error (`m[k] =`).
- A key longer than B can't be there, so reading with one gives zero, nil, false; only storing one fails.
- Keys for byte maps are any `String` or `Blob` view, copied in by bytes. `m["ann"]` and `m[name[]]`
  with a `Blob[..16]` builder both work.
- `&m[k]` and `&m.valueAt(i)` are errors: entries move when the map compacts, so a reference could end
  up naming another entry's value (hole 6). Indexes are the handles.

Interning, as Tom described it: a pool map of names gives Int ids, other maps are keyed by them.

```rio
Seen :: struct
end
names: map[256, Blob[16]]Seen     # an empty-struct value takes no room: a set
hp: map[256, Int]Int
intern :: proc(name: String) -> Int
  return names.add(name) or -1
end
ann := intern("ann")
hp[ann] = 30
log(ann, names.keyAt(ann), hp[intern("ann")])
```

```output
0 ann 30
```

## Memory layout

`map[N, K]V`, all little-endian, word-aligned, in this order:

| part | size | what |
|---|---|---|
| header | 2 words | word 0: `top` (entries used, holes included; low 16 bits) and `live` (high 16); word 1: `gen`, counting compactions |
| live bits | ceil(N / 32) words | bit i set: entry i is there (clear: a hole, or past `top`) |
| index | S slots of 1 byte (N <= 255) or 2 bytes, padded to a word | 0 empty, else entry index + 1 |
| key lengths | N bytes, padded (byte keys only) | each key's length |
| keys | N x sizeOf(K) (4 for Int and enums, B padded to a word for `Blob[B]`) | in insertion order |
| values | N x sizeOf(V) | in the same order |

- S is N + N/2, rounded up so the index ends on a word: the load is at most 2/3, and there's always an
  empty slot, so a probe always ends. A slot is chosen by `(h * S) >> 32` (the high word of an unsigned
  32 x 32 product: one `umull` on the RP2350), not a mask, so S needn't be a power of two.
- Keys and values are separate arrays (not pairs) so a key scan, the probe's compare and a value's
  place are each one multiply away, and no padding goes between a short key and its value.
- A hole keeps its slot in the keys and values, zeroed; its live bit is clear; nothing in the index
  points at it.

Sizes, against a builder of pairs with a linear search (the plain alternative):

| type | header | bits | index | lengths | keys | values | total | `[..N]` of pairs |
|---|---|---|---|---|---|---|---|---|
| `map[64, Int]Int` | 8 | 8 | 96 | | 256 | 256 | **624** | 516 (+108, +21%) |
| `map[64, Blob[16]]Int` | 8 | 8 | 96 | 64 | 1024 | 256 | **1456** | 1540 (Blob[16], length, value) |
| `map[256, Int]Int` | 8 | 32 | 384 | | 1024 | 1024 | **2472** | 2052 (+20%) |
| `map[1000, Int]Int` | 8 | 128 | 3000 (2-byte slots) | | 4000 | 4000 | **11136** | 8004 (+39%) |

A map of up to 255 entries costs about 1.6 bytes an entry over the pairs; over 255, 3.1. A byte-keyed
map can be smaller than hand-made pairs, since a length is a byte.

The view, 2 words: the storage's address; then N (low 16 bits), the key width (8 bits: 0 for `Int` and
enums, else B) and flags (8 bits: bit 0, keys in a builder, for later). Everything else (S, the slot
width, where each part starts) follows from N and the key width, the same in the compiler, the VM and
native code.

## The algorithms

- **Find:** h = `k.hash()`; slot = `(h * S) >> 32`; step forward (wrapping) until an empty slot
  (missing) or one whose entry has the key (an Int compare; for bytes, the length then the bytes).
- **Insert:** find; if missing and `top == N`: if `live < N` compact, else fail. Write the key, length
  and value at `top`, set its bit, put `top + 1` in the empty slot found, `top += 1`, `live += 1`.
- **Delete:** find; clear the entry (zeros) and its bit, `live -= 1`; then backward-shift the index's
  probe run (the standard linear-probing delete), so the index has no tombstones and never decays.
  If the entry was the last (`top - 1`), `top` drops past any holes before it.
- **Compact:** slide the live entries down in order (keys, lengths, values), then renumber the index in
  place: each slot's entry i becomes the count of live bits before i (a popcount over the bits). Probe
  positions depend only on keys, which don't change, so nothing is rehashed and no temporary memory is
  needed (the board's stack is 4 KB). Set the low `live` bits, `top = live`, `gen += 1`.
- **Iteration:** an index from 0 to the `top` it had at the start, skipping clear bits, and checking
  `gen` each step (hole 4).
- Every index value read is checked against `top` and every probe is bounded by S, so a map damaged or
  forged in a packed file (hole 13) gives a runtime error, never a read outside it or a hang.

## Hashing

Builtins, specified to the bit so every host agrees, useful for hand-made tables too (the study's
`hash()` item, ~0.1-0.15 KB of flash):

- `x.hash()` for an `Int`: murmur3's 32-bit finalizer (fmix32): `x ^= x >> 16; x *= 0x85ebca6b;
  x ^= x >> 13; x *= 0xc2b2ae35; x ^= x >> 16`, on the unsigned bits. An enum hashes as its Int.
- `s.hash()` for a `String` or `Blob`: FNV-1a 32 over its bytes (offset 2166136261, prime 16777619),
  then fmix32. The finalizer is there because slots come from the high bits, which FNV-1a alone mixes
  poorly.

No seed: maps are the same on every run and host, which makes tests, images and packed maps
reproducible. The order a map iterates in never depends on the hash; only speed does.

## Costs on Rinc

- **Flash:** ~4-6 KB (the study's figure), roughly: C runtime ~1.5-2 KB (find, insert, delete,
  compact, next, print, literal building shared with the compiler), compiler ~2.5-3.5 KB (the type
  kind, parsing, checks, places for `m[k]`, iteration, literals), hash builtins ~0.15 KB. Measure on
  the board build's link step before deciding; the board is near its RAM limit, and none of this
  should add static RAM.
- **Per operation, code:** one VM instruction per operation (a map op with a sub-op field: get, put,
  find-or-insert, has, delete, indexOf, keyAt, compact, next), taking the map's address and descriptor
  and the key's slot(s), so ~5-10 bytes of app memory per use once packed. `m[k] += 1` is one
  find-or-insert giving a place, then the usual add and store.
- **Per operation, time:** an Int lookup is fmix32, a multiply, ~1-2 probes and a compare, ~30-60
  cycles of C plus one dispatch: ~0.3-0.6 us on the board, against ~2-4 us for the study's library map.
  Byte keys add the hash and compare of the key's bytes.
- **RAM:** the table above: ~1.6 bytes an entry for N <= 255, ~3.1 above, plus the live bits. No
  memory outside the map, ever: no stack buffers, no scratch.

## VM, AOT, JIT, native procs

- **VM:** the ops above, calling one C runtime (`rio_mapFind`, `rio_mapInsert`, `rio_mapDelete`,
  `rio_mapCompact`, `rio_mapNext`, ...), each taking (address, descriptor word, key). A storage map
  known to the compiler passes a constant descriptor; a view passes its second word.
- **AOT:** C calls to the same runtime; the descriptor is a constant where known, so the C compiler can
  fold the key-kind branch away.
- **Native procs and the JIT:** map operations are builtins, and native code can call builtins, so maps
  are allowed in native procs, with the same runtime errors. The JIT emits calls to the same helpers
  and never looks inside, so the view's flag (keys inline or in a builder) is read only by the helpers:
  adding builder-backed keys later changes the helpers, not the JIT or any compiled code. A native
  `for` over a map calls `rio_mapNext` per step (or walks the live bits inline, later, if measured to
  matter).
- The rule "native procs never bytecode" holds: nothing here needs a proc value.

## Image format

- A new type kind in the type tables that `log`, `dbg`, `pack` and the debugger use: K's kind, B, V's
  type, N.
- A map literal of constants is built while compiling into its bytes (index included), as array
  literals of constants start as their words: a global costs its data and no code; a local one copies
  the prebuilt bytes each time it runs. That freezes the hash into images (and into packed files), so
  the hash must not change after 1.0; it's specified above for that reason.
- The image version goes up with the new ops and type kind.

## Tests

- Spec examples (each ```rio block with its ```output) for every operation, the zero value, copies,
  views, `static`, fields, arrays of maps, maps of maps, literals, printing and each error message
  (full, too long, a hole's index, `&m[k]`, a compact while looping, reserved `map[N, String]V`,
  Float/Bool/struct keys, view-holding maps as locals, `map` still a usable name).
- A model test: random operations (put, delete, compact, clear, lookups, iteration) against a Python
  dict plus a hole list, checking order, `len`, `indexOf` and `gen` after every step; keys colliding on
  purpose (equal slots), and N at 1, 255, 256 and 65535 (the slot width's edge).
- Packed maps: pack, unpack, compare; a damaged packed map gives a runtime error, not a crash.
- Each backend the same: VM, AOT, JIT and native procs, run by the usual matrix (rinc on the board,
  Windows, Linux by zig cross and WSL, web). On the board: a map op in a native proc, a big map as a
  global (link-step RAM), and time per lookup against the study's estimate.
- Every fix found while building it gets a test that fails without it.

## Open questions / holes

Each with a recommended resolution. Tom decides.

1. **Loop order, `for key, value in m`.** Rio's loops give the element first and its index second:
   `for x, i in xs`, and over an `[E]T`, `for x, d in counts` with the enum value second. A map is
   the same thing keyed by something else, so `for key, value` would be the one loop that reads the
   other way round, and `for x in m` would have to choose. **Recommend `for value, key in m`**, with
   `for v in m` visiting values, as `[E]T` does. (Odin itself has it both ways: `for v, i in arr`,
   `for k, v in m`.)
2. **`map` as a keyword** would break `b.map` (Blit's field, apps/shapes.rio) and any name `map`.
   **Recommend** a word only in a type position followed by `[`, as `static` and `host` are; a literal
   is typed by where it goes (`m: map[8, Int]Int = {...}`) or written `map[8, Int]Int{...}` where a
   value starts, which no name followed by `[a, b]` can be today (indexing takes one value).
3. **`k in m`** would be a new operator, and `for k in m` already means "visit m", so a while-loop on
   membership (`for k in m` meaning `for (k in m)`) would read as a loop over m. **Recommend
   `m.has(k)`** instead: a method, as `len` and `push` are, with no new precedence.
4. **Changing a map while looping.** Tom's rule makes any change an error, but that needs a run-time
   "in a loop" count in the map, decremented on every `break` and `return`, and copied, wrongly, into
   any copy made mid-loop. With holes, most changes are already well-defined: a delete leaves a hole the
   loop skips, a write to an existing key changes a value, an insert lands past the `top` the loop
   started with (unvisited, as pushes are during a builder loop). Only compaction moves entries.
   **Recommend** the narrower rule: compacting (explicit, or the auto-compact of an insert) while a
   loop is over the map is a runtime error, found by the loop checking `gen` each step. It costs one
   compare a step, needs no exit bookkeeping, and survives copies.
5. **`indexOf` after a compact:** ids change, and the auto-compact happens inside an insert, so a
   program can lose its ids without calling `compact` itself. **Recommend** the rule in the spec:
   indexes stay valid until the map compacts, which only happens after a delete; a pool that never
   deletes has ids that never change. Consider `m.gen()` (the compaction count) so a program can check,
   or a map that doesn't compact itself; recommend not, to keep one rule.
6. **References into maps (`&m[k]`, `?&T` values):** a reference passed to a call could be left
   naming another entry's value if the callee compacts the map (memory-safe, since the type is the
   same, but wrong). **Recommend** `&m[k]` and `&m.valueAt(i)` be errors; `m[k].f = x` and
   `m[k] += 1` are one find then a store, with nothing in between. One-thing views (`&T` / `?&T` as
   values, study section 1), if they land, are views: a map holding them must be a global and what's
   stored must be static, as for any view-holding V.
7. **`get` with a V that holds views or can be nil.** A `?T` holding views must be a global, so
   `v := m.get(k)` on a `map[K]String` is an error as a local. **Recommend** the usual rule stand:
   `m.get(k) or ""` works as a temporary, as any call's maybe does; otherwise `has` then `m[k]`. And
   for a V that can already be nil (`?Int`, a union listing nil), `get` would be `??Int`: an error
   naming `has` and `indexOf`.
8. **Returning zero for a missing key** hides a missing key from a stored zero. That's deliberate
   (counting, flags), and `get`, `has` and `indexOf` tell them apart. **Recommend** keeping it; reads
   never insert, writes always do.
9. **Float and Bool keys.** NaN isn't equal to itself and `-0.0 == 0.0`, so a Float key is a trap.
   A Bool has two values. **Recommend** errors: Float naming its bits as an Int, or a scaled Int; Bool
   naming `[2]V` indexed by the Bool's Int.
10. **Struct and other composite keys:** no hash or compare without reflection. **Recommend** an error
    saying to pack the parts into an Int (`y * W + x`) or a `Blob[B]` key (`b.pack`).
11. **Equality:** two maps with the same entries can differ in holes and order. **Recommend** `==` on
    maps is an error, as on builders (and on structs holding them), for now and at 1.0; a program
    compares with a loop.
12. **Printing and literals:** **recommend** `log(m)` print the live entries in order as the literal
    form, `{"ann" = 31, "bo" = 27}`, `{}` when empty, and `dbg` show `len`/`cap` too. The literal's
    `{key = value}` reads as a struct literal's but with expressions on the left; it's typed by where it
    goes, so the two never meet.
13. **Packed maps are trusted bytes.** A map read back from a file (`unpack`, a save) could be damaged,
    an index pointing past `top` or no empty slot. **Recommend** the helpers check each index against
    `top` and bound every probe by S (cheap), so damage is a runtime error, never a wild read or a hang.
14. **Hash quality against chosen keys:** with a fixed, published hash, keys can be picked to collide,
    making each operation O(N). Rinc is local only (no network input), and a probe is bounded by S, so
    the worst case is slow, never unbounded. **Recommend** no seed (a seed breaks reproducible images
    and packed maps); note the worst case in the spec.
15. **Maps holding big values:** `m[k]` as a value copies V; a V over 16 words would make `x := m[k]`
    the copy error, as for arrays. **Recommend** the same rules as `xs[i]`: reading a field
    (`m[k].hp`) copies nothing, and a by-address parameter gets the entry's place.
16. **A delete's cost with byte keys:** the backward shift reads keys to find their home slots, so it
    rehashes each key it moves (a few, on average, at load 2/3). **Recommend** accepting it over
    storing a hash per entry (4 bytes an entry).
17. **Sets:** a set is a map whose V is an empty struct (zero bytes per value), as in the interning
    example. **Recommend** no separate set type; maybe a library-level alias in examples.
18. **`add` and `clear`** aren't in Tom's list. **Recommend** both: `add` gives interning in one lookup
    (otherwise `indexOf`, `put`, `indexOf` again); `clear` mirrors builders.
19. **`delete` vs builders' `remove`:** builders remove by index; maps delete by key. The different
    word says it's a key, which is useful. **Recommend** keeping `delete`, no result (a missing key is
    no change), so calls need no `_ =`.
20. **The view type's flag and the JIT:** covered above: the flag lives only in the descriptor word the
    helpers read, so no compiled code depends on it. The open part is builder-backed keys themselves
    (`map[N, String]V`): where their builder lives (inline after the map, its size a third type
    parameter?) and what a delete does to its bytes (left as garbage until compact, which then also
    compacts the key bytes). There's no after 1.0, so **recommend** deciding that shape, and landing it, before
    1.0; the view's layout already leaves room for it (one flag bit), so inline maps needn't wait.
21. **The limits, N <= 65535 and B <= 255:** far above what a board holds (a `map[65535, Int]Int` is
    over 700 KB). **Recommend** keeping them as errors with the numbers in the message.
22. **Sets (an interning pool needs no values):** a value-less map, `map[256, Blob[16]]`, or a map
    of an empty type (`map[256, Blob[16]]Unit`, if Rio gets one)? **Recommend** the value-less form:
    no new type, entries are just keys, and `add`, `has`, `indexOf`, `keyAt`, `delete` all still
    apply (`m[k]`, `get` and `put` don't).
23. **`get` when V can be nil (`??V`):** Rio forbids `??V`, and `get` returning `?&V` would give a
    ref that a compaction can move out from under. **Recommend** keeping `??V` forbidden and `get`'s
    error pointing to `m.has(k)` then `m[k]`: two O(1) lookups, only for that rare V.
