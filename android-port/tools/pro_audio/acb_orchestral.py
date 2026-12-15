#!/usr/bin/env python3
"""Test tool: Pro's bgm.acb -> a copy where cue N plays what cue 200+N plays (Pro's arranged soundtrack under the
cue ids the Vita game asks for). In-place edit of the CueTable's ReferenceType / ReferenceIndex cells.

  acb_orchestral.py <pro bgm.acb> <out.acb>
"""
import struct
import sys

SIZES = [1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 4, 8]


def layout(b, base):
    """(table at file offset base) -> rows_off, row_len, nrows, {col: (type, row_pos | None, const_pos | None)},
    strings_off, data_off; all offsets relative to base + 8."""
    assert b[base:base + 4] == b'@UTF', 'bad @UTF'
    t = base + 8
    rows_off, strings_off, data_off, name_off, ncols, row_len, nrows = struct.unpack_from('>HIIIHHI', b, t + 2)

    def s(off):
        a = t + strings_off + off
        return b[a:b.index(b'\0', a)].decode()

    cols, pos, rp = {}, 24, 0
    for _ in range(ncols):
        flags = b[t + pos]
        name = s(struct.unpack_from('>I', b, t + pos + 1)[0])
        pos += 5
        typ, st = flags & 0xF, flags & 0xF0
        if st in (0x30, 0x70):
            cols[name] = (typ, None, pos)
            pos += SIZES[typ]
        elif st == 0x50:
            cols[name] = (typ, rp, None)
            rp += SIZES[typ]
        else:
            cols[name] = (typ, None, None)
    return rows_off, row_len, nrows, cols, data_off


FMT = {0: 'B', 1: 'b', 2: 'H', 3: 'h', 4: 'I', 5: 'i', 6: 'Q', 7: 'q'}


def main(src, dst):
    b = bytearray(open(src, 'rb').read())
    rows_off, row_len, nrows, cols, data_off = layout(b, 0)
    typ, rp, cp = cols['CueTable']
    off, size = struct.unpack_from('>II', b, 8 + rows_off + rp if rp is not None else 8 + cp)
    cue_base = 8 + data_off + off
    c_rows, c_len, c_n, c_cols, _ = layout(b, cue_base)

    def cell(r, name):
        typ, rp, cp = c_cols[name]
        assert rp is not None, f'{name} is not a per-row column'
        a = cue_base + 8 + c_rows + r * c_len + rp
        return a, '>' + FMT[typ]

    by_id = {}
    for r in range(c_n):
        a, f = cell(r, 'CueId')
        by_id[struct.unpack_from(f, b, a)[0]] = r
    swapped = 0
    for cid, r in sorted(by_id.items()):
        alt = by_id.get(cid + 200)
        if cid >= 200 or alt is None:
            continue
        for col in ('ReferenceType', 'ReferenceIndex', 'Length'):
            if col not in c_cols or c_cols[col][1] is None:
                continue
            a, f = cell(r, col)
            a2, _ = cell(alt, col)
            n = struct.calcsize(f)
            b[a:a + n] = b[a2:a2 + n]
        swapped += 1
    open(dst, 'wb').write(b)
    print(f'{swapped} cues now play their 200+N version; {c_n} cues in the table')


if __name__ == '__main__':
    if len(sys.argv) != 3:
        print(__doc__)
        sys.exit(2)
    main(sys.argv[1], sys.argv[2])
