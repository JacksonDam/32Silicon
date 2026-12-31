#!/usr/bin/env python3
"""Move x64silicon's empty segment __PROGRAM (src/x64/room.S) to the first address after 4 GB, before the program's code, where the
linker does not put one: what macOS starts a process with then leaves these addresses to Intel programs that cannot be moved."""
import struct
import sys

PLACE = 0x100000000
SEGMENT, FIXUPS = 0x19, 0x80000034


def main(path):
    with open(path, 'rb') as f:
        data = bytearray(f.read())
    count, size = struct.unpack_from('<2I', data, 16)
    commands, at = [], 32
    for _ in range(count):
        length = struct.unpack_from('<I', data, at + 4)[0]
        commands.append(data[at:at + length])
        at += length
    kinds = [struct.unpack_from('<I', c)[0] for c in commands]
    names = [bytes(c[8:24]).rstrip(b'\0') if k == SEGMENT else b'' for c, k in zip(commands, kinds)]
    old, text = names.index(b'__PROGRAM'), names.index(b'__TEXT')
    if old < text:
        return
    if kinds[:old + 1] != [SEGMENT] * (old + 1):
        sys.exit('%s: other commands between the segments' % path)
    room = commands.pop(old)
    struct.pack_into('<Q', room, 24, PLACE)
    struct.pack_into('<Q', room, 72 + 32, PLACE)
    commands.insert(text, room)
    data[32:32 + size] = b''.join(commands)
    # the list of what dyld changes in each segment has their order (linked with -fixup_chains)
    for c, k in zip(commands, [struct.unpack_from('<I', c)[0] for c in commands]):
        if k != FIXUPS:
            continue
        start = struct.unpack_from('<I', c, 8)[0]
        start += struct.unpack_from('<I', data, start + 4)[0]
        segments = list(struct.unpack_from('<%dI' % struct.unpack_from('<I', data, start)[0], data, start + 4))
        segments += [0] * (old + 1 - len(segments))
        if struct.unpack_from('<I', data, start)[0] <= old:
            sys.exit('%s: no place for __PROGRAM in the list of fixups' % path)
        segments.insert(text, segments.pop(old))
        struct.pack_into('<%dI' % len(segments), data, start + 4, *segments)
    with open(path, 'wb') as f:
        f.write(data)


if __name__ == '__main__':
    main(sys.argv[1])
