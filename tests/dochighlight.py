"""The docs' Rio colored as Rio colors it: every ```rio block in docs/ (and in any other folders given: Rinc's
docs, Studio's tutorials), each line's kinds from docs/rio-highlight.js (run in node, as the books run it)
the same as rio_highlight's (rio fmt -k), a letter a byte. Without node, skipped (77).

  python3 tests/dochighlight.py path/to/rio [more/docs ...]"""
import json, os, re, shutil, subprocess, sys, tempfile

here = os.path.dirname(os.path.abspath(__file__))
rio = os.path.abspath(sys.argv[1])
tops = [os.path.join(here, '..', 'docs')] + [os.path.abspath(a) for a in sys.argv[2:]]
node = shutil.which('node')
if not node: print('no node: skipped'); sys.exit(77)

lines, where = [], []
for top in tops:
  for d, _, fs in sorted(os.walk(top)):
    for f in sorted(fs):
      if not f.endswith('.md'): continue
      path = os.path.join(d, f)
      block = None
      for n, line in enumerate(open(path, encoding='utf-8').read().split('\n'), 1):
        m = re.match(r'^(\s*)```(\w*)', line)
        if m and block is None: block = (m.group(2), len(m.group(1))); continue
        if m and block is not None: block = None; continue
        if block and block[0] == 'rio':
          lines.append(line[block[1]:] if line[:block[1]].strip() == '' else line) # (a fence indented in a list: its indent off)
          where.append('%s:%d' % (os.path.relpath(path, top), n))
src = '\n'.join(lines) + '\n'
work = tempfile.mkdtemp()
try:
  path = os.path.join(work, 'all.rio')
  open(path, 'w', encoding='utf-8', newline='\n').write(src)
  r = subprocess.run([rio, 'fmt', '-k', path], capture_output=True)
  if r.returncode: sys.exit('FAIL rio fmt -k: ' + r.stderr.decode(errors='replace'))
  theirs = r.stdout.decode('ascii').split('\n')[:len(lines)]
  runner = r"""
const vm = require("node:vm"), fs = require("node:fs");
const ctx = { document: { readyState: "complete", querySelectorAll: () => [] } };
ctx.self = ctx;
vm.runInNewContext(fs.readFileSync(process.argv[1], "utf8"), ctx);
const lines = JSON.parse(fs.readFileSync(process.argv[2], "utf8"));
// (each character's kind, once for each of its bytes in UTF-8, as rio counts them)
console.log(JSON.stringify(lines.map(l => [...ctx.rioHighlight.kinds(l)].map((k, i) => k.repeat(Buffer.byteLength(l[i]))).join(""))));
"""
  linesFile = os.path.join(work, 'lines.json')
  open(linesFile, 'w', encoding='utf-8').write(json.dumps(lines))
  r = subprocess.run([node, '-e', runner, os.path.join(here, '..', 'docs', 'rio-highlight.js'), linesFile], capture_output=True, text=True)
  if r.returncode: sys.exit('FAIL node: ' + r.stderr)
  mine = json.loads(r.stdout)
finally:
  shutil.rmtree(work, ignore_errors=True)
bad = [i for i in range(len(lines)) if mine[i].rstrip() != theirs[i].rstrip()]
for i in bad[:10]:
  print('FAIL %s\n  %s\n  %s rio\n  %s rio-highlight.js' % (where[i], lines[i], theirs[i], mine[i]))
if bad: sys.exit('%d of %d lines colored otherwise' % (len(bad), len(lines)))
print('all %d lines of the docs\' Rio colored as Rio colors them' % len(lines))
