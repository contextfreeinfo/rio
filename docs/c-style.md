# Rio's C style

Rio's C should read easily for anyone who knows C, and ideally for anyone who knows JavaScript,
Java or Python. Clear code comes first; comments explain what the code can't say by itself.

## Comments

- Use `//` comments everywhere, headers included. Don't use `/* */`.
- Each file starts with a short header: what the file does and how it fits with the rest of Rio.
- Put a comment above each function or block whose purpose isn't obvious from its name. Say what it
  does and, more importantly, why: the reason for a check, a limit or an unusual choice.
- Write plain full sentences or clear phrases. Spell words out, and don't use shorthand only the
  author knows. Avoid asides in parentheses: make them a sentence of their own.
- Name the other files or functions a reader needs to know about, such as "see rio_codeFrames in
  internal.h".
- Keep comments brief. Don't repeat what the code already says plainly.
- A comment at the end of a line is fine for a short note about that line. Longer notes go on their
  own lines above the code.
- Mark the main parts of a long file with a section line:
  `// ---------------------------------------------------------------- errors and logging`

## Names

- Choose the best name even when it is public (declared in `rio.h` or used by Rinc): rename it in
  Rinc in the same change, and build and test both.

- Every name visible across files starts with `rio_`, so Rio can be built into any host program
  without name clashes. Static functions and file-local macros use the prefix too, so a name always
  says it is Rio's.
- Functions, variables and struct fields: camelCase, with the `rio_` prefix for functions and other
  names visible outside a function (`rio_runtimeError`, `frameStart`, `slots`).
- Types: `rio_PascalCase` (`rio_Vm`, `rio_Instr`). Enum values: `rio_Type_value` (`rio_Op_add`).
- Macros and constants: `rio_ALL_CAPS` (`rio_FRAME_BIAS`, `rio_WORD`). Macro-local variables end in
  `_` so they can't clash with the code around them.
- Capitals are for types, constants and macros only, never for run-time values: a variable or
  parameter is never `M`, `R` or `A`, since a capital reads as a constant or a macro.
- A macro's name says what it stands for, even when that makes it longer: `rio_SHORT_SLOT_A`, the
  slot named by a short instruction's operand a, not `rio_SA`.
- Choose the clearest name, short or long. Short names are fine where they are conventional or the
  scope is a few lines: `i`, `j`, `k` for counters, `n` for a count, `p` for a pointer, `x` and `y`
  for two values of the same kind. A pointer that walks text up to an end pointer says what it
  walks: `cursor` and `srcEnd`, not `p` and `e`.
- A few names are used the same way throughout Rio:
  - `vm`: the `rio_Vm` being compiled or run.
  - `mem`: script memory as bytes (`vm->mem`).
  - `slots`: the running proc's slots, which instruction operands index.
  - `ip`: the instruction being run; `pc`: an instruction's position in the code.
  - `a`, `b`, `c`, `x`: an instruction's operands, as in `rio_Instr`.
- Use the same word for the same thing in every file: a "slot" is one word of script memory, a
  "builder" is a growable list, a "proc" is a Rio function.

## Layout

- Lines are at most 100 characters.
- Indent with 2 spaces, never tabs. Files use LF line endings.
- Braces go on the same line as `if`, `for`, `while`, `switch` and the function header.
- A body may go without braces only when the whole statement fits on one line:
  `if (!n) return 0;`. Once an `if`, `else`, `for`, `while` or `do` body goes on a line of its
  own, it gets braces, even for a single statement: indentation alone isn't enough.
- Indentation follows the same rules as `rio fmt`: 2 spaces for each level, and never more than one
  or two levels at a time. Don't line continuation lines up under an opening parenthesis.
- When a call doesn't fit on one line, break after its opening parenthesis, put the arguments on
  the next lines indented one level (2 spaces), and put the closing parenthesis, with its `;` or
  `{`, on a line of its own at the statement's indent:

  ```c
  rio_setError(
    vm, rio_ErrorKind_runtime, 0, 0, 0,
    "rio is already running (called from an FFI function?)"
  );
  ```

  The same goes for everything else in brackets that wraps: a function's parameters, a struct or
  array initializer, a macro call, and the condition of an `if`, `for`, `while` or `switch`. The
  `) {` line keeps a wrapped header apart from its body, so one level is enough there too:

  ```c
  if (
    pc >= module->start && pc < module->end &&
    (uint32_t)(module->end - module->start) < smallest
  ) {
  ```

- Keep the arguments on as few lines as read well. Put one on each line only when they don't fit
  otherwise, or when a list reads better that way. C allows no comma after a call's last argument,
  so there is none.
- A wrapped initializer or enum opens with `{` on the declaration's line, puts its items on the
  next lines indented one level, ends the last item with a comma too, and closes with `};` on a
  line of its own at the declaration's indent. One item to a line is fine when the items are long
  or read better that way:

  ```c
  static const uint8_t kinds[] = {
    rio_TypeKind_void, rio_TypeKind_int, rio_TypeKind_float, rio_TypeKind_byte,
    rio_TypeKind_slice, rio_TypeKind_slice, rio_TypeKind_bool,
  };
  ```

  A list whose items come from a macro that already ends each one with a comma, such as
  `rio_OPS(rio_LABEL)`, takes no comma of its own.
- Any other long statement breaks after an operator or a comma, with the operator at the end of the
  line, and its continuation lines are indented one level (2 spaces) from the statement's start.
- Break at the most natural boundary: between a list's items (arguments, a condition's top-level
  `&&` and `||` parts, a `for` header's clauses) before breaking inside one. An item that still
  doesn't fit breaks after an operator, and its continuation lines go one more level in than its
  first line, so each item's start stands out. That includes a long string literal split into
  adjacent ones.
- A wrapped `for` header puts each clause on a line of its own:

  ```c
  for (
    i = 0;
    cursor < srcEnd && rio_PAIR_SECOND(*cursor) &&
      i < (int)(sizeof rio_operatorTokens / sizeof rio_operatorTokens[0]);
    i++
  ) {
  ```

- `for (;;) switch (...) {` may share a line, as the interpreter's dispatch loop does.
- Each statement goes on a line of its own: never `x = 1; y = 2;` on one line. A call that stands
  for a statement, such as `rio_NEXT();`, counts as one. A one-statement `if (!n) return 0;` is
  fine.
- Each case label (`case`, `default` or `rio_CASE`) goes on a line of its own; when several share
  a body, the last one carries the `{` or the one statement:

  ```c
  case rio_Op_eq:
  case rio_Op_ne: {
  ```

- A case's body (`case`, `default` or the interpreter's `rio_CASE`) that holds more than one
  statement goes in braces, starting on the label's line:

  ```c
  rio_CASE(itof) {
    slots[(int16_t)ip->a].f = (float)slots[(int16_t)ip->b].i;
    rio_NEXT();
  }
  ```
