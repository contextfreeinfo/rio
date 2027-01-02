# The CLI's module os

The `rio` command has a module of its own, `os`, for programs it runs: the program's arguments and
environment, text in and out, files and folders, running other programs, and time. A program imports it
(it isn't there unless it does), and it's in the REPL, and in a program's C (`rio -c`), too. It's the
command's, not Rio's: Rio as a library, riocore, has no `os`, and a host that embeds Rio has modules of
its own (Rinc's `pc`). `src/os/os.rio` declares it, and each proc says what it does there; `src/os/os.h` has
them in C. All of it is in `src/os`, apart from Rio itself.

```rio
import os

text: Blob[..256]
wrote := os.fileWrite("os-example.txt", "one\ntwo\n")
read := os.fileRead("os-example.txt", text)
os.write(text.asString())
log(wrote, read, text.len(), os.fileDelete("os-example.txt"), os.fileKind("os-example.txt") == .none)
```

```output
one
two
true true 8 true true
```

What a proc reads goes into a byte builder it's given, a `Blob[..]`: it's emptied, then filled with as
much as fits, so its `len()` is how much. The proc says `true` when all of it fit, and `false` when it
didn't, or there's nothing to read: `arg` past the last argument, `env` of a variable not set,
`fileRead` of a file that can't be read, `dir` of a folder that can't be listed (the builder is left
empty). `os.readLine` says an `os.LineRead` instead. What a proc does (`fileWrite`, `envSet`, `cwdSet`
...) says `true` when it's done, and `false` when it couldn't be. `fileSize` says a `?Int`, `nil` when
there's no file there, and `fileKind` an `os.FileKind`: `.none`, `.file` or `.folder`. Paths are as
the system takes them; on Windows, `/` works as `\` does.

Most callers only need `true` or `false`. One that wants to know whether a `false` was cut, say to try
a bigger builder, asks: the builder filled, `out.len() == out.cap()`, says the read was cut (a file, an
argument, a variable, the current folder, the date), and for a file `os.fileSize(path)` says how big
a builder it needs. `dir` puts in whole lines only, so its builder may not fill: `os.fileKind(path) ==
.folder` says the folder is there, so its `false` was cut. A folder's entries are its lines: each ends
`\n`, so counting them counts its entries.

| procs | |
|---|---|
| `argCount`, `arg`, `env`, `envSet`, `exit` | the program's arguments (`rio tool.rio a b`: `a` and `b`), its environment, and its end, with an exit code |
| `write`, `writeErr`, `readLine`, `readAll` | text out (as it is: `log` adds spaces and a line break) and in |
| `fileRead`, `fileWrite`, `fileAppend`, `fileSize`, `fileKind`, `fileDelete`, `fileRename` | files (and empty folders, deleted) |
| `dir`, `dirMake`, `cwd`, `cwdSet` | folders: a folder's entries (`d name` and `f name` lines, folders first, by name), a new one, the current one |
| `run` | another program, with its arguments as they are (no shell, unless asked for), waited for: its exit code, and what it writes (`RunOptions`) |
| `clock`, `time`, `date`, `sleep` | the processor's time used, seconds since the start, the date and time here, and a pause |

`os.run` runs a program with a list of arguments, each passed just as it is: there's no shell
between, so nothing needs quoting, and nothing in an argument can run another command. `RunOptions`,
left out by default, keeps what it writes (`out`), standard error too (`errorsToo`), or hands
`args[0]` to the system's shell as a command line (`shell`: then its pipes and redirects work, and
its quoting is the command line's to get right):

```rio fragment
import os

log(os.run({"git", "status"})[0])           # its exit code (-1: it couldn't run)
buf: Blob[4096]
r := os.run({"git", "log", "-1"}, {out = buf[]})
log(buf[0..<min(r[1], buf.len())].asString())
```

`os.readLine(line)` reads the next line of standard input into `line`, a byte builder, without its
line break (`\n`, or `\r\n`), and says what it read, an `os.LineRead`: `.line`, a whole line; `.cut`, as
much of the line as fit, the builder full, with the rest of the line left for the next read; or
`.ended`, nothing, at the end of the input. So a loop reads every line, long ones in pieces:

```rio fragment
import os

line: Blob[..80]
for
  r := os.readLine(line)
  if r == .ended do break
  log(line[], r == .cut)   # a piece of a longer line: true
end
```

It takes no prompt: write one first, with `os.write`. At a terminal it's edited as it's typed, as the
REPL's lines are, with what `os.write` wrote on its line before it as its prompt: the arrows, Home and End, Ctrl+Left and Right (or Alt+B and F) by words, Backspace,
Delete, Ctrl+K and Ctrl+U (cutting to the end or the start), Ctrl+W (a word back), Ctrl+Y (what was
cut, back), and Up and Down (or Ctrl+P and N) for the lines typed before. Ctrl+D on an empty line is the
end of the input (`.ended`), and Ctrl+C stops the program, as it does anywhere. Reading from a pipe or a
file, it reads a line as it comes.

A view into a builder is the builder's bytes as they are now: building two paths in the same builder,
the first view shows the second path. Give each its own builder:

```rio
import os

a: Blob[..64]
b: Blob[..64]
_ = a.pushAll("os-old.txt")
_ = b.pushAll("os-new.txt")
from := a[0..<a.len()].asString()
to := b[0..<b.len()].asString()
log(os.fileWrite(from, "x"), os.fileRename(from, to), os.fileKind(from) == .none, os.fileKind(to) == .file, os.fileDelete(to))
```

```output
true true true true true
```
