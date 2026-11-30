"""Structural check of a 3MF file written by the own 3MF writer: ZIP members, XML well-formedness, resource ids, object / triangle
references, colour groups, build items. Usage: python -I tools/export/threemf_check.py file.3mf [...]"""
import sys, zipfile, re
import xml.etree.ElementTree as ET

CORE = '{http://schemas.microsoft.com/3dmanufacturing/core/2015/02}'
MAT = '{http://schemas.microsoft.com/3dmanufacturing/material/2015/02}'


def check(path):
    problems = []
    with zipfile.ZipFile(path) as z:
        names = z.namelist()
        for need in ('[Content_Types].xml', '_rels/.rels', '3D/3dmodel.model'):
            if need not in names:
                problems.append('missing member ' + need)
        if z.testzip():
            problems.append('zip CRC error in ' + z.testzip())
        root = ET.fromstring(z.read('3D/3dmodel.model'))
    unit = root.get('unit')
    resources = root.find(CORE + 'resources')
    ids = {}
    base_count = 0
    groups = {}
    objects = {}
    tris = 0
    verts = 0
    for el in resources:
        rid = el.get('id')
        if rid in ids:
            problems.append('duplicate resource id ' + rid)
        ids[rid] = el.tag
        if el.tag == CORE + 'basematerials':
            base_count = len(el)
            groups[rid] = len(el)
        elif el.tag == MAT + 'colorgroup':
            groups[rid] = len(el)
        elif el.tag == CORE + 'object':
            mesh = el.find(CORE + 'mesh')
            nv = len(mesh.find(CORE + 'vertices'))
            objects[rid] = nv
            verts += nv
            pid = el.get('pid')
            if pid and (pid not in groups or int(el.get('pindex', '0')) >= groups[pid]):
                problems.append('object %s: bad pid/pindex' % rid)
            for t in mesh.find(CORE + 'triangles'):
                tris += 1
                for k in ('v1', 'v2', 'v3'):
                    if not 0 <= int(t.get(k)) < nv:
                        problems.append('object %s: vertex index out of range' % rid)
                        break
                if t.get('pid'):
                    g = t.get('pid')
                    if g not in groups:
                        problems.append('object %s: triangle pid %s unknown' % (rid, g))
                    else:
                        for k in ('p1', 'p2', 'p3'):
                            if int(t.get(k)) >= groups[g]:
                                problems.append('object %s: colour index out of range' % rid)
                                break
    items = root.find(CORE + 'build')
    neg = 0
    for it in items:
        if it.get('objectid') not in objects:
            problems.append('build item refers to unknown object ' + str(it.get('objectid')))
        tr = it.get('transform')
        if tr:
            v = [float(x) for x in tr.split()]
            if len(v) != 12:
                problems.append('transform has %d numbers' % len(v))
            else:
                det = (v[0] * (v[4] * v[8] - v[5] * v[7]) - v[1] * (v[3] * v[8] - v[5] * v[6]) + v[2] * (v[3] * v[7] - v[4] * v[6]))
                if det <= 0:
                    neg += 1
    if neg:
        problems.append('%d build items have a non-positive determinant' % neg)
    print('%s: unit=%s objects=%d vertices=%d triangles=%d basematerials=%d colourgroups=%d items=%d -> %s' % (
        path, unit, len(objects), verts, tris, base_count,
        sum(1 for t in ids.values() if t == MAT + 'colorgroup'), len(items), 'OK' if not problems else '; '.join(problems[:5])))
    return not problems


if __name__ == '__main__':
    sys.exit(0 if all([check(p) for p in sys.argv[1:]]) else 1)
