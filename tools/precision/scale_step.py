#!/usr/bin/env python3
"""Writes a copy of a STEP file whose declared length unit is a smaller (or larger) SI prefix of the metre, so the same coordinates
describe a model smaller by an exact factor once the importer converts to millimetres. For precision tests of the B-rep path.

  scale_step.py INPUT.step PREFIX OUTPUT.step      PREFIX: MICRO (1e-3 of a millimetre file), NANO (1e-6), PICO (1e-9), CENTI, METRE ...
  Run with:  python -I tools/precision/scale_step.py ...

Only a length unit written as SI_UNIT(.MILLI.,.METRE.) is changed (the uncertainty values are in that unit and scale with it).
"""
import re
import sys


def main(argv):
    if len(argv) != 4:
        print(__doc__)
        return 2
    src, prefix, dst = argv[1], argv[2].upper(), argv[3]
    with open(src, 'r', encoding='latin-1', newline='') as f:
        text = f.read()
    pattern = re.compile(r'(LENGTH_UNIT\(\)\s*NAMED_UNIT\(\*\)\s*SI_UNIT\()\.MILLI\.(,\.METRE\.\))')
    changed, count = pattern.subn(lambda m: m.group(1) + ('.%s.' % prefix if prefix != 'METRE' else '$') + m.group(2), text)
    if count == 0:
        print('refused: no SI_UNIT(.MILLI.,.METRE.) length unit found')
        return 1
    with open(dst, 'w', encoding='latin-1', newline='') as f:
        f.write(changed)
    print('wrote %s (%d length unit declaration(s) changed to %s)' % (dst, count, prefix))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
