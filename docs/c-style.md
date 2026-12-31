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
- Functions, variables and struct fields: `rio_camelCase` (`rio_runtimeError`, `frameStart`).
- Types: `rio_PascalCase` (`rio_Vm`, `rio_Instr`). Enum values: `rio_Type_value` (`rio_Op_add`).
- Macros and constants: `rio_ALL_CAPS` (`rio_FRAME_BIAS`, `rio_WORD`). Macro-local variables end in
  `_` so they can't clash with the code around them.
- Choose the clearest name, short or long. Short names are fine where they are conventional or the
  scope is a few lines: `i`, `j`, `k` for counters, `n` for a count, `p` for a pointer, `x` and `y`
  for two values of the same kind.
- A few short names are used the same way throughout Rio:
  - `vm`: the `rio_Vm` being compiled or run.
  - `M`: script memory as bytes (`vm->mem`).
  - `R`: the running proc's slots, which instruction operands index.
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
- A long statement breaks after an operator or a comma, and its continuation lines are indented one
  level (2 spaces) from the statement's start. Continuation lines of a header (a wrapped `if`,
  `for` or `while` condition, or a function's parameters) are indented two levels (4 spaces) so
  they don't look like the body.
- `for (;;) switch (...) {` may share a line, as the interpreter's dispatch loop does.
- Rows of similar one-line cases, such as the interpreter's handlers, stay one line each when they
  fit, so they read as a table.
