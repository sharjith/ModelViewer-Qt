#!/usr/bin/env python3
"""Which ViewportWidget methods touch which _members, and how self-contained each candidate cluster is.

Usage:  python tools/oop-audit/viewport_member_usage.py [repo-root]
Writes: out/oop-audit/viewport_member_usage.txt  (every member: methods using it)
        out/oop-audit/viewport_clusters.txt      (keyword clusters: members, methods touching them, methods touching ONLY them)
Read-only analysis; nothing under src/ or include/ is changed. Regex based, so counts are estimates.
"""
import re, sys, pathlib, collections

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else '.')
header = (root / 'include/Viewport/ViewportWidget.h').read_text(encoding='utf-8-sig', errors='replace')
sources = [root / 'src/Viewport/ViewportWidget.cpp', root / 'src/Viewport/ViewportViewCommands.cpp']

# members: identifiers _name declared in the header (declaration lines ending with ; or = ...;)
members = set(re.findall(r'^\s*[\w:<>,\*&\s\[\]\(\)]+?\s\*?&?(_[A-Za-z0-9]+)\s*(?:=[^;]*|\{[^;]*\})?;', header, re.M))
members -= {'_'}

methods = collections.OrderedDict()   # name -> set(members)
for src in sources:
    text = src.read_text(encoding='utf-8-sig', errors='replace')
    # strip comments and string literals crudely
    text = re.sub(r'//[^\n]*', '', text)
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    for m in re.finditer(r'^[\w:<>\*&,\s]*?\bViewportWidget::(~?\w+)\s*\([^;{]*?\)\s*(?:const)?\s*(?::[^{;]*)?\{', text, re.M):
        name = m.group(1)
        i = m.end() - 1
        depth = 0
        j = i
        while j < len(text):
            c = text[j]
            if c == '{': depth += 1
            elif c == '}':
                depth -= 1
                if depth == 0: break
            j += 1
        body = text[i:j]
        used = {x for x in re.findall(r'\b(_[A-Za-z0-9]+)\b', body) if x in members}
        methods.setdefault(name, set()).update(used)

usage = collections.defaultdict(set)
for name, used in methods.items():
    for u in used: usage[u].add(name)

out = root / 'out/oop-audit'
out.mkdir(parents=True, exist_ok=True)
with open(out / 'viewport_member_usage.txt', 'w', encoding='utf-8') as f:
    f.write(f'members declared: {len(members)}; methods read: {len(methods)}\n\n')
    for mem in sorted(members, key=lambda x: -len(usage[x])):
        f.write(f'{mem}\t{len(usage[mem])}\t{", ".join(sorted(usage[mem])[:12])}\n')

clusters = {
 'background/environment': r'background|skybox|environment|envmap|gradient|hdri|ibl|irradiance|prefilter|brdf',
 'selection/highlight': r'select|highlight|hover|lasso|rubber|isolat',
 'camera/projection': r'camera|projection|zoom|fov|orbit|pan|view(?:Mode|Matrix)|eye|turntable|fit',
 'overlays/annotations': r'overlay|annotation|measure|label|marker|dimension|axis|triad|viewCube',
 'display modes/wireframe': r'wire|displayMode|renderingMode|shading|edges|normals|boundingBox|hollow',
 'floor/shadow/light': r'floor|shadow|light|ground',
 'section/clipping': r'clip|section|cap',
 'gizmo/transform': r'gizmo|transform|explod',
 'raytracing': r'rayTrac|pathTrac|_rt|optix|denois|_pt',
}
with open(out / 'viewport_clusters.txt', 'w', encoding='utf-8') as f:
    f.write('cluster\tmembers\tmethods touching\tmethods touching ONLY this cluster\n')
    assigned = {}
    for cname, pat in clusters.items():
        ms = {m for m in members if re.search(pat, m, re.I)}
        touching = {n for n, u in methods.items() if u & ms}
        only = {n for n, u in methods.items() if u and u <= ms}
        f.write(f'{cname}\t{len(ms)}\t{len(touching)}\t{len(only)}\n')
        f.write('   members: ' + ', '.join(sorted(ms)) + '\n')
        f.write('   self-contained methods: ' + ', '.join(sorted(only)[:40]) + '\n')
print('members', len(members), 'methods', len(methods))
