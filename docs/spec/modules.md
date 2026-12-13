# Modules

Every file is a module. Its top-level names are private unless they end in `*`. A module's exported
types bring their exported methods along.

```rio file=geo.rio
Vec* :: struct
  x, y: Float
end
sq :: proc(v: Float) -> Float     # private
  return v * v
end
Vec.len2* :: proc() -> Float
  return sq(self.x) + sq(self.y)
end
count* := 0
```

```rio
import .geo
v := geo.Vec{x = 3, y = 4}
geo.count += 1
log(v.len2(), geo.count)
```

```output
25.0 1
```

```rio file=geo.rio
sq :: proc(v: Float) -> Float
  return v * v
end
```

```rio
import .geo
log(geo.sq(2.0))  # error: not exported by that module
```

## Classes

A class is a struct its module keeps the inside of. `Name :: class` declares one as `struct` would,
fields, methods and all, and inside its module it is just that. From other modules, its fields are
private unless marked `*`, as top-level names are: another module reads and sets only those, with `.`,
in a literal, or by destructuring, and names only those in `offsetOf` (`a field of another module's
class, not exported (marked *)`). A literal there, `Box{w = 1}` or `{w = 1}`, sets fields marked `*`
and starts the rest at zero.

Otherwise it's a value, as a struct is: other modules declare one (`b: shapes.Box`, a field, an
element: its zero), copy it, pass and return it, keep it in unions and generic structs, and call its
exported methods. `class` means this only after `::`, ending its line (or before its `[T]`); it's a name
anywhere else.

```rio file=shapes.rio
Box* :: class
  w*, h*: Int
  scale: Int                     # private: only shapes.rio sees it
end
box* :: proc(w, h: Int) -> Box
  return {w, h, scale = 2}
end
Box.area* :: proc() -> Int
  return self.w * self.h * max(self.scale, 1)
end
```

```rio
import .shapes
b := shapes.box(2, 3)
c: shapes.Box                    # its zero
c = b
c.w = 10
d := shapes.Box{w = 4, h = 5}    # its scale starts at 0
log(b.area(), c.area(), c.w, d.area())
```

```output
12 60 10 20
```

```rio file=shapes.rio
Box* :: class
  w*, h*: Int
  scale: Int
end
```

```rio
import .shapes
b: shapes.Box
b.scale = 3  # error: a field of another module's class, not exported
```

```rio file=shapes.rio
Box* :: class
  w*, h*: Int
  scale: Int
end
```

```rio
import .shapes
b := shapes.Box{w = 1, scale = 2}  # error: a field of another module's class, not exported
```

**A class's zero is a valid instance.** Any module can declare one, or make one with a literal that
leaves its private fields at zero, so its methods must take each private field's zero to mean "not started"
or "empty": a count of 0, a slice with nothing in it, a state of nothing loaded. Above, `area` reads a
`scale` of 0 as 1. A method that needs more than that starts it when it finds it zero, or reports the
instance empty.

**A struct can become a class** without breaking the modules that use it, when every field it had is
marked `*` and only fields added with it are private: other modules read and set its old fields, write
literals of them (the new ones starting at zero), destructure them and take their `offsetOf` as before.

A struct's fields are all public, so `*` on one is an error: a struct is data, a class keeps its own.

## import

```rio fragment
import .geo                       # geo.rio next to this file, as geo
import .ui.button as btn          # ui/button.rio, as btn
import tween                      # a package
import tween.{ease, lerp as mix}  # just some names, used without tween.
```

- **Local or package.** A leading `.` is local: a path from the importing file's directory, going
  only downward. Without it, the first name is a package, which the host finds (the CLI looks in its
  `-L` directories).
- **Files and directories.** `.a.b` is `a/b.rio`, or, if `a/b` is a directory, its entry file
  `a/b/b.rio`. A directory module's own local imports start in its directory.
- **Names.** `import .geo` declares `geo`; `as` picks another name. `.{a, b as c}` declares those
  exported names directly. Imported names are used in expressions, types and literals alike:
  `geo.Vec{x = 1}`, `v: geo.Vec`.
- **Imports go at the top level**, and are visible to the rest of the file.

## Packages

A package's root module decides what other code sees. Its submodules are private unless the root
publishes them with `import .name*`:

```rio file=lib/tween/tween.rio
import .easing*
import .curves
lerp* :: proc(a, b, t: Float) -> Float
  return a + (b - a) * t
end
```

```rio file=lib/tween/easing.rio
quad* :: proc(t: Float) -> Float
  return t * t
end
```

```rio file=lib/tween/curves.rio
x* := 1
```

```rio
import tween
import tween.easing
log(tween.lerp(0, 10, 0.5), easing.quad(0.5), tween.easing.quad(1))
```

```output
5.0 0.25 1.0
```

Asking for a submodule the root doesn't publish is an error ("that package doesn't publish curves").
Two packages of the same name where the host looks is an error too, not a silent choice. So is a
module that isn't there:

```rio
import .nowhere  # error: module not found
```

## Exporting other names

There's no bulk re-export, so each exported name has one home. To export something imported, give
it an exported name of your own: `Sprite* :: gfx.Sprite`. Writing `import .a.{x*}` is an error that
says so.

## include

`include "path.rio"` makes another file part of this module: the same names, private ones included.
The path is relative to the including file, goes only downward, and names a `.rio` file. Each file can
be included once. Parts are read in place, so the declare-before-use order runs through them:

```rio file=parts/helpers.rio
double :: proc(x: Int) -> Int
  return x * factor
end
```

```rio
factor := 2
include "parts/helpers.rio"
log(double(21))
```

```output
42
```

## Order

A module is compiled and its top-level code runs once, at its first `import`. Every importer shares
its globals. So modules run in the order they're first imported, before the code after that import.
Importing a module that's still being compiled (a cycle) is an error.

```rio file=a.rio
log("a runs")
x* := 1
```

```rio
log("main starts")
import .a
import .a
log("main has", a.x)
```

```output
main starts
a runs
main has 1
```

```rio file=ping.rio
import .pong
```

```rio file=pong.rio
import .ping  # error: import cycle
```

```rio
import .ping
```

## Host modules

The host can provide modules of its own procs, such as `pc` with `pc.cls`. See
[host procs](host.md#host-procs).
