#!/usr/bin/env python3
"""Structural check of a .usda file written by the viewer's USD exporter (research/usd/USD_RESEARCH.md, 4.4).

Text parsing only (no OpenUSD needed); .usdc files are read with `usd_spike info` instead.
Checks per file: header, upAxis, metersPerUnit, defaultPrim, meshes; per mesh: faceVertexCounts / faceVertexIndices / points consistent,
indices in range, normals / st / displayColor counts equal to the point count, extent present, triangle total.
Usage: python -I usda_check.py file.usda [more.usda ...]      Exit code 1 when any check fails.
"""
import re
import sys


def numbers(text):
    return [float(x) for x in re.findall(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?", text)]


def array_after(block, name):
    """The text of `name = [ ... ]` inside a mesh block (the first bracket pair after the name), or None."""
    m = re.search(r"\b" + re.escape(name) + r"(?:\.timeSamples)?\s*=\s*\[", block)
    if not m:
        return None
    depth, i = 0, m.end() - 1
    start = i
    while i < len(block):
        if block[i] == "[":
            depth += 1
        elif block[i] == "]":
            depth -= 1
            if depth == 0:
                return block[start + 1:i]
        i += 1
    return None


def tuples(text):
    return len(re.findall(r"\(", text))


def check(path):
    problems, info = [], []
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    if not text.startswith("#usda"):
        problems.append("does not start with '#usda' (binary or wrong file?)")
        return info, problems
    up = re.search(r'upAxis\s*=\s*"([YZ])"', text)
    mpu = re.search(r"metersPerUnit\s*=\s*([-+0-9.eE]+)", text)
    dp = re.search(r'defaultPrim\s*=\s*"([^"]+)"', text)
    info.append("upAxis=%s metersPerUnit=%s defaultPrim=%s" % (up.group(1) if up else "MISSING", mpu.group(1) if mpu else "MISSING", dp.group(1) if dp else "MISSING"))
    for name, found in (("upAxis", up), ("metersPerUnit", mpu), ("defaultPrim", dp)):
        if not found:
            problems.append("stage metadata %s missing" % name)
    if mpu and float(mpu.group(1)) <= 0:
        problems.append("metersPerUnit is not positive")

    meshes = [m for m in re.finditer(r'def Mesh "([^"]+)"', text)]
    xforms = len(re.findall(r'def Xform "', text))
    info.append("%d Xform prims, %d Mesh prims" % (xforms, len(meshes)))
    if not meshes:
        problems.append("no Mesh prim")
    total_triangles = 0
    for n, m in enumerate(meshes):
        end = meshes[n + 1].start() if n + 1 < len(meshes) else len(text)
        block = text[m.start():end]
        name = m.group(1)
        counts = array_after(block, "faceVertexCounts")
        indices = array_after(block, "faceVertexIndices")
        points = array_after(block, "points")
        if counts is None or indices is None or points is None:
            problems.append("%s: points / faceVertexCounts / faceVertexIndices missing" % name)
            continue
        c = [int(x) for x in numbers(counts)]
        idx = [int(x) for x in numbers(indices)]
        npts = tuples(points)
        if sum(c) != len(idx):
            problems.append("%s: sum of faceVertexCounts (%d) != number of indices (%d)" % (name, sum(c), len(idx)))
        if idx and (min(idx) < 0 or max(idx) >= npts):
            problems.append("%s: an index is outside 0..%d" % (name, npts - 1))
        if any(x < 3 for x in c):
            problems.append("%s: a face has fewer than 3 corners" % name)
        total_triangles += sum(max(0, x - 2) for x in c)
        for label, key in (("normals", "normals"), ("st", "primvars:st"), ("displayColor", "primvars:displayColor")):
            arr = array_after(block, key)
            if arr is None:
                continue
            k = tuples(arr)
            # the interpolation is authored in the metadata right after the array
            at = block.find(arr)
            tail = block[at + len(arr): at + len(arr) + 300]
            interp = re.search(r'interpolation\s*=\s*"(\w+)"', tail)
            mode = interp.group(1) if interp else "vertex"
            expected = {"vertex": npts, "varying": npts, "faceVarying": len(idx), "uniform": len(c), "constant": 1}.get(mode)
            if expected is not None and k != expected:
                problems.append("%s: %s (%s) has %d values, expected %d" % (name, label, mode, k, expected))
        if "extent" not in block:
            problems.append("%s: no extent" % name)
        if "subdivisionScheme" not in block:
            problems.append("%s: no subdivisionScheme" % name)
    info.append("%d triangles in all" % total_triangles)
    return info, problems


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    failed = False
    for path in argv[1:]:
        info, problems = check(path)
        print("%s: %s" % (path, "FAIL" if problems else "OK"))
        for line in info:
            print("  " + line)
        for p in problems:
            print("  PROBLEM: " + p)
        failed = failed or bool(problems)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
