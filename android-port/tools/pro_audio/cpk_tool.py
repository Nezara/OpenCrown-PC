#!/usr/bin/env python3
"""Test tool: build a CPK from an existing CPK plus extra / replacement files.

  cpk_tool.py dump  <in.cpk>                              header + table schemas
  cpk_tool.py build <base.cpk> <out.cpk> <dir/name=host_file>...

The new archive keeps the base archive's header and TOC schema; files named on the command line replace the
entry with the same dir/name or are appended. Entries are stored uncompressed, 0x800-aligned (the base's Align).
"""
import struct
import sys

T_U8, T_S8, T_U16, T_S16, T_U32, T_S32, T_U64, T_S64, T_F32, T_F64, T_STR, T_DATA = range(12)
SIZES = [1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 4, 8]
FMT = ['B', 'b', 'H', 'h', 'I', 'i', 'Q', 'q', 'f', 'd']
ZERO, CONST, PERROW = 0x10, 0x30, 0x50


def deobfuscate(b):
    out, m = bytearray(b), 0x5F
    for i in range(len(out)):
        out[i] ^= m
        m = (m * 0x15) & 0xFF
    return bytes(out)


class Utf:
    """columns: list of (name, flags, const_value); rows: list of dict name -> value."""

    def __init__(self, name, columns, rows):
        self.name, self.columns, self.rows = name, columns, rows

    @staticmethod
    def parse(b):
        if b[:4] != b'@UTF':
            b = deobfuscate(b)
            assert b[:4] == b'@UTF', 'bad @UTF magic'
        size = struct.unpack_from('>I', b, 4)[0]
        t = b[8:8 + size]
        rows_off, strings_off, data_off, name_off, ncols, row_len, nrows = struct.unpack_from('>HIIIHHI', t, 2)

        def s(off):
            start = strings_off + off
            return t[start:t.index(b'\0', start)].decode('utf-8', 'replace')

        def val(typ, pos):
            if typ == T_STR:
                return s(struct.unpack_from('>I', t, pos)[0])
            if typ == T_DATA:
                o, n = struct.unpack_from('>II', t, pos)
                return bytes(t[data_off + o:data_off + o + n])
            return struct.unpack_from('>' + FMT[typ], t, pos)[0]

        cols, pos, rp = [], 24, 0
        layout = []
        for _ in range(ncols):
            flags = t[pos]
            name = s(struct.unpack_from('>I', t, pos + 1)[0])
            pos += 5
            typ, st = flags & 0x0F, flags & 0xF0
            const = None
            if st in (CONST, 0x70):
                const = val(typ, pos)
                pos += SIZES[typ]
            elif st == PERROW:
                layout.append((name, typ, rp))
                rp += SIZES[typ]
            cols.append((name, flags, const))
        rows = []
        for r in range(nrows):
            base = rows_off + r * row_len
            rows.append({n: val(ty, base + o) for n, ty, o in layout})
        return Utf(s(name_off), cols, rows)

    def build(self):
        strings = bytearray(b'<NULL>\0')
        str_index = {'<NULL>': 0}

        def sref(x):
            if x not in str_index:
                str_index[x] = len(strings)
                strings.extend(x.encode('utf-8') + b'\0')
            return str_index[x]

        data = bytearray()

        def enc(typ, v):
            if typ == T_STR:
                return struct.pack('>I', sref(v if v is not None else '<NULL>'))
            if typ == T_DATA:
                v = v or b''
                off = len(data)
                data.extend(v)
                while len(data) % 8:
                    data.append(0)
                return struct.pack('>II', off if v else 0, len(v))
            return struct.pack('>' + FMT[typ], v if v is not None else 0)

        name_ref = sref(self.name)
        schema = bytearray()
        perrow = []
        for name, flags, const in self.columns:
            schema += bytes([flags]) + struct.pack('>I', sref(name))
            typ, st = flags & 0x0F, flags & 0xF0
            if st in (CONST, 0x70):
                schema += enc(typ, const)
            elif st == PERROW:
                perrow.append((name, typ))
        row_len = sum(SIZES[t] for _, t in perrow)
        rowbytes = bytearray()
        for r in self.rows:
            for name, typ in perrow:
                rowbytes += enc(typ, r.get(name))
        rows_off = 24 + len(schema)
        strings_off = rows_off + len(rowbytes)
        data_off = strings_off + len(strings)
        while data_off % 8:
            strings.append(0)
            data_off += 1
        body = bytearray(24)
        struct.pack_into('>HHIIIHHI', body, 0, 0, rows_off, strings_off, data_off, name_ref, len(self.columns),
                         row_len, len(self.rows))
        body += schema + rowbytes + strings + data
        return b'@UTF' + struct.pack('>I', len(body)) + bytes(body)


def read_packet(f, off, magic):
    f.seek(off)
    head = f.read(16)
    assert head[:4] == magic, f'missing {magic!r} at {off:#x}'
    size = struct.unpack_from('<Q', head, 8)[0]
    return head, f.read(size)


def packet(magic, flags, utf_bytes):
    return magic + struct.pack('<IQ', flags, len(utf_bytes)) + utf_bytes


def describe(u):
    print(f'table {u.name}: {len(u.rows)} rows')
    for name, flags, const in u.columns:
        st = {ZERO: 'zero', CONST: 'const', PERROW: 'row', 0x70: 'const2'}.get(flags & 0xF0, hex(flags))
        extra = f' = {const!r}' if const is not None and not isinstance(const, bytes) else ''
        print(f'  {name:20s} type {flags & 0xF:2d} {st}{extra}')


def load(path):
    f = open(path, 'rb')
    _, hb = read_packet(f, 0, b'CPK ')
    hdr = Utf.parse(hb)
    return f, hdr


def cmd_dump(path):
    f, hdr = load(path)
    describe(hdr)
    print(hdr.rows[0])
    for col, magic in (('TocOffset', b'TOC '), ('ItocOffset', b'ITOC'), ('EtocOffset', b'ETOC'), ('GtocOffset', b'GTOC')):
        off = hdr.rows[0].get(col) or 0
        if off:
            _, b = read_packet(f, off, magic)
            u = Utf.parse(b)
            describe(u)
            for r in u.rows[:3]:
                print('   ', {k: (v if not isinstance(v, bytes) else f'<{len(v)} bytes>') for k, v in r.items()})


def align_up(x, a):
    return (x + a - 1) // a * a


def cmd_build(base_path, out_path, specs):
    f, hdr = load(base_path)
    h = hdr.rows[0]
    align = h.get('Align') or 0x800
    toc_off = h['TocOffset']
    content_off = h.get('ContentOffset') or 0
    rel_base = min(toc_off, content_off) if content_off else toc_off
    _, tb = read_packet(f, toc_off, b'TOC ')
    toc = Utf.parse(tb)
    for col in ('ItocOffset', 'GtocOffset'):
        assert not h.get(col), f'base archive has {col}; not supported by this test tool'

    # entries: (row dict, source) where source = ('base', abs_off, size) or ('host', path, size)
    entries = []
    for r in toc.rows:
        entries.append([dict(r), ('base', rel_base + r['FileOffset'], r['FileSize'])])
    import os
    base_entries = list(entries)
    size_delta = [0, 0]
    for spec in specs:
        guest, host = spec.split('=', 1)
        d, _, n = guest.rpartition('/')
        size = os.path.getsize(host)
        hit = [e for e in entries if e[0]['DirName'] == d and e[0]['FileName'] == n]
        if hit:
            e = hit[0]
        else:
            row = dict(entries[-1][0])
            row.update(DirName=d, FileName=n, ID=max(x[0]['ID'] for x in entries) + 1, UserString='<NULL>')
            e = [row, None]
            entries.append(e)
        size_delta[0] += size - (e[0]['FileSize'] if hit else 0)
        size_delta[1] += size - (e[0]['ExtractSize'] if hit else 0)
        e[0]['FileSize'] = size
        e[0]['ExtractSize'] = size
        e[1] = ('host', host, size)
        print(f'{"replace" if hit else "add"} {guest} <- {host} ({size} bytes)')

    # Sort like CRI tools do (by full path) and renumber IDs.
    entries.sort(key=lambda e: (e[0]['DirName'] + '/' + e[0]['FileName']).lower())
    for i, e in enumerate(entries):
        e[0]['ID'] = i

    # Layout: header @0 (padded to 0x800), TOC, content (aligned). FileOffset relative to the TOC.
    new_toc_off = 0x800
    toc.rows = [e[0] for e in entries]
    # First pass to size the TOC with placeholder offsets.
    for e in entries:
        e[0]['FileOffset'] = 0
    toc_pkt_len = 16 + len(toc.build())
    content = align_up(new_toc_off + toc_pkt_len, align)
    pos = content
    for e in entries:
        e[0]['FileOffset'] = pos - new_toc_off
        pos = align_up(pos + e[1][2], align)
    toc_bytes = packet(b'TOC ', 0xFF, toc.build())
    assert len(toc_bytes) == toc_pkt_len
    content_size = pos - content

    h['TocOffset'] = new_toc_off
    h['TocSize'] = len(toc_bytes)
    h['ContentOffset'] = content
    h['ContentSize'] = content_size
    h['Files'] = len(entries)
    if 'EnabledPackedSize' in h:
        h['EnabledPackedSize'] += size_delta[0]
        h['EnabledDataSize'] += size_delta[1]
    etoc_bytes = b''
    if h.get('EtocOffset'):
        # ETOC: one row per file (same order as the TOC) plus a trailing row; keep the base's timestamps.
        _, eb = read_packet(f, h['EtocOffset'], b'ETOC')
        etoc = Utf.parse(eb)
        stamp = {id(e): etoc.rows[i]['UpdateDateTime'] for i, e in enumerate(base_entries) if i < len(etoc.rows)}
        default = etoc.rows[0]['UpdateDateTime']
        etoc.rows = [{'UpdateDateTime': stamp.get(id(e), default), 'LocalDir': e[0]['DirName']} for e in entries] + \
            [dict(etoc.rows[-1])]
        etoc_bytes = packet(b'ETOC', 0xFF, etoc.build())
        h['EtocOffset'] = pos
        h['EtocSize'] = len(etoc_bytes)
    hdr_bytes = packet(b'CPK ', 0xFF, hdr.build())
    assert len(hdr_bytes) <= 0x7FA

    with open(out_path, 'wb') as o:
        o.write(hdr_bytes)
        o.write(b'\0' * (0x7FA - len(hdr_bytes)) + b'(c)CRI')
        o.write(toc_bytes)
        o.write(b'\0' * (content - o.tell()))
        for e in entries:
            o.seek(new_toc_off + e[0]['FileOffset'])
            kind, src, size = e[1]
            if kind == 'base':
                f.seek(src)
                left = size
                while left:
                    chunk = f.read(min(left, 1 << 24))
                    o.write(chunk)
                    left -= len(chunk)
            else:
                with open(src, 'rb') as s:
                    while True:
                        chunk = s.read(1 << 24)
                        if not chunk:
                            break
                        o.write(chunk)
        o.seek(0, 2)
        o.write(b'\0' * (pos - o.tell()))
        o.write(etoc_bytes)
    print(f'wrote {out_path}: {len(entries)} files, {pos} bytes')


if __name__ == '__main__':
    if len(sys.argv) >= 3 and sys.argv[1] == 'dump':
        cmd_dump(sys.argv[2])
    elif len(sys.argv) >= 4 and sys.argv[1] == 'build':
        cmd_build(sys.argv[2], sys.argv[3], sys.argv[4:])
    else:
        print(__doc__)
        sys.exit(2)
