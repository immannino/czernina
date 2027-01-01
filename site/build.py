"""Build index.html. Code samples come straight from ../examples, so they cannot drift.

    python3 site/build.py

The terminal output shown under each sample is copied from a real run; rerun the examples and
update `EXAMPLES` if they change.
"""

import html
import pathlib
import re

HERE = pathlib.Path(__file__).resolve().parent
REPO = "https://github.com/immannino/czernina"

EXAMPLES = [
    ("quickstart", "quickstart", "rows into structs, with a bound parameter.",
     "Gdańsk: 187500\nKraków: 187250"),
    ("analytics", "csv → parquet", "SQL straight over a CSV file. no import step.",
     "pierogi: 9 portions, 220.50\nczernina: 8 portions, 168.00\nżurek: 3 portions, 54.00\n"
     "wrote 3 rows to by_dish.parquet"),
    ("ledger", "transactions", "a database file, a migration, and a transfer that rolls back.",
     "applied 1 migration(s)\nrefused: Constraint Error: CHECK constraint failed on table "
     "\"accounts\" with expression CHECK((balance >= 0))\nAda: 70\nGrace: 80"),
    ("errors", "errors", "match on sql.Error, then read what DuckDB said.",
     "ok, 1 row(s)\nunique violation: Constraint Error: Duplicate key \"name: Mallory\" violates "
     "primary key constraint.\nbad SQL: Catalog Error: Table with name geese does not exist!"),
]

TOKEN = re.compile(
    r'(?P<c>//[^\n]*)'
    r'|(?P<s>"""[\s\S]*?"""|sql"(?:\\.|[^"\\])*"|"(?:\\.|[^"\\\n])*")'
    r'|(?P<a>@[\w.]+)'
    r'|(?P<k>\b(?:namespace|struct|pub|fn|needs|fails|provide|let|for|in|if|match|try|catch|mut)\b)'
    r'|(?P<t>\b(?:str|i64|u64|u8|Vec|Result|sql\.\w*[A-Z]\w*)\b)'
    r'|(?P<n>\b\d[\d_]*\b)'
)


def highlight(code):
    out, at = [], 0
    for m in TOKEN.finditer(code):
        out.append(html.escape(code[at:m.start()], quote=False))
        out.append(f'<span class="{m.lastgroup}">{html.escape(m.group(), quote=False)}</span>')
        at = m.end()
    out.append(html.escape(code[at:], quote=False))
    return "".join(out)


def tabs(group, items):
    """items: (label, panel_html). Returns a tab list followed by its panels."""
    buttons, panels = [], []
    for i, (label, body) in enumerate(items):
        on = i == 0
        buttons.append(
            f'<button role="tab" id="{group}-t{i}" aria-controls="{group}-p{i}" '
            f'aria-selected="{str(on).lower()}" tabindex="{0 if on else -1}">{label}</button>')
        panels.append(
            f'<div role="tabpanel" id="{group}-p{i}" aria-labelledby="{group}-t{i}"'
            f'{"" if on else " hidden"}>{body}</div>')
    return f'<div class="tabs" role="tablist">{"".join(buttons)}</div>{"".join(panels)}'


def command(text):
    return (f'<div class="cmd"><pre><code>{html.escape(text, quote=False)}</code></pre>'
            '<button class="copy" type="button">copy</button></div>')


def example(name, blurb, output):
    source = (HERE.parent / "examples" / f"{name}.blood").read_text()
    # The header comment says how to run the file; the page says that itself.
    source = re.sub(r"\A(///[^\n]*\n)+", "", source).rstrip()
    return (f'<p class="lead">{blurb} <b>▸ blood run {name}.main</b></p>'
            f'<pre class="code"><code>{highlight(source)}</code></pre>'
            f'<pre class="out" aria-label="output"><code>{html.escape(output, quote=False)}</code></pre>')


INSTALL = tabs("install", [
    ("terminal", command(
        "brew install duckdb\n"
        "blood pkg add sql --caps Clock\n"
        "blood pkg add github:immannino/czernina@v0.10.0 --caps Clock --allow-ffi")),
    ("agent", command(f"Add Czernina from {REPO} to this Blood project and read its GUIDE.md.")),
    ("package.blood", command(
        'deps: [\n'
        '    Dep { name: "sql", source: .Blood, caps: [.Clock] }\n'
        '    Dep { name: "czernina", source: .Git { url: "' + REPO + '.git", tag: "v0.10.0" },\n'
        '          caps: [.Clock], allow_ffi: true }\n'
        ']')),
])

SAMPLES = tabs("ex", [(label, example(name, blurb, out)) for name, label, blurb, out in EXAMPLES])

page = (HERE / "template.html").read_text()
# Comments are notes for whoever edits the template, not for visitors.
page = re.sub(r"<!--[\s\S]*?-->\n?", "", page)
page = page.replace("{{INSTALL}}", INSTALL).replace("{{EXAMPLES}}", SAMPLES).replace("{{REPO}}", REPO)
(HERE / "index.html").write_text(page)
print(f"wrote {HERE / 'index.html'} ({len(page)} bytes)")

def inline(text):
    """The Markdown used in doc comments and the changelog: code, bold and links."""
    text = html.escape(text, quote=False)
    text = re.sub(r"`([^`]+)`", r"<code>\1</code>", text)
    text = re.sub(r"\*\*([^*]+)\*\*", r"<b>\1</b>", text)
    text = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r'<a href="\2">\1</a>', text)
    return re.sub(r"&lt;(https://[^&]+)&gt;", r'<a href="\1">\1</a>', text)


def blocks(markdown):
    """Paragraphs, `-` lists and `##` headings."""
    out = []
    for block in re.split(r"\n\s*\n", markdown.strip()):
        if block.startswith("## "):
            out.append(f'<h2 id="v{block[3:]}">{inline(block[3:])}</h2>')
        elif block.startswith("- "):
            items = [" ".join(item.split()) for item in re.split(r"^- ", block, flags=re.M)[1:]]
            out.append("<ul>" + "".join(f"<li>{inline(item)}</li>" for item in items) + "</ul>")
        elif not block.startswith("# "):
            out.append(f"<p>{inline(' '.join(block.split()))}</p>")
    return "".join(out)


def declarations(path):
    """(name, declaration, doc comment) for every `pub` item in a source file."""
    lines = (HERE.parent / path).read_text().splitlines()
    found, doc, i = [], [], 0
    while i < len(lines):
        line = lines[i]
        if line.startswith("///"):
            doc.append(line[4:])
        elif line.startswith("pub "):
            name = re.match(r"pub (?:shareable )?(?:extern )?(?:fn|struct|service|layer) (\w+)", line)[1]
            end = i
            if re.match(r"pub (struct|service) ", line):
                while lines[end] != "}":
                    end += 1
                code = lines[i:end + 1]
            else:
                while not lines[end].endswith("{"):
                    end += 1
                code = lines[i:end] + [lines[end][:-1].rstrip()]
            found.append((name, "\n".join(code), "\n".join(doc)))
            doc, i = [], end
        elif not line.startswith("@"):
            doc = []
        i += 1
    return found


def subpage(filename, title, intro, body):
    """A page with the front page's style, header and footer."""
    style = re.search(r"<style>[\s\S]*?</style>", page)[0]
    footer = re.search(r"<footer>[\s\S]*?</footer>", page)[0]
    (HERE / filename).write_text(
        '<!doctype html>\n<html lang="en">\n<head>\n<meta charset="utf-8">\n'
        '<meta name="viewport" content="width=device-width,initial-scale=1">\n'
        f'<title>Czernina: {title}</title>\n<link rel="icon" href="favicon.svg">\n{style}\n'
        '<style>.doc { max-width: 860px; padding-top: 40px; } .doc h2 { margin-top: 48px; text-transform: none; }\n'
        '.doc code { color: var(--yellow); } .doc pre code, .doc h2 code { color: inherit; }\n'
        '.doc .code { border-bottom: 1px solid var(--line); border-radius: 12px; }</style>\n</head>\n<body>\n'
        '<div class="wrap">\n<header>\n  <a href="./">home</a>\n  <a href="api.html">api</a>\n'
        f'  <a href="changelog.html">changelog</a>\n  <a href="{REPO}">github ↗</a>\n</header>\n'
        f'<main class="doc">\n<h1>{title}</h1>\n<p class="note">{intro}</p>\n{body}\n</main>\n'
        f'{footer}\n</div>\n</body>\n</html>\n')


items = [item for source in ("layer.blood", "stream.blood", "ffi.blood") for item in declarations(source)]
reference = "".join(
    f'<h2 id="{name}">{name}</h2><pre class="code"><code>{highlight(code)}</code></pre>{blocks(doc)}'
    for name, code, doc in items if name != "Sys")
reference += ('<h2 id="Sys">Sys</h2><p>The native bindings. Provide <code>czernina.Sys</code> '
              'around a database layer; its operations are private.</p>')
index = " · ".join(f'<a href="#{name}">{name}</a>' for name in [n for n, _, _ in items if n != "Sys"] + ["Sys"])
subpage("api.html", "API reference",
        f'Everything is in the <code>czernina</code> namespace. Queries go through Blood\'s <code>sql</code> '
        f'package. For whole programs see <a href="llms.txt">the guide</a>.<br>{index}', reference)
subpage("changelog.html", "Changelog", "Newest first.", blocks((HERE.parent / "CHANGELOG.md").read_text()))

# The app guide as plain text, for coding agents. Its links are relative to the repository.
guide = (HERE.parent / "GUIDE.md").read_text()
guide = guide.replace("](README.md", f"]({REPO}/blob/main/README.md")
guide = re.sub(r"<!-- docs:.*?-->\n", "", guide, flags=re.S)
(HERE / "llms.txt").write_text(guide)
