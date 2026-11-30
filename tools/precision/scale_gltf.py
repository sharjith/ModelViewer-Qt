#!/usr/bin/env python3
"""Writes a copy of a static glTF 2.0 / GLB model whose vertex positions (and node translations) are multiplied by a factor, as a
single self-contained GLB. Used to make synthetic very small (or very large) models for precision tests. Textures are dropped (the
copy is for picking, fit and zoom tests, not for looks); animated, skinned and multi-buffer models are refused.

  scale_gltf.py INPUT FACTOR OUTPUT.glb          Run with:  python -I tools/precision/scale_gltf.py ...
"""
import json
import os
import struct
import sys
from urllib.parse import unquote

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'export'))
import gltf_profile  # noqa: E402


def main(argv):
    if len(argv) != 4:
        print(__doc__)
        return 2
    src, factor, dst = argv[1], float(argv[2]), argv[3]
    gltf, blob = gltf_profile.load(src)
    if gltf.get('animations') or gltf.get('skins'):
        print('refused: animated or skinned model')
        return 1
    if len(gltf.get('buffers', [])) != 1:
        print('refused: needs exactly one buffer')
        return 1

    if blob is None:  # .gltf with an external .bin
        uri = gltf['buffers'][0]['uri']
        with open(os.path.join(os.path.dirname(os.path.abspath(src)), unquote(uri)), 'rb') as f:
            data = bytearray(f.read())
    else:
        data = bytearray(blob)

    position_accessors = set()
    for mesh in gltf.get('meshes', []):
        for prim in mesh['primitives']:
            position_accessors.add(prim['attributes']['POSITION'])
            for target in prim.get('targets', []):
                if 'POSITION' in target:
                    position_accessors.add(target['POSITION'])

    done_views = {}
    for index in sorted(position_accessors):
        acc = gltf['accessors'][index]
        if acc['componentType'] != 5126 or acc['type'] != 'VEC3' or 'sparse' in acc:
            print('refused: accessor %d is not plain float VEC3' % index)
            return 1
        view = gltf['bufferViews'][acc['bufferView']]
        stride = view.get('byteStride') or 12
        base = view.get('byteOffset', 0) + acc.get('byteOffset', 0)
        count = acc['count']
        for i in range(count):
            offset = base + i * stride
            vec = np.frombuffer(bytes(data[offset:offset + 12]), dtype='<f4').astype(np.float64) * factor
            data[offset:offset + 12] = vec.astype('<f4').tobytes()
        mn = np.full(3, np.inf)
        mx = np.full(3, -np.inf)
        for i in range(count):
            offset = base + i * stride
            vec = np.frombuffer(bytes(data[offset:offset + 12]), dtype='<f4').astype(np.float64)
            mn = np.minimum(mn, vec)
            mx = np.maximum(mx, vec)
        acc['min'] = mn.tolist()
        acc['max'] = mx.tolist()

    for node in gltf.get('nodes', []):
        if 'translation' in node:
            node['translation'] = [v * factor for v in node['translation']]
        if 'matrix' in node:
            m = list(node['matrix'])
            for k in (12, 13, 14):
                m[k] *= factor
            node['matrix'] = m

    # Drop everything that refers to image files: the copy has to stand alone.
    for key in ('images', 'textures', 'samplers'):
        gltf.pop(key, None)
    for material in gltf.get('materials', []):
        for slot in ('normalTexture', 'occlusionTexture', 'emissiveTexture'):
            material.pop(slot, None)
        pbr = material.get('pbrMetallicRoughness', {})
        for slot in ('baseColorTexture', 'metallicRoughnessTexture'):
            pbr.pop(slot, None)
        material.pop('extensions', None)
    for key in ('extensionsUsed', 'extensionsRequired'):
        gltf.pop(key, None)
    for mesh in gltf.get('meshes', []):
        for prim in mesh['primitives']:
            for attribute in [a for a in prim['attributes'] if a.startswith('TEXCOORD') or a == 'TANGENT']:
                pass  # kept: unused attributes are harmless

    gltf['buffers'] = [{'byteLength': len(data)}]
    json_bytes = json.dumps(gltf, separators=(',', ':')).encode('utf-8')
    json_bytes += b' ' * (-len(json_bytes) % 4)
    data += b'\0' * (-len(data) % 4)
    total = 12 + 8 + len(json_bytes) + 8 + len(data)
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    with open(dst, 'wb') as f:
        f.write(struct.pack('<III', 0x46546C67, 2, total))
        f.write(struct.pack('<II', len(json_bytes), 0x4E4F534A) + json_bytes)
        f.write(struct.pack('<II', len(data), 0x004E4942) + bytes(data))
    print('wrote', dst)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
