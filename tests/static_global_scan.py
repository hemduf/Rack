#!/usr/bin/env python3
"""Static-scan gate for mutable process-wide state (MI-15).

Scans src/ and include/ for mutable `static` / `thread_local` declarations
(const/constexpr are ignored) and compares them against
tests/static_globals_allowlist.tsv. Every hit must be allowlisted with an
isolation note; stale allowlist entries fail as well so the inventory stays
in sync with the tree.

Usage:
  python3 tests/static_global_scan.py            # verify tree
  python3 tests/static_global_scan.py --generate # rewrite allowlist inventory
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent
ALLOWLIST = ROOT / "tests" / "static_globals_allowlist.tsv"
DEFAULT_NOTE = "audited mutable global; synchronized/per-context/helper-isolated (see MULTIINSTANCE.md 3.5)"


def strip_comments(text: str) -> str:
    out = []
    i = 0
    n = len(text)
    state = 0
    while i < n:
        c = text[i]
        if state == 0:
            if c == "/" and i + 1 < n and text[i + 1] == "/":
                state = 1
                i += 2
                continue
            if c == "/" and i + 1 < n and text[i + 1] == "*":
                state = 2
                i += 2
                continue
            if c == '"':
                out.append(c)
                i += 1
                while i < n:
                    out.append(text[i])
                    if text[i] == "\\" and i + 1 < n:
                        out.append(text[i + 1])
                        i += 2
                        continue
                    if text[i] == '"':
                        i += 1
                        break
                    i += 1
                continue
            if c == "'":
                out.append(c)
                i += 1
                while i < n:
                    out.append(text[i])
                    if text[i] == "\\" and i + 1 < n:
                        out.append(text[i + 1])
                        i += 2
                        continue
                    if text[i] == "'":
                        i += 1
                        break
                    i += 1
                continue
            out.append(c)
            i += 1
        elif state == 1:
            if c == "\n":
                out.append("\n")
                state = 0
            i += 1
        else:
            if c == "*" and i + 1 < n and text[i + 1] == "/":
                state = 0
                i += 2
                continue
            if c == "\n":
                out.append("\n")
            i += 1
    return "".join(out)


PATTERN = re.compile(
    r"(?m)^[ \t]*(static[ \t]+thread_local|thread_local[ \t]+static|static|thread_local)"
    r"\s+(?!const\b)(?!constexpr\b)(?!inline\b)"
    r"([^;{}=()]*?)\b([A-Za-z_]\w*)\s*((?:\[[^\]]*\]\s*)*)(=|;|\{)"
)


def scan() -> list[tuple[str, str, str, str]]:
    hits = []
    for base in ("src", "include"):
        for path in sorted((ROOT / base).rglob("*")):
            if path.suffix not in (".cpp", ".h", ".hpp", ".mm", ".c"):
                continue
            raw = path.read_text(errors="ignore")
            text = strip_comments(raw)
            for match in PATTERN.finditer(text):
                kind_token = match.group(1)
                kind = "thread_local" if "thread_local" in kind_token else "static"
                type_part = match.group(2).strip()
                name = match.group(3)
                if not type_part:
                    continue
                if name in ("return", "if", "while", "for", "switch", "sizeof"):
                    continue
                line_start = text.rfind("\n", 0, match.start()) + 1
                line_end = text.find("\n", match.start())
                if line_end < 0:
                    line_end = len(text)
                decl = " ".join(text[line_start:line_end].split())
                rel = str(path.relative_to(ROOT))
                hits.append((rel, name, kind, decl))
    return hits


def load_allowlist() -> dict[tuple[str, str, str, str], str]:
    entries = {}
    if not ALLOWLIST.exists():
        return entries
    for raw in ALLOWLIST.read_text().splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) < 5:
            print(f"static_global_scan: malformed allowlist line: {raw}")
            continue
        path, name, kind, decl, note = parts[0], parts[1], parts[2], parts[3], parts[4]
        entries[(path, name, kind, decl)] = note
    return entries


def generate(hits: list[tuple[str, str, str, str]]) -> None:
    old = load_allowlist()
    lines = [
        "# Mutable static/thread_local globals allowlist (MI-15).",
        "# Columns: path<TAB>name<TAB>storage<TAB>normalized declaration<TAB>isolation note",
        "# New mutable globals must be added here with a concrete isolation note in MULTIINSTANCE.md.",
    ]
    for path, name, kind, decl in sorted(hits):
        note = old.get((path, name, kind, decl), DEFAULT_NOTE)
        lines.append("\t".join((path, name, kind, decl, note)))
    ALLOWLIST.write_text("\n".join(lines) + "\n")


def main() -> int:
    hits = scan()
    if len(sys.argv) > 1 and sys.argv[1] == "--generate":
        generate(hits)
        print(f"static_global_scan: wrote {len(hits)} allowlisted entries to {ALLOWLIST.relative_to(ROOT)}")
        return 0
    allowed = load_allowlist()
    unknown = [h for h in hits if h not in allowed]
    seen = set(hits)
    stale = [k for k in allowed if k not in seen]
    if unknown:
        print("static_global_scan: new mutable global(s) not in allowlist:")
        for path, name, kind, decl in unknown:
            print(f"  {path}\t{name}\t{kind}\t{decl}")
        print("Add them to tests/static_globals_allowlist.tsv with an isolation note (and MULTIINSTANCE.md 3.5).")
    if stale:
        print("static_global_scan: stale allowlist entries (update or remove):")
        for path, name, kind, decl in stale:
            print(f"  {path}\t{name}\t{kind}\t{decl}")
    if unknown or stale:
        return 1
    print(f"static global scan passed ({len(hits)} allowlisted mutable globals)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
