# Built-in maps: `map[N, K]V`, `map[N, String, B]V` and the view `map[K]V`

A proposal (2027-01-01), from Tom's decisions and the design study (tmp/riostudy/study.md, section 3).
ROADMAP.md and REJECTED.md are unchanged; REJECTED.md's "a builtin Map or Dict" entry would be
rewritten only if this goes ahead. Numbers marked ~ are estimates, not measured on the board.

## Decided (Tom)

1. **One string-key form, a shared byte budget:** `map[N, String, B]V` holds up to N entries and B
   bytes of key text, both in the type (`names: map[256, String, 4096]Int`). No per-key cap. Keys are
   copied in, so the map holds no views: it's zero-initialized, works as a global, a field, anywhere.
   Lookups and inserts take any `String` or `Blob`. An insert fails (`put` gives false, `m[k] = v` is a
   runtime error) when entries or bytes are full. `delete` leaves its bytes unused until `compact()`,
   which reclaims entries and bytes in one pass. Inserts never compact (Decided 8). Int keys take no third size: `map[64, Int]Int`. Inline
   `Blob[N]` keys and the reserved builder-backed form are dropped; `map[String]V` views every
   string-keyed map.
2. **`??V` is caught at the use, not the type:** a map whose V can be nil (`map[.., ?Int]`) is fine.
   Where a `?V` would be formed from a nil-able V, that use is the error: `m.get(k)` on it errors at
   the call, pointing to `m.has(k)` then `m[k]`. Rio already errors on `??Int` (docs/spec/types.md) and
   never collapses it; this is that rule, applied where the maybe is made.
3. **From the holes:** `for value, key in m` (`for v in m` visits values); `map` is a word only in a
   type position followed by `[`; `m.has(k)`, not `k in m`; the only loop error is the map compacting
   mid-loop (found by the compaction counter); ids from `indexOf`/`add` stay valid until a compaction,
   which only follows deletes (pools that never delete keep stable ids: don't delete from a pool,
   rebuild it); `m.add(k) -> ?Int` and `m.clear()`; `&m[k]` is an error; `m.get(k) -> ?V`; value-less
   sets, `map[256, String, 4096]`, with `add`, `has`, `indexOf`, `keyAt`, `delete`.
4. **Key views follow builder precedent:** a key from `m.keyAt(i)` or a loop's `k` views the map's
   key bytes and lasts until the map next changes, as a builder's slice does; copy it into a `Blob`
   to keep it. `compact()`'s docs spell out all its risks: it's O(n); it changes `indexOf`/`add` ids;
   it ends key views; inside a loop over the map it's an error. Only an explicit `m.compact()` runs
   it (Decided 8).
5. **Rio isn't only for Rinc, so sizes scale:** index slots are 1, 2 or 4 bytes and key ends 2 or
   4 bytes, picked from N and B at compile time (1 byte to 255 entries, 2 to 65535, 4 above; ends 2
   bytes to a 65535-byte budget, 4 above). So small maps stay small on a board, and a desktop
   program can have a `map[1000000, String, 16000000]Int`; N and B are limited only by memory.
6. **Keys are Int and String only** (lookups and inserts also take a `Blob`'s bytes). Float, Bool
   and composite keys are errors, pointing to Int/String; enum keys are an error pointing to
   `[E]T`, or `[E]?T` for presence (enum-indexed arrays are smaller and faster). `m.keyBytes()` is a read-only
   `String` view of the whole key space: stale bytes included until `compact()`, no key boundaries,
   lasting until the map next changes.
7. **Every remaining hole below is decided as its recommendation says** (1, 3, 6-12, 14).
8. **No automatic compaction.** Compacting isn't automatically safe (it changes ids and ends key
   views), so inserts never compact: a full map fails or errors even with holes, and the message
   says how many holes `m.compact()` would free. Ids and key views change only at a visible
   `compact()` call. A map with many inserts and deletes calls `compact()` now and then.

## Summary

A map is a fixed-size value, as an array is: its capacity is in its type, its memory is inline (in a
local, a global, a struct field, an array element), and nothing is allocated. `map[N, K]V` owns up to
N entries (`map[N, String, B]V` also B bytes of key text); `map[K]V` views any of them, as `[]T` views
any `[N]T`, and is what procs take. Entries keep the order they were put in. A lookup, insert or
delete is O(1) on average. Full is a failure, never growth.

```rio
counts: map[64, Int]Int
for x in data do counts[x] += 1
ages: map[32, String, 256]Int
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
| keys `Int` | `map[N, Int]V` | `map[Int]V` |
| keys of bytes | `map[N, String, B]V` | `map[String]V` |
| a set (no values) | `map[N, Int]`, `map[N, String, B]` | `map[Int]`, `map[String]` |

- `N` and `B` are constants as in `[N]T`, at least 1; their only limit is memory (see Decided 5).
- `map[N, String]V` is an error naming `map[N, String, B]V`; `map[N, Int, B]V` an error saying Int
  keys take no byte size; `map[N, Blob[B]]V` an error naming `map[N, String, B]V`.
- Keys are `Int` and `String` only (an enum key is an error pointing to `[E]T`/`[E]?T`). `Float`, `Bool`, structs, arrays, unions, maybes and views
  are errors, each naming what to do instead (holes 4 and 5).
- V is any type a `[N]T` can hold, including structs, arrays, unions and maps.
- `map` is a word only where a type goes, followed by `[` (as `static` and `host` are words only in
  their places), so `b.map` and a variable named `map` still work: Rinc's Blit has a `map` field
  (apps/shapes.rio). A literal is typed by where it goes (`m: map[8, Int]Int = {...}`) or written
  `map[8, Int]Int{...}` where a value starts, which no name followed by `[a, b]` can be today.
- A view is made as a slice is: `m[]`. `count(m[])` passes a `map[Int]Int`.
- A literal: `{key = value, ...}` going to a map, the keys expressions, not names: `ages: map[8,
  String, 64]Int = {"ann" = 31, "bo" = 27}`, `{.north = 1}`. A constant key given twice, or constant
  keys over B bytes, is an error. It prints the same way (hole 7).

## Semantics

- **Zero value:** the empty map. Every byte of an empty map is 0, so globals start empty with no code,
  as zeroed arrays do.
- **Copying:** a map is plain bytes. Entries and key bytes are found by index within the map, never by
  address, so a copy is a working map, as is a packed one read back. Maps are nearly always over 16
  words, so the copy rules apply: `x := m` is an error, `copy: map[64, Int]Int = m` and `b = a` copy,
  and a map parameter goes by address with copy semantics (plans/big-values.md).
- **Views:** a `map[K]V` is 3 words (below), under the rules for slices: one of a local map is a local
  view (not returned or kept past the call), one from a parameter is borrowed, a `static` one lasts.
  Writing through a view changes the map, as with slices. A struct field can be a view.
- **Values holding views:** keys never hold views (they're copied in), but a map whose V holds views
  (`map[16, Int]String`) must be a global, as a builder holding views must, and what's stored in it
  must last (a `static` view, a literal, a global's).
- **Fields, arrays, globals:** a map goes anywhere a `[N]T` goes: a field (inline), an element
  (`[4]map[16, Int]Int`), a global. A map as V is a map of maps, inline: `m[a][b] = 1` finds or makes
  `m[a]` (an empty inner map), then puts into it.
- **Generics:** a map's K is never a type parameter: the compiler picks the hash and compare by K.
  Its V may be: `proc[T](m: map[Int]T, ...)` takes a view, and its values are places, as `[]T`
  elements are: `out[i] = m[k]`, `m[k] = x` (from a place), `for x, k in m`. `m.get` (which returns a
  `?T`) is an error there, as any T result is, and the rule about copying Ts holding views into
  memory it was given applies to puts. A generic struct may hold a `map[Int]T` field: it's 3 words
  whatever T is. A map storage type with a T in it is an error, as `[N]T` is.
- **Host procs:** a map or view can't be passed to a host proc yet (an error). If wanted later, it goes
  as (address, descriptor word), as structs go.

## Operations

| | | cost |
|---|---|---|
| `m[k]` | the value, or V's zero when missing (a read never inserts) | O(1) avg |
| `m[k] = v`, `m[k] += 1`, `m[k].hp -= 1` | a write finds or inserts (with a zero value first) then changes it; a runtime error when entries or bytes are full | O(1) avg |
| `m.put(k, v) -> Bool` | as `m[k] = v`; `false`, and no change, when full (as `push`) | O(1) avg |
| `m.get(k) -> ?V` | the value, or nil: `m.get(k) or 0`; an error at the call when V can be nil | O(1) avg |
| `m.has(k) -> Bool` | whether it's there | O(1) avg |
| `m.delete(k)` | removes it, leaving a hole in the order (and its key bytes unused); nothing when missing | O(1) avg |
| `m.add(k) -> ?Int` | the entry's index, inserting a zero value if new; nil when full | O(1) avg |
| `m.indexOf(k) -> ?Int` | the entry's index, or nil | O(1) avg |
| `m.keyAt(i)`, `m.valueAt(i)` | entry i's key (`Int`, or a `String` viewing the map's bytes) and value (a place); a runtime error on a hole or past the end | O(1) |
| `m.len()`, `m.cap()` | entries there now; N | O(1) |
| `m.compact()` | closes the holes and reclaims their key bytes, keeping the order; indexes change | O(N + B) |
| `m.clear()` | empties it | O(N + B) |
| `for v, k in m` | entries in order, skipping holes; `v` is the value itself (a place), `k` a copy (a `String` viewing the map for byte keys) | O(N) |

- An insert that finds entries or bytes full fails (`put`, `add`) or is a runtime error (`m[k] =`),
  holes or not: it never compacts. The error gives the holes, e.g. "map full: 12 holes; m.compact()
  frees them".
- Keys for byte maps are any `String` or `Blob` view, copied in by bytes. `m["ann"]` and `m[name[]]`
  with a `Blob[..16]` builder both work. A key longer than B can't be there, so reading with one gives
  zero, nil, false.
- `&m[k]` and `&m.valueAt(i)` are errors: entries move when the map compacts, so a reference could end
  up naming another entry's value. Indexes are the handles.
- Sets: `map[N, K]` and `map[N, String, B]` have `add`, `has`, `indexOf`, `keyAt`, `delete`, `len`,
  `cap`, `compact`, `clear` and `for k in m`; `m[k]`, `get` and `put` are errors.

Interning, as Tom described it: a pool set of names gives Int ids, other maps are keyed by them. The
pool never deletes, so its ids never change.

```rio
names: map[256, String, 4096]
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

All little-endian, word-aligned, in this order:

| part | size | what |
|---|---|---|
| header | 3 words | `top` (entries used, holes included), `live`, and `gen`, counting compactions (whole words, so N can pass 65535) |
| live bits | ceil(N / 32) words | bit i set: entry i is there (clear: a hole, or past `top`) |
| index | S slots of 1 byte (N <= 255), 2 bytes (N <= 65535) or 4 bytes, padded to a word | 0 empty, else entry index + 1 |
| key ends | N slots of 1 byte (B <= 255) or 2 bytes, padded (String keys only) | where entry i's key bytes end |
| keys | Int keys: N x 4 bytes. String keys: B bytes of key text, padded | in insertion order |
| values | N x sizeOf(V) (none for a set) | in the same order |

- S is N + N/2, rounded up so the index ends on a word: the load is at most 2/3, and there's always an
  empty slot, so a probe always ends. A slot is chosen by `(h * S) >> 32` (the high word of an unsigned
  32 x 32 product: one `umull` on the RP2350), not a mask, so S needn't be a power of two.
- String keys are packed end to end in insertion order: entry i's key is the bytes from `end[i - 1]`
  (0 for entry 0) to `end[i]`, so one end per entry gives both start and length, and the bytes used
  are `end[top - 1]`. No header word is needed for them.
- A hole keeps its slot in the keys and values, its value zeroed, and (for String keys) its end, so the
  next entry's start stays right; its bytes stay until a compaction. Its live bit is clear; nothing in
  the index points at it.

Sizes, against a builder of pairs with a linear search (the plain alternative):

| type | header | bits | index | ends | keys | values | total | `[..N]` of pairs |
|---|---|---|---|---|---|---|---|---|
| `map[64, Int]Int` | 12 | 8 | 96 | | 256 | 256 | **628** | 516 (+112, +22%) |
| `map[256, Int]Int` | 12 | 32 | 768 (2-byte slots) | | 1024 | 1024 | **2860** | 2052 (+39%) |
| `map[256, String, 4096]Int` | 12 | 32 | 768 | 512 | 4096 | 1024 | **6444** | 6148 (`Blob[16]`, length, value: a 16-byte cap) |
| `map[1000, Int]Int` | 8 | 128 | 3000 | | 4000 | 4000 | **11136** | 8004 (+39%) |

The index costs 1.5 bytes an entry for N <= 255, 3 above. A String-keyed map adds 1 or 2 bytes an entry
for its ends plus B. Against fixed 16-byte key pairs of the same average it's ~5% bigger, but shares B
across keys, so there's no per-key cap and short keys leave room for long ones.

The view, 3 words: the storage's address, N, and B (0 for `Int` keys): whole words, so sizes scale
past 65535 (Decided 5). With one string-key form there's nothing else to flag: the storage flag the last draft reserved
for builder-backed keys is unnecessary. Everything else (S, the slot and end widths, where each part
starts) follows from N and B, the same in the compiler, the VM and native code.

## The algorithms

- **Find:** h = `k.hash()`; slot = `(h * S) >> 32`; step forward (wrapping) until an empty slot
  (missing) or one whose entry has the key (an Int compare; for bytes, the length then the bytes).
- **Insert:** find; if missing and `top == N` or (String keys) the key won't fit in B: if `live < top`
  compact and check again, else fail. Write the key (its bytes at `end[top - 1]`, then its end), the
  value at `top`, set its bit, put `top + 1` in the empty slot found (found again after a compaction),
  `top += 1`, `live += 1`.
- **Delete:** find; zero the value, clear its bit, `live -= 1`; then backward-shift the index's probe
  run (the standard linear-probing delete), so the index has no tombstones and never decays. If the
  entry was the last (`top - 1`), `top` drops past any holes before it, and with it the bytes used.
- **Compact:** slide the live entries down in order (keys and their bytes, ends, values): each moves to
  a lower address, so it's done in place. Then renumber the index in place: each slot's entry i becomes
  the count of live bits before i (a popcount over the bits). Probe positions depend only on keys,
  which don't change, so nothing is rehashed and no temporary memory is needed (the board's stack is
  4 KB). Set the low `live` bits, `top = live`, `gen += 1`.
- **Iteration:** an index from 0 to the `top` it had at the start, skipping clear bits, and checking
  `gen` each step: a change means the map compacted mid-loop, a runtime error. A delete leaves a hole
  the loop skips; an insert lands past the starting `top`, unvisited.
- Every index value and end read is checked (against `top`, against B and the previous end) and every
  probe is bounded by S, so a map damaged or forged in a packed file (hole 8) gives a runtime error,
  never a read outside it or a hang.

## Hashing

Builtins, specified to the bit so every host agrees, useful for hand-made tables too (the study's
`hash()` item, ~0.1-0.15 KB of flash):

- `x.hash()` for an `Int`: murmur3's 32-bit finalizer (fmix32): `x ^= x >> 16; x *= 0x85ebca6b;
  x ^= x >> 13; x *= 0xc2b2ae35; x ^= x >> 16`, on the unsigned bits.
- `s.hash()` for a `String` or `Blob`: FNV-1a 32 over its bytes (offset 2166136261, prime 16777619),
  then fmix32. The finalizer is there because slots come from the high bits, which FNV-1a alone mixes
  poorly.

No seed: maps are the same on every run and host, which makes tests, images and packed maps
reproducible. The order a map iterates in never depends on the hash; only speed does.

## Costs on Rinc

- **Flash:** ~4-6 KB (the study's figure), roughly: C runtime ~1.5-2 KB (find, insert, delete,
  compact, next, print, literal building shared with the compiler), compiler ~2.5-3.5 KB (the type
  kind, parsing, checks, places for `m[k]`, iteration, literals), hash builtins ~0.15 KB. Dropping the
  inline and builder-backed key forms for one shared byte area keeps it at the low end. Measure on the
  board build's link step before deciding; the board is near its RAM limit, and none of this should add
  static RAM.
- **Per operation, code:** one VM instruction per operation (a map op with a sub-op field: get, put,
  find-or-insert, has, delete, indexOf, keyAt, compact, clear, next), taking the map's address and
  descriptor and the key's slot(s), so ~5-10 bytes of app memory per use once packed. `m[k] += 1` is
  one find-or-insert giving a place, then the usual add and store.
- **Per operation, time:** an Int lookup is fmix32, a multiply, ~1-2 probes and a compare, ~30-60
  cycles of C plus one dispatch: ~0.3-0.6 us on the board, against ~2-4 us for the study's library map.
  Byte keys add the hash and compare of the key's bytes.
- **RAM:** the table above. No memory outside the map, ever: no stack buffers, no scratch.

## VM, AOT, JIT, native procs

- **VM:** the ops above, calling one C runtime (`rio_mapFind`, `rio_mapInsert`, `rio_mapDelete`,
  `rio_mapCompact`, `rio_mapNext`, ...), each taking (address, descriptor word, key). A storage map
  known to the compiler passes a constant descriptor; a view passes its second word.
- **AOT:** C calls to the same runtime; the descriptor is a constant where known, so the C compiler can
  fold the key-kind branch (B zero or not) away.
- **Native procs and the JIT:** map operations are builtins, and native code can call builtins, so maps
  are allowed in native procs, with the same runtime errors. The JIT emits calls to the same helpers
  and never looks inside. A native `for` over a map calls `rio_mapNext` per step (or walks the live
  bits inline, later, if measured to matter).
- The rule "native procs never bytecode" holds: nothing here needs a proc value.

## Image format

- A new type kind in the type tables that `log`, `dbg`, `pack` and the debugger use: K's kind, N, B,
  V's type (or none, for a set).
- A map literal of constants is built while compiling into its bytes (index included), as array
  literals of constants start as their words: a global costs its data and no code; a local one copies
  the prebuilt bytes each time it runs. That freezes the hash into images (and into packed files), so
  the hash must not change after 1.0; it's specified above for that reason.
- The image version goes up with the new ops and type kind.

## Tests

- Spec examples (each ```rio block with its ```output) for every operation, the zero value, copies,
  views, `static`, fields, arrays of maps, maps of maps, sets, literals, printing and each error message
  (entries full, bytes full, a hole's index, `&m[k]`, a compact while looping, `get` on a nil-able V,
  `map[N, String]V` without B, `map[N, Int, B]V`, `Blob[B]` keys, Float/Bool/struct keys, view-holding
  values as locals, `map` still a usable name).
- A model test: random operations (put, delete, compact, clear, lookups, iteration) against a Python
  dict plus a hole list, checking order, `len`, `indexOf`, bytes used and `gen` after every step; keys
  colliding on purpose (equal slots); byte budgets filled exactly, then freed by deletes and reclaimed
  by an explicit compact (and an insert into a full map with holes failing, not compacting); empty keys; N and B at 1, 255, 256 and 65535 (the slot and end widths' edge).
- Packed maps: pack, unpack, compare; a damaged packed map gives a runtime error, not a crash.
- Each backend the same: VM, AOT, JIT and native procs, run by the usual matrix (rinc on the board,
  Windows, Linux by zig cross and WSL, web). On the board: a map op in a native proc, a big map as a
  global (link-step RAM), and time per lookup against the study's estimate.
- Every fix found while building it gets a test that fails without it.

## Holes (all decided: see Decided 7)

Each with a recommended resolution. Tom decides.

1. **`get` with a V that holds views.** A `?T` holding views must be a global, so `v := m.get(k)` on a
   `map[K]String` is an error as a local. **Recommend** the usual rule stand: `m.get(k) or ""` works as
   a temporary, as any call's maybe does; otherwise `has` then `m[k]`.
2. **(Decided, see Decided 4.)** Key views that a compaction moves.
3. **Returning zero for a missing key** hides a missing key from a stored zero. That's deliberate
   (counting, flags), and `get`, `has` and `indexOf` tell them apart. **Recommend** keeping it; reads
   never insert, writes always do.
4. **(Decided, see Decided 6.)** Float and Bool keys.
5. **(Decided, see Decided 6.)** Struct and other composite keys.
6. **Equality:** two maps with the same entries can differ in holes, order and stale key bytes.
   **Recommend** `==` on maps is an error, as on builders (and on structs holding them), for now and at
   1.0; a program compares with a loop.
7. **Printing and literals:** **recommend** `log(m)` print the live entries in order as the literal
   form, `{"ann" = 31, "bo" = 27}` (a set as `{"ann", "bo"}`), `{}` when empty, and `dbg` show
   `len`/`cap` and bytes used of B too. The literal's `{key = value}` reads as a struct literal's but
   with expressions on the left; it's typed by where it goes, so the two never meet.
8. **Packed maps are trusted bytes.** A map read back from a file could be damaged: an index past
   `top`, ends out of order or past B, no empty slot. **Recommend** the helpers check each index and end
   and bound every probe by S (cheap), so damage is a runtime error, never a wild read or a hang.
9. **Hash quality against chosen keys:** with a fixed, published hash, keys can be picked to collide,
   making each operation O(N). Rinc is local only (no network input), and a probe is bounded by S, so
   the worst case is slow, never unbounded. **Recommend** no seed (a seed breaks reproducible images
   and packed maps); note the worst case in the spec.
10. **Maps holding big values:** `m[k]` as a value copies V; a V over 16 words would make `x := m[k]`
    the copy error, as for arrays. **Recommend** the same rules as `xs[i]`: reading a field
    (`m[k].hp`) copies nothing, and a by-address parameter gets the entry's place.
11. **A delete's cost with byte keys:** the backward shift reads keys to find their home slots, so it
    rehashes each key it moves (a few, on average, at load 2/3). **Recommend** accepting it over
    storing a hash per entry (4 bytes an entry).
12. **`delete` vs builders' `remove`:** builders remove by index; maps delete by key. The different
    word says it's a key, which is useful. **Recommend** keeping `delete`, no result (a missing key is
    no change), so calls need no `_ =`.
13. **(Decided, see Decided 5.)** The limits on N and B.
14. **Choosing B:** a program must guess its key text's total. **Recommend** `dbg` and a failed
    insert's runtime error both give bytes used of B, and the spec suggest N x a typical key length.
15. **(Decided, see Decided 6.)** A view of the whole key space.
