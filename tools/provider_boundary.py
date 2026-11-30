"""Checks that main/ talks to providers/ only through main/provider.h.

    python tools/provider_boundary.py            # list findings
    python tools/provider_boundary.py --strict   # exit 1 if any found
"""
import re
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROVIDERS = ROOT / "providers"
CORE = [ROOT / "main"]
CORE_EXT = {".cpp", ".h", ".c", ".html"}

names = sorted(p.name for p in PROVIDERS.iterdir() if p.is_dir())
headers = sorted({h.name for n in names for h in (PROVIDERS / n).glob("*.h")})
namespaces = set()
for n in names:
    for h in (PROVIDERS / n).glob("*.h"):
        namespaces |= set(re.findall(r"^namespace\s+(\w+)\s*\{", h.read_text(encoding="utf-8"), re.M))
namespaces.discard("provider")

rules = [
    ("header", re.compile(r'#include\s+"(%s)"' % "|".join(map(re.escape, headers)))),
    ("namespace", re.compile(r"\b(%s)::" % "|".join(sorted(namespaces)))),
    ("build flag", re.compile(r"\b(THEPUK_(?:%s))\b" % "|".join(n.upper() for n in names))),
    ("id string", re.compile(r'"(%s)"' % "|".join(names))),
]

found = []
for base in CORE:
    for f in sorted(base.rglob("*")):
        if f.suffix not in CORE_EXT or "fonts" in f.parts:
            continue
        for i, line in enumerate(f.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if f.suffix != ".html":
                line = re.sub(r"//.*$", "", line)
            for kind, rx in rules:
                for m in rx.finditer(line):
                    found.append((f.relative_to(ROOT).as_posix(), i, kind, m.group(1)))

for path, line, kind, what in found:
    print(f"{path}:{line}: {kind} {what}")
by_kind = Counter(k for _, _, k, _ in found)
by_file = Counter(p for p, _, _, _ in found)
print(f"\n{len(found)} places in {len(by_file)} files: " + ", ".join(f"{n} {k}" for k, n in by_kind.most_common()))
for p, n in by_file.most_common():
    print(f"  {n:4d}  {p}")
sys.exit(1 if found and "--strict" in sys.argv else 0)
