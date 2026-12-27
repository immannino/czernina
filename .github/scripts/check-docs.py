#!/usr/bin/env python3
"""Compile the `blood` blocks in the docs against this checkout, and run the complete programs.

A block that starts with `namespace` is a program: it is checked, then run, and must exit 0.
Any other block needs a comment before its fence:

    <!-- docs: skip -->          not Blood code (a line for package.blood, say)
    <!-- docs: ffi -->           code for an app that declares `ffi` in its package.blood
    <!-- docs: in               a fragment, placed where SNIPPET stands (`ffi` takes a wrapper too)
    namespace ...
        SNIPPET
    -->
"""

import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
DOCS = ["README.md", "GUIDE.md"]
BLOCK = re.compile(r"(?:<!-- docs: (?P<how>skip|ffi|in)(?P<wrap>.*?)-->\n\s*)?^ *```blood\n(?P<code>.*?)^ *```$",
                   re.S | re.M)


def package(name, ffi):
    declare = "    ffi: .Some { value: Ffi {} }\n" if ffi else ""
    return (f'Package {{\n    name: "{name}"\n{declare}    deps: [\n'
            '        Dep { name: "sql", source: .Blood, caps: [.Clock] }\n'
            # Packages the guide's programs use alongside Czernina.
            '        Dep { name: "decimal", source: .Blood }\n'
            '        Dep { name: "arrow", source: .Blood }\n'
            '        Dep { name: "czernina", source: .Path { path: ".." }, caps: [.Clock], allow_ffi: true }\n'
            '    ]\n}\n')


def main():
    work = pathlib.Path(tempfile.mkdtemp(prefix="czernina-docs-"))
    for path in ROOT.iterdir():
        if path.suffix == ".blood" and path.name != "workspace.blood" or path.name == "package.lock":
            shutil.copy(path, work)
    shutil.copytree(ROOT / "c", work / "c")

    members = {"plain": [], "ffi": []}
    failed = []
    count = 0
    for doc in DOCS:
        text = (ROOT / doc).read_text()
        for match in BLOCK.finditer(text):
            how, code = match["how"], match["code"]
            line = text.count("\n", 0, match.start("code")) + 1
            if how == "skip":
                continue
            indent = len(code) - len(code.lstrip(" "))
            code = "".join(row[indent:] if row.startswith(" " * indent) else row for row in code.splitlines(True))
            name = f"doc{count}"
            count += 1
            if match["wrap"] and match["wrap"].strip():
                code = match["wrap"].strip("\n").replace("SNIPPET", code) + "\n"
            if not code.lstrip().startswith("namespace "):
                failed.append(f"{doc}:{line}: not a program; add a `<!-- docs: ... -->` comment")
                continue
            code = re.sub(r"\A\s*namespace \w+", f"namespace {name}", code)
            members["ffi" if how == "ffi" else "plain"].append((name, f"{doc}:{line}", code))

    listed = ['"."'] + [f'"docs_{kind}"' for kind, blocks in members.items() if blocks]
    pin = re.search(r'toolchain: "(.*)"', (ROOT / "workspace.blood").read_text())[1]
    (work / "workspace.blood").write_text(
        f'Workspace {{\n    members: [{", ".join(listed)}]\n    toolchain: "{pin}"\n}}\n')

    env = dict(os.environ, PATH=f"{pathlib.Path.home()}/.blood/bin:{os.environ['PATH']}")

    def blood(folder, *args):
        return subprocess.run(["blood", *args], cwd=folder, env=env, capture_output=True, text=True, timeout=600)

    for kind, blocks in members.items():
        if not blocks:
            continue
        folder = work / f"docs_{kind}"
        folder.mkdir()
        (folder / "package.blood").write_text(package(f"docs_{kind}", kind == "ffi"))
        for name, _, code in blocks:
            (folder / f"{name}.blood").write_text(code)

    # The copied lock file does not list the extra packages.
    locked = blood(work, "pkg", "update")
    if locked.returncode:
        print(f"{locked.stdout}{locked.stderr}", file=sys.stderr)
        return 1

    for kind, blocks in members.items():
        if not blocks:
            continue
        folder = work / f"docs_{kind}"
        where = ", ".join(f"{name} is {source}" for name, source, _ in blocks)
        checked = blood(folder, "check")
        if checked.returncode:
            failed.append(f"{checked.stdout}{checked.stderr}\n({where})")
            continue
        for name, source, code in blocks:
            if not re.search(r"^pub fn main\(", code, re.M):
                continue
            ran = blood(folder, "run", f"{name}.main")
            if ran.returncode:
                failed.append(f"{source} exited {ran.returncode}:\n{ran.stdout}{ran.stderr}")
            elif "--show" in sys.argv:
                print(f"--- {source}\n{ran.stdout}", end="")

    shutil.rmtree(work)
    if failed:
        print("\n\n".join(failed), file=sys.stderr)
        return 1
    print(f"docs ok: {count} blood blocks")
    return 0


if __name__ == "__main__":
    sys.exit(main())
