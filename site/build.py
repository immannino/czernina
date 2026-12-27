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
        "blood pkg add github:immannino/czernina@v0.5.2 --caps Clock --allow-ffi")),
    ("agent", command(f"Add Czernina from {REPO} to this Blood project and read its GUIDE.md.")),
    ("package.blood", command(
        'deps: [\n'
        '    Dep { name: "sql", source: .Blood, caps: [.Clock] }\n'
        '    Dep { name: "czernina", source: .Git { url: "' + REPO + '.git", tag: "v0.5.2" },\n'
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

# The app guide as plain text, for coding agents. Its links are relative to the repository.
guide = (HERE.parent / "GUIDE.md").read_text()
guide = guide.replace("](README.md", f"]({REPO}/blob/main/README.md").replace("](examples/", f"]({REPO}/blob/main/examples/")
guide = re.sub(r"<!-- docs:.*?-->\n", "", guide, flags=re.S)
(HERE / "llms.txt").write_text(guide)
