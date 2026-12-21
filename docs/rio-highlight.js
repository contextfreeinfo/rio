// Rio's code in the docs, colored as Rio colors it (rio_highlight, src/fmt.c: the REPL's, and Rinc's Edit
// and console alike): its words, types (a capital first), calls (a name right before "("), numbers,
// strings and characters, and comments, a line at a time (a string left open ends with its line). Each
// ```rio block (the book's own highlighting doesn't know Rio, so it's left plain, and colored here), in
// highlight.js's class names, so each of the book's themes colors it. The tutorials and Rinc's docs take
// this file too (as their additional-js). rioHighlight.kinds(line) is each character's kind, as
// rio fmt -k gives each byte's (tests/dochighlight.py checks every ```rio block in the docs against it)
(() => {
  const WORDS = new Set(["proc", "struct", "if", "else", "for", "in", "end", "return", "break", "continue", "import", "include",
    "enum", "union", "switch", "case", "is", "nil", "and", "or", "not", "do", "true", "false"]); // (rio_hlWords)
  const NUMBER = /^[0-9]([eE][-+](?=[0-9])|\.(?=[0-9])|[0-9A-Za-z_])*/ /* (a digit, and on through letters and digits, as Rio's: 0x1F, 1_000, 1.5e-3, 0X1F too, its error said elsewhere) */, NAME = /^[A-Za-z_][A-Za-z0-9_]*/;
  const CLASS = { k: "keyword", t: "built_in", f: "title", n: "number", s: "string", "#": "comment" }; // (c, p: plain)
  // a line's tokens: [kind, text], its kinds as rio fmt -k's letters (" " between tokens)
  const tokens = line => {
    const out = [];
    let i = 0;
    while (i < line.length) {
      const c = line[i], rest = line.slice(i);
      let m, kind, n = 1;
      if (c === " " || c === "\t") kind = " ";
      else if (c === "#") { kind = "#"; n = rest.length; }
      else if (c === '"' || c === "'") { // (to its closing quote, or the line's end)
        let j = i + 1;
        while (j < line.length && line[j] !== c) j += line[j] === "\\" ? 2 : 1;
        kind = "s"; n = Math.min(j + 1, line.length) - i;
      } else if ((m = NUMBER.exec(rest))) { kind = "n"; n = m[0].length; }
      else if ((m = NAME.exec(rest))) {
        n = m[0].length;
        kind = WORDS.has(m[0]) ? "k" : c >= "A" && c <= "Z" ? "t" : line[i + n] === "(" ? "f" : "c";
      } else kind = "p";
      out.push([kind, line.slice(i, i + n)]);
      i += n;
    }
    return out;
  };
  const kinds = line => tokens(line).map(([k, s]) => k.repeat(s.length)).join("");
  const esc = s => s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
  const colorLine = line => tokens(line).map(([k, s]) => CLASS[k] ? `<span class="hljs-${CLASS[k]}">${esc(s)}</span>` : esc(s)).join("");
  self.rioHighlight = { kinds };
  const color = () => document.querySelectorAll("code.language-rio").forEach(block => {
    block.innerHTML = block.textContent.split("\n").map(colorLine).join("\n");
    block.classList.add("hljs");
  });
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", color); else color();
})();
