# Builders and text

Rio never allocates memory while running, so builders have a fixed capacity, and a length that changes.
`[..N]T` holds up to N:

```rio
Enemy :: struct
  x, hp: Int
end
enemies: [..64]Enemy
for i in 0..<3
  _ = enemies.push({x = i * 10, hp = 3})
end
for e in enemies
  e.hp -= 1
end
enemies.swapRemove(0)       # quick: the last one takes its place
log(enemies.len(), enemies[0].x, enemies.cap())
```

```output
2 20 64
```

`push` gives `false` when the builder is full, and changes nothing. A proc that adds to a builder
takes a builder view, `[..]T`, that pushes into the caller's builder:

```rio
spawn :: proc(out: [..]Int, n: Int)
  for i in 0..<n
    _ = out.push(i)
  end
end
xs: [..8]Int
spawn(xs, 3)
spawn(xs, 2)
log(xs.len(), xs[4])
```

```output
5 1
```

## Building text

A builder of bytes, `Blob[..N]`, builds text. `print` appends values as `log` would show them, but
without spaces:

```rio
line: Blob[..32]
hp := 7
_ = line.print("hp: ", hp, "/", 10)
_ = line.push('!')
log(line[])
```

```output
hp: 7/10!
```

If it doesn't all fit, `print` changes nothing and gives `false`. `format` does the same, with
settings for widths, digits and bases first (see [format](../spec/builtins.md#format)):

```rio
row: Blob[..32]
_ = row.format({width = 3}, 7, 42, 100)
log(row[])
```

```output
  7 42100
```

## Reading lines

A program the `rio` command runs reads its input a line at a time with `os.readLine`, into a byte
builder: it empties the builder, fills it with the next line (without its line break), and says
`.line`, or `.cut` when the line was longer than the builder holds (the rest of it comes next), or
`.ended` at the end of the input. For a prompt, write one first:

```rio fragment
import os

name: Blob[..40]
os.write("name? ")
if os.readLine(name) == .line
  log("hello,", name[])
end
```

Its other reads, of files, folders and arguments, fill a builder the same way, and say `true` when all
of it fit, `false` when it didn't or there was nothing to read (see [module os](../guide/os.md)):

```rio fragment
import os

text: Blob[..4096]
if not os.fileRead("notes.txt", text)
  log("can't read notes.txt (or it's over 4096 bytes)")
end
```

Next: [methods, enums, unions and maybes](types.md).
