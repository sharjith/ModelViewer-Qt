#!/usr/bin/env python3
"""Lists the mutable static / global state of the desktop app (third-party code excluded).

Usage (from the repository root):  python tools/oop-audit/static_state_inventory.py > out/oop-audit/static_state.tsv

Each line: kind <TAB> file:line <TAB> declaration.  Kinds:
  file-static   `static T x` (or `thread_local`) at namespace/file scope, not const/constexpr, not a function
  local-static  the same inside a function body (excluding `static const ...`)
  member-static `static T x;` data member inside a class body in a header, not const/constexpr, not a function
  singleton     `static X& instance()` style accessors and Q_GLOBAL_STATIC
It is a line-based text scan: it over-reports a little (a static initialised from a lambda) and can miss declarations that span
several lines. Every hit is meant to be read and classified by hand, not trusted.
"""
import os
import re
import sys

ROOTS = ["src", "include"]
SKIP = ("ThirdParty",)
CONST = re.compile(r"\b(const|constexpr|constinit)\b")
FUNCTION = re.compile(r"^static\s+[\w:<>,\*&\s]+?\s*\*?&?\s*[\w:~]+\s*\(")   # `static T name(` : a function, not data


def scan(path, lines):
    found = []
    depth = 0
    for number, raw in enumerate(lines, 1):
        code = raw.split("//")[0]
        s = code.strip()
        if "Q_GLOBAL_STATIC" in s or re.search(r"static\s+[\w:]+\s*&\s*instance\s*\(", s):
            found.append(("singleton", number, s))
        data = s.startswith(("static ", "thread_local ")) and not s.startswith("static_assert")
        if data and not CONST.search(s) and not FUNCTION.match(s.split("=")[0].strip() + ("(" if "(" in s.split("=")[0] else "")):
            if depth == 0:
                kind = "file-static"
            elif path.endswith(".h"):
                kind = "member-static"
            else:
                kind = "local-static"
            if s.endswith(";") or "=" in s or s.endswith("{"):
                found.append((kind, number, s))
        depth += code.count("{") - code.count("}")
    return found


def main():
    for root in ROOTS:
        for directory, _, files in os.walk(root):
            if any(skip in directory for skip in SKIP):
                continue
            for name in files:
                if not name.endswith((".cpp", ".h")):
                    continue
                path = os.path.join(directory, name)
                text = open(path, encoding="utf-8", errors="replace").read()
                for kind, number, s in scan(path, text.splitlines()):
                    print(f"{kind}\t{path.replace(os.sep, '/')}:{number}\t{s}")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
