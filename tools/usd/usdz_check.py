"""Structure check of a .usdz package: the rules of the USDZ specification that a writer can break.

Usage: python -I tools/usd/usdz_check.py file.usdz [...]

Checks (research/usd/USD_RESEARCH.md, section 2.1): every entry is stored (no compression, no encryption), the data of every entry begins at a
multiple of 64 bytes from the start of the package, the first entry is a USD layer (.usda, .usdc or .usd) and starts the file, the end record has no comment and nothing follows it,
there are no Zip64 markers, and only the file types the specification allows are inside. It reads the zip directory itself, so it does not depend on what a zip library accepts.
"""
import struct
import sys

ALLOWED = {'usda', 'usdc', 'usd', 'usdz', 'png', 'jpg', 'jpeg', 'exr', 'avif', 'm4a', 'mp3', 'wav'}


def check(path):
    problems = []
    data = open(path, 'rb').read()
    # end of central directory record: the last 22 bytes (no archive comment is expected)
    eocd = data.rfind(b'PK\x05\x06')
    if eocd < 0:
        print('%s: not a zip file' % path)
        return False
    count, cd_size, cd_offset = struct.unpack_from('<HII', data, eocd + 10)
    # End of central directory: nothing after it (no archive comment, no trailing bytes); no Zip64 markers (a package is a 32-bit ZIP).
    (comment_length,) = struct.unpack_from('<H', data, eocd + 20)
    if comment_length != 0:
        problems.append('archive comment of %d bytes' % comment_length)
    if eocd + 22 + comment_length != len(data):
        problems.append('%d bytes after the end record' % (len(data) - (eocd + 22 + comment_length)))
    if b'PK' in data[max(0, eocd - 20):eocd] or count == 0xFFFF or cd_offset == 0xFFFFFFFF or cd_size == 0xFFFFFFFF:
        problems.append('Zip64 package (must be 32-bit)')
    entries = []
    pos = cd_offset
    for _ in range(count):
        if data[pos:pos + 4] != b'PK\x01\x02':
            problems.append('broken central directory')
            break
        (_ver, _need, flags, method, _t, _d, _crc, csize, usize, nlen, elen, clen, _disk, _ia, _ea, lho) = struct.unpack_from('<HHHHHHIIIHHHHHII', data, pos + 4)
        name = data[pos + 46:pos + 46 + nlen].decode('utf-8', 'replace')
        entries.append((name, flags, method, csize, usize, lho))
        pos += 46 + nlen + elen + clen
    first_data_offsets = []
    for name, flags, method, csize, usize, lho in entries:
        if data[lho:lho + 4] != b'PK\x03\x04':
            problems.append('%s: no local header' % name)
            continue
        nlen, elen = struct.unpack_from('<HH', data, lho + 26)
        offset = lho + 30 + nlen + elen
        first_data_offsets.append(offset)
        if method != 0 or csize != usize:
            problems.append('%s: compressed (method %d)' % (name, method))
        if flags & 1:
            problems.append('%s: encrypted' % name)
        if offset % 64 != 0:
            problems.append('%s: data at offset %d, not a multiple of 64' % (name, offset))
        ext = name.rsplit('.', 1)[-1].lower() if '.' in name else ''
        if ext not in ALLOWED:
            problems.append('%s: file type not allowed in a package' % name)
    if first_data_offsets and entries and entries[0][5] != 0:
        problems.append('the first entry does not start at the beginning of the file')
    if entries:
        first = entries[0][0]
        if first.rsplit('.', 1)[-1].lower() not in ('usda', 'usdc', 'usd'):
            problems.append('first entry %s is not a USD layer' % first)
    print('%s: %d entries, first=%s -> %s' % (path, len(entries), entries[0][0] if entries else '-', 'OK' if not problems else '; '.join(problems[:6])))
    return not problems


if __name__ == '__main__':
    sys.exit(0 if all([check(p) for p in sys.argv[1:]]) else 1)
