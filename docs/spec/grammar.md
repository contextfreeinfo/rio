# Grammar

Rio's syntax, as the reference compiler's parser reads it, one production per construct. The grammar
says what's written where; the other pages say what it means, and which programs that parse are still
errors (types, names declared before use, views).

## Notation

```text
x = ... ;        a production
"if"  ";"        a token as written
a b              a then b
a | b            a or b
[ a ]            a or nothing
{ a }            a, any number of times (none too)
( a b )          grouping
NL               a line break where a statement can end (see below)
```

## Tokens

Spaces, tabs and line breaks separate tokens; a comment runs from `#` to the end of its line
([source text](lexical.md)).

```text
name       = letter { letter | digit } ;        letter: a-z A-Z _; "_" alone isn't a name
int        = digits | "0x" hex { ["_"] hex } | "0b" bin { ["_"] bin } | char ;
digits     = digit { ["_"] digit } ;
float      = digits "." digits [ exponent ] | digits exponent ;
exponent   = ( "e" | "E" ) [ "+" | "-" ] digits ;
char       = "'" ( byte | escape ) "'" ;
string     = quoted { quoted } ;                side by side: one string
quoted     = '"' { byte | escape } '"' ;
escape     = "\" ( "n" | "t" | "r" | "0" | "\" | '"' | "'" ) | "\x" hex hex | "\u{" hex {hex} "}" ;
```

A line with no closing quote ends its string with a line break, and the string goes on if the next
line starts with a quote, after its indent ([strings over more lines](lexical.md#strings-over-more-lines)).
Strings side by side are one string on one line, and over more lines inside brackets.

Keywords: `and break case continue do else end enum for if import in include is nil not or proc
return struct switch union`. Words that mean something only in one place, and are names elsewhere:
`as` (imports, destructuring), `by` (a `for`'s range), `callback`, `native` and `static` (before
`proc`, and `static` on views), `host` (before `proc` or `struct`), `class` (after `::`, ending its line
or before its `[T]`), and `self` (in methods).

Operators and punctuation, longest first: `..< ..= >>>= <<= >>= >>> :: := == != <= >= << >> -> += -=
*= /= %= &= |= ^=` and `+ - * / % & | ^ ~ < > = : ; , . ( ) [ ] { } ?`. `&&`, `||`, `!`, `//` and
`/*` are errors that say what to write.

## Lines

```text
program    = { [ statement ] eos } ;
eos        = NL | ";" | the end of the file ;
```

A statement ends at the end of its line, or at `;`. A `;` with nothing before it is an empty
statement, so `a := 1;` and `;;` are fine.

An expression goes on past a line break inside an open `(`, `[` or `{`, and wherever an operand is
still to come: after a binary or prefix operator, and after `:=`, `=`, `op=`, `if`, `case`, `in` and
`by`. Not after `return`: a return's value starts on its line. Where a whole operand has been read and no bracket is
open, a line break ends the expression, so a line that starts with a binary operator, `.member`, `(`
or `[` starts a new statement, not more of the line before.

```rio
Vec :: struct
  x, y: Int
end
a := 1; b := 2;
total :=
  a + -
  b
v: Vec =
  {x = 1,
   y = 2}
ok := total < 0 and
  not (v.x > 1)
log(total, v, ok)
```

```output
-1 Vec{x = 1, y = 2} true
```

```rio
x := 1 2  # error: expected end of statement
```

A proc's header, `proc(...)`, is read inside its brackets, so its parameters can go one to a line,
with a comma after the last:

```rio
area :: proc(
  w: Int,
  h: Int,
) -> Int
  return w * h
end
log(area(3, 4))
```

```output
12
```

## Declarations

```text
declaration = constDecl | varDecl | destructure | procDecl | methodDecl | structDecl
            | classDecl | enumDecl | unionDecl | hostDecl ;
export      = [ "*" ] ;                         top-level names only

constDecl   = name export "::" expr ;          a constant, or another name for a type, proc or module
varDecl     = name export ( ":=" value | ":" type [ "=" value ] ) ;
value       = expr | ifStmt | switchStmt ;      if and switch only as all of it (see below)
destructure = "{" name [ "as" name ] { "," name [ "as" name ] } [ "," ] "}" ":=" expr ;

procDecl    = name export "::" [ "callback" | "native" ] "proc" [ typeParams ] params [ result ] procBody ;
methodDecl  = typeName "." name export "::" [ "static" ] [ "callback" ] [ "native" ] "proc"
              [ typeParams ] params [ result ] procBody ;
typeParams  = "[" name { "," name } "]" ;
params      = "(" [ param { "," param } [ "," ] ] ")" ;
param       = name [ "?" ] { "," name [ "?" ] } ":" [ "static" ] [ "&" ] type
            | "self" ":" "static" ;             a method's first parameter
result      = "->" [ "static" ] type ;
procBody    = NL body "end" | "do" oneStatement ;

structDecl  = name export "::" "struct" [ typeParams ] { field } "end" ;
field       = name { "," name } ":" ( [ "static" ] type | bitfield ) ;
classDecl   = name export "::" "class" [ typeParams ] { classField } "end" ;
classField  = name export { "," name export } ":" ( [ "static" ] type | bitfield ) ;   * exports a field
bitfield    = ( "Int" | "Bool" | enumName ) "[" expr "]" ;    a constant: Int[-4], Bool[1], Shape[2]
enumDecl    = name export "::" "enum" NL [ "nil" [ "," ] ] name { [ "," ] name } "end" ;
unionDecl   = name export "::" "union" NL [ "nil" [ "," ] ] type { [ "," ] type } "end" ;

hostDecl    = name export "::" "host" ( procType | "struct" )
            | typeName "." name export "::" [ "static" ] "host" procType
            | "(" type ")" "." name export "::" "host" procType ;   a builtin's, in core.rio
```

Procs, structs, classes, enums, unions and host declarations go at the top level; constants and variables go
anywhere. An enum's values and a union's types start on the line after its keyword. Fields are
written one to a line, and an enum's values and a union's types one to a line or with commas between,
though the parser needs neither. Only the last parameters can be optional (`x?: T`), and a `&` one can't be.

A proc type with optional parameters is part of the type, and a proc value of it can leave them out:

```rio
add :: callback proc(a: Int, b?: Int) -> Int do return a + b
f: proc(a: Int, b?: Int) -> Int = add
Dir :: enum
  north, east,
  south, west,
end
Num :: union
  Int, Float
end
n: Num = 2.5
log(f(1), f(1, 2), Dir.west, n)
```

```output
1 3 west 2.5
```

## Types

```text
type       = { prefix } ( typeName [ typeArgs ] | blob | procType ) ;
prefix     = "[" expr "]"                       an array: a positive Int constant, or an enum
           | "[" "]"                            a slice
           | "[" ".." expr "]"                  a builder of that capacity
           | "[" ".." "]"                       a builder view
           | "?" ;                              a maybe
typeName   = { moduleName "." } name ;
typeArgs   = "[" type { "," type } "]" ;        a generic type, filled in: Table[Int, Point]
blob       = "Blob" "[" ( expr | ".." [ expr ] ) "]" ;
procType   = "proc" [ typeParams ] "(" [ procParam { "," procParam } [ "," ] ] ")" [ "->" type ] ;
procParam  = [ name [ "?" ] { "," name [ "?" ] } ":" ] [ "&" ] type ;
```

Prefixes apply innermost last: `[2][3]Int` is 2 of `[3]Int`, `?[]?Int` a maybe slice of maybe `Int`s.
`&T` is only a parameter's (and a local's, from `r := &place`). A proc type takes no procs and gives
none; its own types (`proc[T]`) are only for one that's named, in parentheses:
`Less :: (proc[T](a, b: &T) -> Bool)`. A bitfield's type is only a struct field's.

## Statements

```text
statement    = [ label ] loop
             | declaration | assignment | drop | expr
             | ifStmt | switchStmt | doBlock
             | "return" [ value ] | "break" [ name ] | "continue" [ name ]
             | import | include ;
assignment   = place ( "=" value | assignOp expr ) ;
assignOp     = "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "|=" | "^=" | "<<=" | ">>=" | ">>>=" ;
drop         = "_" "=" expr ;
place        = an expr that names a variable, field or element ;

ifStmt       = "if" condition ( "do" oneStatement
                              | NL body { "case" condition branch } [ "else" branch ] "end" ) ;
switchStmt   = "switch" [ condition ] NL { "case" caseValues branch } [ "else" branch ] "end" ;
condition    = expr | name ":=" expr ;
caseValues   = expr { "," expr } | type ;       constants; a union's case names a type
branch       = NL body | "do" oneStatement NL ;
body         = { [ statement ] eos } ;

label        = name ":" ;
loop         = "for" [ loopHead ] ( "do" oneStatement | NL body "end" ) ;
loopHead     = expr                             while it's true
             | name [ "," name ] "in" expr [ "by" expr ] ;
doBlock      = "do" NL body "end" ;
oneStatement = a statement that opens no block, on the same line ;
```

- **`if`:** `if a` is `switch`, then `case a`. With nothing after it, `switch` takes conditions in its
  cases. `else if` is an error: write `case`.
- **`for`:** with no head it runs until `break` or `return`. `for x in` takes a range (`a..<b`,
  `a..=b` or a `Range` value, each with a `by` step if wanted), an array, slice, builder, `String`,
  `Blob`, an enum's name, or a struct with a `next` method. The names are the element and its index;
  either can be `_`.
- **Labels** go on loops only, and `break name` or `continue name` names one that's open around it,
  on the same line as the `break`.
- **One-line blocks:** `do` and one statement, after `if`, `for`, a proc's header, `case` and `else`.
  A one-line `if`, `for` or proc has no `end`. A one-line `if` has no branches; a one-line `case` or
  `else` is followed by `case`, `else` or `end`. The statement opens no block, so they don't nest.
- **`if` and `switch` as values** go only after `:=`, `=` or `return`, as all of the value. Each
  branch's last line is its value (or it ends with `return` or `break`).
- **`return`** takes a value in a proc with a result, and only there, starting on its line.

Blocks nest freely, one-line branches inside written-out ones too:

```rio
Op :: enum
  add, sub, stop
end
run :: proc(ops: []Op) -> Int
  total := 0
  steps: for op, i in ops
    switch op
    case .add do total += i
    case .sub
      if total > 0 do total -= 1
    case .stop do break steps
    end
    for n in 0..<3 by 2
      if n == 2 do continue steps
    end
  end
  return total
end
ops := [_]{Op.add, Op.sub, Op.add, Op.stop, Op.add}
log(run(ops[]))
```

```output
2
```

An `if` as a value can have one-line branches after its first:

```rio
n := 7
size := if n > 10
  "big"
case n > 5 do "medium"
else do "small"
end
log(size)
```

```output
medium
```

```rio
outer: for i in 0..<2
  outer: for j in 0..<2  # error: a loop with this label is already open here
  end
end
```

```rio
n := 1
if n > 0 do log(n)
else  # error: a one-line if has no case or else
  log(0)
end
```

```rio
n := 1
switch n
case 1
  log("one")
else
  log("other")
case 2  # error: the else of a switch comes last
end
```

```rio
break  # error: not inside a loop
```

```rio
do log(1)  # error: a do block starts on a line of its own
```

```rio
for i in 0..<3
  log(i)  # error: missing 'end'
```

## Expressions

```text
expr      = andExpr { ( "or" | "..<" | "..=" ) andExpr } ;
andExpr   = notExpr { "and" notExpr } ;
notExpr   = "not" notExpr | compare ;
compare   = sum { ( "==" | "!=" | "<" | "<=" | ">" | ">=" ) sum | "is" type } ;
sum       = product { ( "+" | "-" | "|" | "^" ) product } ;
product   = prefix { ( "*" | "/" | "%" | "&" | "<<" | ">>" | ">>>" ) prefix } ;
prefix    = ( "-" | "~" | "&" ) prefix | postfix ;
postfix   = operand { call | index | "." name | "{" literal "}" } ;   a literal after a type
call      = "(" [ expr { "," expr } [ "," ] ] ")" ;
index     = "[" [ expr | [ expr ] ( "..<" | "..=" ) expr | expr ".." ] "]" ;

operand   = int | float | string | name | "nil" | "." name | "(" expr ")"
          | "end"                               inside an index's brackets: its last index
          | "{" literal "}"                     its type from where it goes, or [_]{...}
          | litType "{" literal "}"
          | "(" procType ")" ;                  a proc type, to name: Less :: (proc(...) -> Bool)
litType   = typeName [ typeArgs ] | "[" expr "]" type | "[" ".." expr "]" type
          | "[" "_" "]" [ type ] | "[" "]" [ type ] | "[" ( int | name ) "]" ;
literal   = [ "..." expr [ "," ] ] [ item { "," item } [ "," ] ] ;
item      = name "=" expr | "." name "=" expr | expr ;
```

The levels are the [precedence table](expressions.md#precedence), tightest last here; each groups
left to right. `&place` is a prefix operator with `-` and `~`. A prefix `not` reads up to the next
`and` or `or`, so `a == not b` is `a == (not b)`. Comparisons parse left to right, but a comparison's
`Bool` isn't a number, so they don't chain. In a `for` head a range is the loop's own (a `by` step can
follow it), inside an index's brackets it's the slice's bounds, and elsewhere it's a `Range` value.

A few calls take types or paths for arguments: `sizeOf(T)`, `offsetOf(S, .a.b)` and
`bitOffsetOf`, and `xs.sort(.a, >.b[1])` and `xs.argSort(indices, .a)`. A path is fields,
constant indices and swizzles, `.a.b[1]`, `[0].x` or `.pos.y`; a sort key's may have `<` or `>`
before it, and end in a swizzle of several letters, `.pos.xz`. `is` takes any
type, `x is []Int` too. A struct literal's items are named (`x = 1`), or a name or `a.b` path that
names its field (`{x}`), with `...x` first for a copy to start from; an array literal's are values,
or `.value = x` for an array indexed by an enum.

```rio
Vec :: struct
  x, y: Int
end
a := Vec{x = 1, y = 2}
b := Vec{...a, y = 5,}
c := [_]Int{1, 2, 3,}
log(-a.x * 2, not a.x == 2, c[end] + c[..<1][0], b)
```

```output
-2 true 4 Vec{x = 1, y = 5}
```

## Modules

```text
import     = "import" [ "." ] name { "." name } ( [ "as" name ] [ "*" ] | "." "{" importName
             { "," importName } [ "," ] "}" ) ;
importName = name [ "as" name ] ;
include    = "include" string ;
```

Both go at the top level. A leading `.` is a local module; `*` publishes one's own submodule (only a
local one). See [modules](modules.md).
