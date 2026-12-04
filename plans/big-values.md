# Big values by value: passed and returned by address

Today a value over 16 words can't be a parameter (a `&T` instead) or a result (`decls.c`
`rio_procParam`, `rio_setProcResult`). After this, `proc(v: Big)` and `-> Big` just work: underneath a
big value goes by address, as Odin now does, and the callee behaves exactly as if it had a copy.

## What the code is like (what the design rests on)

- No recursion: each proc has one static frame, and a callee is always compiled whole before any call to
  it (a call to an undefined proc is "recursion is not allowed"). So the caller can use facts about the
  callee's body. Proc values (`calli`) are the exception: the callee isn't known.
- A call stores its arguments straight into the callee's parameter slots (`rio_finishCall`), then `call`,
  then copies the result out of the callee's result slots (`resultAt`). Through a proc value the
  arguments go to a scratch area and `calli` copies `c` words to the callee's `frameStart`.
- Big locals (over `rio_SMALL_WORDS`) live in high memory (`rio_allocHigh`, for good, never shared);
  frames hold only slots. `exposed` slots (address taken) stop frame sharing and AOT's C locals.
- Views are checked by marks: `localView` (views the proc's own memory: can't outlive the call) and
  `fromParam` (came in through a parameter: borrowed), on slots (`localViews`, `paramViews`) and on
  expressions; a `&T` parameter's slot is marked `fromParam`.
- Host procs already take a struct argument as (address, size), with no copy, and a struct result as
  (address, size) of room the caller gives, first; results are limited to 16 words, no views.

## The threshold

`rio_BY_ADDRESS_WORDS` (internal.h) and `rio_byAddress(type)` (tables.c): an aggregate over that many
words goes by address. It's separate from `rio_SMALL_WORDS` / `rio_isBig` (16), which is where a local
moves to high memory and what may be a temporary; those stay. Semantics are the same at any setting;
measured at 4, 8 and 16 (stage e).

## Parameters

Callee (`rio_procParam`): a by-address parameter is one slot holding the address, read through like a
`&T` (symbol `rio_SymKind_ref`); `rio_Param.type` is the value's type, `refType` 0, so
`!refType && rio_byAddress(type)` is the test. Its slot is marked `fromParam` (views held in it came from
the caller), unless it's `static`. A big value holding views may now be a parameter.

Expressions get a bit `byAddr`: a place in a by-address parameter's memory. It's set by `rio_symbolExpr`
for the parameters' slots and for references made from such places (a for-each's element over one, kept
in a short list, `byAddrRefs`), and it stays with the place through fields and indexing (they change the
expression in place). It means two things:

1. Views of it are local (`rio_isLocalView`): as of a copy, they can't be returned or kept past the call.
2. Changing it, or making a reference or writable view of it, marks the proc `changesParams`: an
   assignment or store into it (`rio_store`, the assignment statement), `&` of it, a method call on it
   (self by address), a slice or writable view of it (`rio_sliceWhole`, slicing, `rio_coerce` to a view),
   a builder or byte method that changes its receiver, stepping it in a for-next loop. Conservative: any
   one marks the proc, for all its by-address parameters.

Caller (`rio_finishCall`): for each by-address parameter it passes an address: the argument's own, or a
copy's. It copies when any of these holds:

1. the callee `changesParams` (or it's a proc value: the callee isn't known);
2. the argument isn't private to the caller: private is a temporary (`rio_isTemp`), the caller's own
   local memory (`rio_isLocalMemory`: its frame or its big locals; never a global), or a by-address
   parameter's place (`byAddr`). A global, or a place reached through a reference or view, isn't.
3. another argument of the call could reach the caller's local memory: it's a `&` argument, a method's
   self by address, or a value marked `localView` (or `rio_isLocalView`). A local's memory can only be
   reached by a callee through its arguments (local views can't be kept anywhere that outlives the call),
   so this covers "a local whose address is taken".

The copy goes into room in the caller's frame: temporaries (slots) up to `rio_SMALL_WORDS`, else a big
room (below). An optional by-address parameter left out gets zeroed room.

## Results

`rio_setProcResult`: a by-address result's `resultAt` is one slot, a hidden last parameter (right after
the others, generic ones included), holding where the result goes. `return` stores through it
(`rio_resultPlace`, also used by host thunks). The caller makes room, puts its address in that slot,
calls, and the room is the result: no copy out. Through a proc value the address is one more argument
word (`calli` copies it with the rest); no `getret`. `rio_fillRuntimeProc`: a by-address parameter counts
one word in `paramsEnd`, the hidden one too; `resultWords` 0. `for x in it` (next()'s result) passes its
result slots' address the same way.

`x := f()`: the room is a temporary, so no "this copies a big struct" error; a big room is taken over as
`x`'s home (no copy).

## Rooms (copies and results)

Up to `rio_SMALL_WORDS`: temporary slots above the arguments (allocated before the arguments' temporaries
are freed, so a result room never overlaps an argument passed by address; its address exposes them, so
that frame isn't shared: measured). Bigger: big rooms, high memory from `rio_allocHigh`, listed per proc
(`rooms[16]`: address, size, busy), reused: all free again at a statement that starts at the proc's own
level (no block open), so a room lives through any loop or if it's in. `rio_isTemp` counts a busy room.
High memory isn't shared, so frame sharing is untouched; rooms add to the proc's `bigBytes`.

## Host procs

Parameters: unchanged. A struct (any size) goes as (address, size) of the original or a temporary, never
copied: the host must not change it (a C `const T *`). Results: as now, (address, size) of room first,
the host fills it in; the 16-word limit goes (no views, still), and the caller's room is a big room when
it's over 16 words. A host proc used as a value: its thunk's by-address parameter passes its address on.
Rinc needs: its header generator (`rinc -H`) and pc_host.h to accept struct results over 16 words (any
check or fixed-size buffer at 16 words goes); nothing else changes.

## JIT and AOT

Only existing instructions are used (`mov` of address constants, `lea`, `copy`, `call`, `calli`), so
both stay correct; the JIT may compile fewer procs whole (reads through an address), which falls back.
AOT: `paramsEnd` includes the hidden result slot, so it's loaded from memory like a parameter.

## Order of changes

a. Params: internal.h (threshold), tables.c (`rio_byAddress`), compiler.h (`byAddr` bit,
   `changesParams`, `byAddrRefs`, rooms), decls.c (`rio_procParam`), expr.c (`rio_symbolExpr`,
   `rio_finishCall` proc and proc-value paths, `rio_argDone`), codegen.c (`rio_isLocalView`, `rio_store`,
   `rio_isTemp`, `rio_coerce`), statements.c (assignment, for-each, for-next, room reset), operators.c
   (`&`), builtins.c (changing methods), compile.c (`rio_fillRuntimeProc`).
b. Results: decls.c (`rio_setProcResult`), statements.c (return, for-next), expr.c (`rio_finishCall`),
   decls.c (`rio_declareVar` takes a room), codegen.c (`rio_isResult`), compile.c.
c. Host: host.c (result limit, thunk), expr.c (ffi result room), docs/spec/host.md.
d. JIT and AOT: run tests/jit*.rio and the AOT tests; fix what breaks.
e. Threshold: bench/ with tools/stats.py at 4, 8, 16.

## Tests

tests/test.rio (each shown failing first):
- a big struct and a big array passed by value and read; the caller's unchanged after the callee changes
  its parameter (the copy rule 1).
- a global passed by value, the callee changing the global meanwhile (rule 2).
- `f(a, a.xs[])` and `f(a, &a)` where the callee writes through the view or reference (rule 3).
- a method on `a` changing self while a by-value `a` is read (rule 3).
- a parameter passed on to another proc; an optional big parameter left out (zero).
- through a proc value; a big parameter holding a String (from a global).
- results: `x := f()`, `f(g())`, `x = f(x)`, `return if ...`, through a proc value, a big ?T from next().
tests/errors.c: the old "goes by reference" and "can't be returned" cases become a view of a by-value
big parameter returned (as for a small one); tests/host.c: a host result over 16 words.

## As built (2026-12-04)

Done as above, with `changesParams` per proc (one bit, `rio_ProcDef`), not per parameter. The suite
passes at `rio_BY_ADDRESS_WORDS` 4, 8 and 16. Measured on this machine (Windows, MSVC build; C by zig
cc -O2), a bench passing and returning 6-, 8- and 16-word structs (4M, 4M and 400k calls):

| words | VM     | C       | its data / code bytes | heaviest call chain |
|-------|--------|---------|-----------------------|---------------------|
| 16    | 1.27 s | 0.092 s | 724 / 872             | 596                 |
| 8     | 1.41 s | 0.086 s | 556 / 996             | 424                 |
| 4     | 1.72 s | 0.177 s | 568 / 1164            | 428                 |

bench/*.rio (no structs passed) didn't move. Under 16 words, by address costs the VM a load per field
read, and an argument's address exposes the caller's slots (no C locals, no frame sharing), which the
C backend feels at 4. So 16 stays.
