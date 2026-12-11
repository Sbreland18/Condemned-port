#!/usr/bin/env python3
"""XUI scene tool for the PC Settings menu (docs/phase4-modern.md, "Native PC Settings menu").

The title's menus are XUI scenes (XUIB version 5, ".xur") packed in global\\ui\\XUI\\assets.xzp,
which is stored inside Layer0.Arch00. This tool reads and writes them so the PC Settings page
can be added to the player's own copy of the game at build time. It holds no game data: every
scene it works on is read from the player's archive, and its output goes to a git-ignored folder.

Format (read from the title's loader, not from documentation; addresses are default.xex):
  XUIB header (sub_82CAF250): "XUIB", u32 version 5, u32 flags, u16 12, u32 file size,
  u16 section count, then {tag, u32 offset, u32 size} per section: STRN (u16 length +
  UTF-16BE strings, referenced 1-based), VECT (3 floats each), QUAT (4 floats each), CUST
  (raw, referenced by byte offset), DATA (the element tree), DBUG (not read by the loader).
  Element (sub_82CAEFC0): u16 class (string index), u8 flags; flags & 1: u16 value count and
  the properties; flags & 2: u32 child count and the children; flags & 4: timelines.
  Properties (sub_82CAEE30 / sub_82CAEAC8): one block per class from XuiElement down to the
  element's class: a header byte whose low 3 bits are the mask length (0, 1, 2 or 4 bytes,
  big-endian, bit i = definition i present), then the present values in definition order.
  An indexed definition (flags & 1) first has a count (sub_82CAD968: a byte, or 0x80 | n
  followed by an n-byte count). Values by type (the switch at 0x82CAED38): 1 bool u8; 2, 3
  integer u32; 4 float; 5 string u16 index; 6 colour u32; 7 vector u32 index; 8 quaternion
  u32 index; 9 nested: u16 value count, then a property block over the nested definitions;
  10 custom: u32 CUST offset.
  Timelines (sub_82CAE4F8): u32 named-frame count, each u16 name, u32 time, u8 command,
  u16 target; then, if the element has children, u32 timeline count, each u16 element id,
  u32 property count, each property (sub_82CAE098) a byte (depth in bits 0-6, 0x80 = u32
  follows), then u8 class level (0 = the child's own class), u8 definition, one u8 per nested
  level, the u32; then u32 keyframe count, each (sub_82CAE320) u32 time, 4 bytes of
  interpolation, and a value per property (as above; none for types 9 and 10).

The class schema (property definitions of every class the scenes use) is in xui_schema.json
next to this file, made from a dump of the title's class registry: `names ARCHIVE > NAMES`,
run the game with --dump-xui-schema NAMES@DUMP (patches/xui_schema_dump.cpp), then
`schema DUMP`.
"""

import argparse
import json
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
SCHEMA_PATH = os.path.join(HERE, 'xui_schema.json')
PACKAGE = 'global\\ui\\XUI\\assets.xzp'  # inside Layer0.Arch00

T_BOOL, T_INT, T_UINT, T_FLOAT, T_STRING, T_COLOR, T_VECTOR, T_QUAT, T_OBJECT, T_CUSTOM = range(1, 11)
VALUE_FMT = {T_BOOL: '>B', T_INT: '>I', T_UINT: '>I', T_FLOAT: '>I', T_STRING: '>H', T_COLOR: '>I',
             T_VECTOR: '>I', T_QUAT: '>I', T_CUSTOM: '>I'}


# ---------------------------------------------------------------------------------------------
# Schema


def schema_from_dump(path):
    """Builds the schema from the class-registry dump written by the debug probe."""
    classes = {}
    by_addr = {}
    stack = []  # (indent, defs list)
    cur_defs = None
    for line in open(path, encoding='ascii', errors='replace'):
        raw = line.rstrip('\n')
        s = raw.strip()
        indent = len(raw) - len(raw.lstrip(' '))
        if s.startswith('level '):
            parts = s.split()
            addr = parts[3].rstrip(':')
            words = parts[4:14]
            names = dict(p.split('=', 1) for p in parts[14:] if p.startswith('name@'))
            name = names.get('name@4')
            base = names.get('name@8')
            if addr not in by_addr:
                by_addr[addr] = {'name': name, 'base': base, 'defs': []}
                classes[name] = by_addr[addr]
            cur_defs = by_addr[addr]['defs']
            stack = [(indent + 2, cur_defs)]
            continue
        if s.startswith('def '):
            while stack and stack[-1][0] > indent:
                stack.pop()
            if not stack or stack[-1][0] != indent:
                continue
            f = s.split()
            words = [int(w, 16) for w in f[2:14]]
            name = s.split('name=', 1)[1] if 'name=' in s else ''
            d = {'name': name, 'flags': words[0], 'type': words[5]}
            stack[-1][1].append(d)
            continue
        if s.startswith('nested '):
            parent = stack[-1][1][-1]
            parent['nested'] = []
            stack.append((indent + 2, parent['nested']))
    for c in classes.values():
        if c['base'] is not None and c['base'] not in classes:
            raise SystemExit('base class %s of %s not in the dump' % (c['base'], c['name']))
    return {'classes': classes}


def load_schema():
    with open(SCHEMA_PATH) as f:
        return json.load(f)['classes']


def class_chain(schema, name):
    """The class and its bases, most derived first."""
    chain = []
    while name is not None:
        if name not in schema:
            raise ValueError('class %s is not in the schema' % name)
        chain.append(schema[name])
        name = schema[name]['base']
    return chain


# ---------------------------------------------------------------------------------------------
# Archive (Layer0.Arch00) and package (assets.xzp)


def read_archive_file(arch_path, want):
    """Returns the bytes of `want` (path inside the archive, backslashes) from an .Arch00."""
    with open(arch_path, 'rb') as f:
        head = f.read(48)
        magic, ver, strsz, nfold, nfile = struct.unpack('>4sIIII', head[:20])
        if magic != b'RATL' or ver != 3:
            raise SystemExit('%s: not an archive (magic %r version %d)' % (arch_path, magic, ver))
        strings = f.read(strsz)
        files = [struct.unpack('>IQQQI', f.read(32)) for _ in range(nfile)]
        folders = [struct.unpack('>IiiI', f.read(16)) for _ in range(nfold)]

        def name_at(o):
            return strings[o:strings.index(b'\0', o)].decode('ascii')

        index = 0
        want_l = want.lower()
        for fold in folders:
            folder = name_at(fold[0])
            for i in range(fold[3]):
                noff, doff, stored, size, compressed = files[index + i]
                full = (folder + '\\' if folder else '') + name_at(noff)
                if full.lower() == want_l:
                    f.seek(doff)
                    data = f.read(stored)
                    if compressed:
                        data = zlib.decompress(data)
                    if len(data) != size:
                        raise SystemExit('%s: size %d, expected %d' % (want, len(data), size))
                    return data
            index += fold[3]
    raise SystemExit('%s not found in %s' % (want, arch_path))


def xzp_read(data):
    """XUIZ package: "XUIZ", u32 1, u32 package size, u32 1, u32 directory size, u16 count,
    entries {u32 size, u32 offset, u8 name length, UTF-16BE name}; offsets from the end of the
    directory. Each file's data is followed by a trailer that its size does not include: u64
    FILETIME, u8 length, UTF-16BE source path (the authoring tool's; the title does not read it).
    Returns (header, [(name, data, trailer)])."""
    magic, ver, total, one, dirsize = struct.unpack('>4sIIII', data[:20])
    if magic != b'XUIZ':
        raise SystemExit('not an XUIZ package')
    count = struct.unpack('>H', data[20:22])[0]
    p = 22
    entries = []
    for _ in range(count):
        size, off, nl = struct.unpack('>IIB', data[p:p + 9])
        name = data[p + 9:p + 9 + 2 * nl].decode('utf-16-be')
        p += 9 + 2 * nl
        entries.append([name, off, size])
    base = 0x16 + dirsize
    if total != len(data):
        raise SystemExit('package size %d, header says %d' % (len(data), total))
    header = {'version': ver, 'one': one}
    files = []
    for i, (name, off, size) in enumerate(entries):
        end = base + (entries[i + 1][1] if i + 1 < len(entries) else len(data) - base)
        files.append((name, data[base + off:base + off + size], data[base + off + size:end]))
    if sorted(e[1] for e in entries) != [e[1] for e in entries]:
        raise SystemExit('package files are not in directory order')
    return header, files


def xzp_write(header, files):
    """Writes a package with the files in the given order, packed back to back."""
    dir_parts = []
    blobs = []
    off = 0
    for name, blob, trailer in files:
        nm = name.encode('utf-16-be')
        dir_parts.append(struct.pack('>IIB', len(blob), off, len(name)) + nm)
        blobs.append(blob + trailer)
        off += len(blob) + len(trailer)
    directory = struct.pack('>H', len(files)) + b''.join(dir_parts)
    dirsize = len(directory) - 2  # the u16 count is part of the 0x16-byte header
    body = b''.join(blobs)
    total = 0x16 + dirsize + len(body)
    head = struct.pack('>4sIIII', b'XUIZ', header['version'], total, header['one'], dirsize)
    return head + directory + body


# ---------------------------------------------------------------------------------------------
# XUR


class Reader:
    def __init__(self, data, pos, end):
        self.d, self.p, self.end = data, pos, end

    def take(self, n):
        if self.p + n > self.end:
            raise ValueError('read past the end of DATA at %d' % self.p)
        b = self.d[self.p:self.p + n]
        self.p += n
        return b

    def u8(self):
        return self.take(1)[0]

    def u16(self):
        return struct.unpack('>H', self.take(2))[0]

    def u32(self):
        return struct.unpack('>I', self.take(4))[0]


def read_count(r):
    b = r.u8()
    if b & 0x80:
        n = b & 0x7F
        raw = r.take(n)
        return {'byte': b, 'raw': raw.hex(), 'value': int.from_bytes(raw, 'big')}
    return {'byte': b, 'value': b}


def write_count(c):
    if c['byte'] & 0x80:
        return bytes([c['byte']]) + bytes.fromhex(c['raw'])
    return bytes([c['byte']])


def read_value(r, t):
    if t == T_OBJECT:
        raise AssertionError
    return struct.unpack(VALUE_FMT[t], r.take(struct.calcsize(VALUE_FMT[t])))[0]


def write_value(t, v):
    return struct.pack(VALUE_FMT[t], v)


def read_block(r, defs):
    """One class's property block: header byte, mask, values."""
    head = r.u8()
    n = head & 7
    mask = int.from_bytes(r.take(n), 'big') if n else 0
    block = {'head': head, 'mask': mask, 'values': []}
    if n not in (0, 1, 2, 4):
        raise ValueError('mask length %d' % n)
    for i, d in enumerate(defs):
        if not (mask >> i) & 1:
            continue
        entry = {'def': d['name']}
        count = 1
        if d['flags'] & 1:
            entry['count'] = read_count(r)
            count = entry['count']['value']
        vals = []
        for _ in range(count):
            if d['type'] == T_OBJECT:
                nested_count = r.u16()
                vals.append({'count': nested_count, 'block': read_block(r, d.get('nested', []))})
            else:
                vals.append(read_value(r, d['type']))
        entry['values'] = vals
        block['values'].append(entry)
    for i in range(len(defs), n * 8):
        if (mask >> i) & 1:
            raise ValueError('mask bit %d past the %d definitions' % (i, len(defs)))
    return block


def write_block(block, defs):
    n = block['head'] & 7
    out = bytearray([block['head']])
    if n:
        out += block['mask'].to_bytes(n, 'big')
    by_name = {d['name']: d for d in defs}
    for entry in block['values']:
        d = by_name[entry['def']]
        if d['flags'] & 1:
            out += write_count(entry['count'])
        for v in entry['values']:
            if d['type'] == T_OBJECT:
                out += struct.pack('>H', v['count'])
                out += write_block(v['block'], d.get('nested', []))
            else:
                out += write_value(d['type'], v)
    return bytes(out)


class Scene:
    def __init__(self, data, schema):
        self.schema = schema
        if data[:4] != b'XUIB':
            raise ValueError('not XUIB')
        self.version, self.flags, self.hv, self.size, nsec = struct.unpack('>IIHIH', data[4:20])
        if self.version != 5 or self.hv != 12:
            raise ValueError('unsupported XUIB header %d/%d' % (self.version, self.hv))
        if self.size != len(data):
            raise ValueError('size %d != %d' % (self.size, len(data)))
        # flags & 1: 40 bytes of object/string counts for the loader's allocator follow the
        # header (sub_82CAF250); kept as they are, so such a scene must not be edited.
        self.counts = data[20:60] if self.flags & 1 else b''
        table = 20 + len(self.counts)
        self.sections = []
        self.offsets = []
        for i in range(nsec):
            tag, off, size = struct.unpack('>4sII', data[table + 12 * i:table + 12 + 12 * i])
            self.sections.append([tag.decode('ascii'), data[off:off + size]])
            self.offsets.append(off)
        self.strings = self._strings()
        data_sec = self.section('DATA')
        r = Reader(data_sec, 0, len(data_sec))
        self.root = self._read_element(r)
        if r.p != len(data_sec):
            raise ValueError('DATA has %d bytes after the tree' % (len(data_sec) - r.p))

    def section(self, tag):
        for t, b in self.sections:
            if t == tag:
                return b
        return None

    def _strings(self):
        b = self.section('STRN') or b''
        out = []
        p = 0
        while p < len(b):
            n = struct.unpack('>H', b[p:p + 2])[0]
            out.append(b[p + 2:p + 2 + 2 * n].decode('utf-16-be'))
            p += 2 + 2 * n
        return out

    def string(self, idx):
        return None if idx == 0 else self.strings[idx - 1]

    def _read_element(self, r):
        cls_idx = r.u16()
        flags = r.u8()
        cls = self.string(cls_idx)
        el = {'class': cls, 'class_idx': cls_idx, 'flags': flags}
        chain = class_chain(self.schema, cls)
        if flags & 1:
            el['value_count'] = r.u16()
            el['blocks'] = [read_block(r, c['defs']) for c in reversed(chain)]
        if flags & 2:
            n = r.u32()
            el['children'] = [self._read_element(r) for _ in range(n)]
        if flags & 4:
            el['timeline'] = self._read_timeline(r, el)
        return el

    def element_id(self, el):
        for b in el.get('blocks', [])[:1]:
            for e in b['values']:
                if e['def'] == 'Id':
                    return self.string(e['values'][0])
        return None

    def _prop_def(self, child, level, index, path):
        chain = class_chain(self.schema, child['class'])
        d = chain[level]['defs'][index]
        for k in path:
            d = d['nested'][k]
        return d

    def _read_timeline(self, r, el):
        tl = {'frames': [], 'timelines': None}
        nframes = r.u32()
        for _ in range(nframes):
            tl['frames'].append((r.u16(), r.u32(), r.u8(), r.u16()))
        if not el.get('children'):
            return tl
        tl['timelines'] = []
        ids = {self.element_id(c): c for c in el['children']}
        for _ in range(r.u32()):
            t = {'id': r.u16(), 'props': [], 'keys': []}
            child = ids.get(self.string(t['id']))
            if child is None:
                raise ValueError('timeline for unknown element %r' % self.string(t['id']))
            types = []
            for _ in range(r.u32()):
                b = r.u8()
                depth = b & 0x7F
                p = {'byte': b, 'path': []}
                if depth:
                    p['level'], p['index'] = r.u8(), r.u8()
                    p['path'] = [r.u8() for _ in range(depth - 1)]
                if b & 0x80:
                    p['extra'] = r.u32()
                t['props'].append(p)
                types.append(self._prop_def(child, p['level'], p['index'], p['path'])['type'] if depth else 0)
            for _ in range(r.u32()):
                k = {'time': r.u32(), 'interp': r.take(4).hex(), 'values': []}
                for ty in types:
                    if ty in (T_OBJECT, T_CUSTOM, 0):
                        k['values'].append(None)
                    else:
                        k['values'].append(read_value(r, ty))
                t['keys'].append(k)
            t['types'] = types
            tl['timelines'].append(t)
        return tl

    # -- writing

    def _write_element(self, el):
        out = bytearray(struct.pack('>HB', el['class_idx'], el['flags']))
        chain = class_chain(self.schema, el['class'])
        if el['flags'] & 1:
            out += struct.pack('>H', el['value_count'])
            for b, c in zip(el['blocks'], reversed(chain)):
                out += write_block(b, c['defs'])
        if el['flags'] & 2:
            out += struct.pack('>I', len(el['children']))
            for c in el['children']:
                out += self._write_element(c)
        if el['flags'] & 4:
            out += self._write_timeline(el['timeline'])
        return bytes(out)

    def _write_timeline(self, tl):
        out = bytearray(struct.pack('>I', len(tl['frames'])))
        for f in tl['frames']:
            out += struct.pack('>HIBH', *f)
        if tl['timelines'] is None:
            return bytes(out)
        out += struct.pack('>I', len(tl['timelines']))
        for t in tl['timelines']:
            out += struct.pack('>HI', t['id'], len(t['props']))
            for p in t['props']:
                out.append(p['byte'])
                if p['byte'] & 0x7F:
                    out += bytes([p['level'], p['index']] + p['path'])
                if p['byte'] & 0x80:
                    out += struct.pack('>I', p['extra'])
            out += struct.pack('>I', len(t['keys']))
            for k in t['keys']:
                out += struct.pack('>I', k['time']) + bytes.fromhex(k['interp'])
                for ty, v in zip(t['types'], k['values']):
                    if v is not None:
                        out += write_value(ty, v)
        return bytes(out)

    def _write_strings(self):
        return b''.join(struct.pack('>H', len(s)) + s.encode('utf-16-be') for s in self.strings)

    def serialize(self):
        new = {'STRN': self._write_strings(), 'DATA': self._write_element(self.root)}
        secs = [(t, new.get(t, b)) for t, b in self.sections]
        head_len = 20 + len(self.counts) + 12 * len(secs)
        # Sections in their original file order (by offset), packed back to back.
        order = sorted(range(len(secs)), key=lambda i: self.offsets[i])
        offsets = {}
        pos = head_len
        for i in order:
            offsets[i] = pos
            pos += len(secs[i][1])
        out = bytearray(b'XUIB' + struct.pack('>IIHIH', self.version, self.flags, self.hv, pos, len(secs)) + self.counts)
        for i, (t, b) in enumerate(secs):
            out += t.encode('ascii') + struct.pack('>II', offsets[i], len(b))
        for i in order:
            out += secs[i][1]
        return bytes(out)


# ---------------------------------------------------------------------------------------------
# Editing (the PC Settings page)

MASK_LENGTHS = (0, 1, 2, 4)


class Editor:
    """Changes to one parsed Scene: properties by name, strings and vectors added as needed."""

    def __init__(self, scene):
        self.scene = scene
        self.schema = scene.schema

    def string(self, text):
        """1-based index of `text` in the string table, appended if new."""
        if text in self.scene.strings:
            return self.scene.strings.index(text) + 1
        self.scene.strings.append(text)
        return len(self.scene.strings)

    def vector(self, xyz):
        """Index of a new VECT entry (3 floats)."""
        for i, (tag, blob) in enumerate(self.scene.sections):
            if tag == 'VECT':
                self.scene.sections[i][1] = blob + struct.pack('>3f', *xyz)
                return len(blob) // 12
        raise ValueError('scene has no VECT section')

    def _locate(self, el, name):
        chain = list(reversed(class_chain(self.schema, el['class'])))
        for level, cls in enumerate(chain):
            for i, d in enumerate(cls['defs']):
                if d['name'] == name:
                    return level, i, d
        raise KeyError('%s has no property %s' % (el['class'], name))

    def get(self, el, name):
        level, i, d = self._locate(el, name)
        for e in el['blocks'][level]['values']:
            if e['def'] == name:
                return e['values'][0]
        return None

    def set(self, el, name, value):
        """Sets a plain property; strings, floats, vectors and colours are encoded here."""
        level, i, d = self._locate(el, name)
        t = d['type']
        if d['flags'] & 1 or t in (T_OBJECT, T_CUSTOM):
            raise ValueError('%s.%s: indexed or nested properties are not edited' % (el['class'], name))
        if t == T_STRING:
            value = self.string(value)
        elif t == T_FLOAT:
            value = struct.unpack('>I', struct.pack('>f', value))[0]
        elif t == T_VECTOR:
            value = self.vector(value)
        elif t == T_BOOL:
            value = 1 if value else 0
        block = el['blocks'][level]
        for e in block['values']:
            if e['def'] == name:
                e['values'] = [value]
                return
        # A new property: set its mask bit, widen the mask if needed, keep definition order.
        block['mask'] |= 1 << i
        need = next(n for n in MASK_LENGTHS if block['mask'] < 1 << (8 * n))
        if (block['head'] & 7) < need:
            block['head'] = (block['head'] & ~7) | need
        order = [x['name'] for x in self._locate_defs(el, level)]
        block['values'].append({'def': name, 'values': [value]})
        block['values'].sort(key=lambda e: order.index(e['def']))
        self._recount(el)

    def remove(self, el, name):
        level, i, d = self._locate(el, name)
        block = el['blocks'][level]
        block['values'] = [e for e in block['values'] if e['def'] != name]
        block['mask'] &= ~(1 << i)
        self._recount(el)

    def _locate_defs(self, el, level):
        return list(reversed(class_chain(self.schema, el['class'])))[level]['defs']

    @staticmethod
    def _recount(el):
        el['value_count'] = sum(len(b['values']) for b in el['blocks'])

    def find(self, el, element_id):
        if self.scene.element_id(el) == element_id:
            return el
        for c in el.get('children', []):
            hit = self.find(c, element_id)
            if hit is not None:
                return hit
        return None

    def clone(self, el, element_id):
        """A deep copy of an element (no timeline) with a new Id."""
        import copy
        if el.get('timeline') or el.get('children'):
            raise ValueError('only leaf elements without timelines are cloned')
        c = copy.deepcopy(el)
        self.set(c, 'Id', element_id)
        return c


def float_of(bits):
    return struct.unpack('>f', struct.pack('>I', bits))[0]


PC_SCENE = 'frontEnd_PC.xur'
FX_SCENE = 'frontEnd_PCFx.xur'
IN_SCENE = 'frontEnd_PCIn.xur'
ACC_SCENE = 'frontEnd_PCAcc.xur'
RT_SCENE = 'frontEnd_PCRt.xur'
ADV_SCENE = 'frontEnd_PCAdv.xur'
HDR_SCENE = 'frontEnd_PCHdr.xur'
# The rows of the PC Settings page, top to bottom. The Ids are what patches/xui_pc_settings.cpp
# looks up; it fills the choice lists and reads every row back. A 'button' row opens the scene
# named in its fourth field; a 'button_right' row shares the line of the button above it, on
# its right (the page has room for no more lines).
PC_ROWS = [
    ('PC_VSync', 'check', 'Vertical sync'),
    ('PC_FrameLimit', 'list', 'Frame rate limit'),
    ('PC_Borderless', 'check', 'Borderless fullscreen'),
    ('PC_PauseUnfocused', 'check', 'Pause in background'),
    ('PC_BackgroundFps', 'list', 'Background frame rate'),
    ('PC_HDR', 'check', 'HDR output (restart)'),
    ('PC_Aspect', 'list', 'Aspect ratio (restart)'),
    ('PC_Vulkan', 'check', 'Vulkan API (restart)'),
    ('PC_PerfOverlay', 'check', 'Performance overlay'),
    ('PC_Effects', 'button', 'Graphics', FX_SCENE),
    ('PC_RayTracing', 'button_right', 'Ray tracing', RT_SCENE),
    ('PC_Controls', 'button', 'Controls & Audio', IN_SCENE),
    ('PC_Advanced', 'button', 'Advanced', ADV_SCENE),
    ('PC_HdrCal', 'button_right', 'HDR', HDR_SCENE),
]
# No room for a footnote below the rows: the settings that apply at the next start say so.
PC_NOTE = None
# The Graphics page (PC Settings > Graphics, frontEnd_PCFx.xur): the upscaler, then the game's
# own effects, each on or off (patches/post_fx.cpp).
FX_ROWS = [
    ('FX_Preset', 'list_inline', 'Preset'),
    ('FX_Detected', 'list_inline', 'GPU'),
    ('FX_Upscaler', 'list_inline', 'Upscaler'),
    ('FX_UpscalerMode', 'list', 'Upscaler mode'),
    ('FX_DynamicRes', 'list', 'Dynamic resolution'),
    ('FX_LowLatency', 'list', 'Low latency'),
    ('FX_FrameGen', 'list', 'Frame generation'),
    ('FX_HeadBob', 'check', 'Head bob'),
    ('FX_CameraShake', 'check', 'Camera kick when hit'),
    ('FX_DamageBlur', 'check', 'Blur when hit'),
    ('FX_Bloom', 'check', 'Bloom'),
    ('FX_Letterbox', 'check', 'Letterbox in scenes'),
    ('FX_PhotoMode', 'check', 'Photo Mode (F9)'),
]
# The Ray tracing page (PC Settings > Ray tracing, frontEnd_PCRt.xur): the ray-traced effects
# (docs/phase5-rt.md), each applied at the next start, which the page's note says.
RT_ROWS = [
    ('RT_Shadows', 'check', 'Shadows'),
    ('RT_SoftShadows', 'check', 'Soft shadows (SIGMA)'),
    ('RT_Ao', 'check', 'Ambient occlusion'),
    ('RT_Reflections', 'check', 'Reflections'),
    ('RT_Gi', 'check', 'Global illumination'),
    ('RT_StaticCache', 'check', 'Off-screen geometry'),
    ('RT_Restir', 'check', 'ReSTIR bounce light'),
    ('RT_Nrd', 'check', 'Denoiser (NRD)'),
    ('RT_RayRecon', 'check', 'DLSS Ray Reconstruction'),
    ('RT_RayRegen', 'check', 'FSR Ray Regeneration'),
    ('RT_Materials', 'check', 'Material overrides (mods)'),
    ('RT_DirectStorage', 'check', 'Mods via DirectStorage'),
    ('RT_PathTracing', 'check', 'Path tracing (multi-bounce)'),
]
RT_NOTE = 'Applied at the next start.'
# The Advanced rendering page (PC Settings > Advanced, frontEnd_PCAdv.xur): the rendering tier
# and the newer DirectX 12 features (runtime/gpu/render_caps.h). All applied at the next start.
ADV_ROWS = [
    ('ADV_Tier', 'list', 'Rendering tier'),
    ('ADV_Agility', 'check', 'DirectX 12 Agility SDK'),
    ('ADV_Masks', 'check', 'HUD and arms masks'),
    ('ADV_Omm', 'check', 'Opacity micromaps'),
    ('ADV_Ser', 'check', 'Ray reordering (SER)'),
    ('ADV_Nrc', 'check', 'Neural radiance cache'),
    ('ADV_Ntc', 'check', 'Neural textures (mods)'),
    ('ADV_NtcBc7', 'check', 'Neural textures as BC7'),
    ('ADV_Dlss5', 'list', 'DLSS 5 (your own files)'),
]
ADV_NOTE = 'Masks: at once. Others: next start.'
# The HDR calibration page (PC Settings > HDR, frontEnd_PCHdr.xur): the HDR10 levels, applied
# at once (Rhi::Device::SetHdrLevels). While it has the focus the presenter draws two test
# marks where the menu's photograph is; the notes say what to look for.
HDR_ROWS = [
    ('HDR_PaperWhite', 'list', 'Paper white (nits)'),
    ('HDR_Peak', 'list', 'Peak brightness (nits)'),
    ('HDR_Black', 'list', 'Black level'),
]
HDR_NOTE = ['Peak: raise until the left',
            'disc just disappears.',
            'Black: set so the right',
            'disc is barely visible.']


# The Controls & Audio page (PC Settings > Controls & Audio, frontEnd_PCIn.xur): the mouse and
# gamepad options of bindings.ini and the audio.ini settings.
IN_ROWS = [
    ('IN_MouseSens', 'list', 'Mouse sensitivity'),
    ('IN_InvertY', 'check', 'Invert look'),
    ('IN_GyroAim', 'check', 'Gyro aim'),
    ('IN_GyroSens', 'list', 'Gyro sensitivity'),
    ('IN_AdaptiveTriggers', 'check', 'Adaptive triggers'),
    ('IN_Prompts', 'list', 'Button prompts'),
    ('IN_Volume', 'list', 'Volume'),
    ('IN_DynamicRange', 'list', 'Dynamic range'),
    ('IN_MuteUnfocused', 'check', 'Mute in background'),
    ('IN_Accessibility', 'button', 'Accessibility', ACC_SCENE),
]
# The Accessibility page (Controls & Audio > Accessibility, frontEnd_PCAcc.xur).
ACC_ROWS = [
    ('ACC_ColorFilter', 'list', 'Colour filter'),
    ('ACC_SubtitleSize', 'list', 'Subtitle size'),
    ('ACC_AchPopups', 'check', 'Achievement pop-ups'),
    ('ACC_AchPosition', 'list', 'Pop-up position'),
    ('ACC_AchSound', 'check', 'Pop-up sound'),
]


# Larger subtitles (PC Settings > Accessibility, patches/xui_center.cpp): copies of the HUD
# scene whose two subtitle texts (SubtitleTextBox and its shadow, SubtitleTextDropBox; 26
# points, 544 x 138) are scaled up about the middle of the box's bottom edge (Scale, Pivot), so
# that the text grows upwards and stays centred. A larger PointSize alone does not change the
# drawn size (tried: the box moved, the glyphs did not), and the line breaks stay the game's
# since the box is scaled with its text. The game opens HUDScene.xur; the port opens one of
# these instead when SubtitleSize asks for it.
HUD_SCENE = 'HUDScene.xur'
SEP = chr(92)  # the package's path separator
SUBTITLE_SCENES = [('HUDScene_SubL.xur', 32.0), ('HUDScene_SubXL.xur', 38.0)]


def make_subtitle_scene(hud_blob, schema, point_size):
    scene = Scene(hud_blob, schema)
    ed = Editor(scene)
    for eid in ('SubtitleTextBox', 'SubtitleTextDropBox'):
        el = ed.find(scene.root, eid)
        if el is None:
            raise ValueError('%s has no %s' % (HUD_SCENE, eid))
        k = point_size / float_of(ed.get(el, 'PointSize'))
        w, h = float_of(ed.get(el, 'Width')), float_of(ed.get(el, 'Height'))
        ed.set(el, 'Pivot', (w / 2, h, 0.0))
        ed.set(el, 'Scale', (k, k, 1.0))
    return scene


def edit_options(scene):
    """frontEnd_Options.xur (Options on the main and the pause menu): a "PC Settings" button
    below Audio Options; Select Storage moves down one row."""
    ed = Editor(scene)
    root = scene.root
    sc = ed.find(root, 'XuiScene1')
    audio, storage = ed.find(sc, 'AudioOptions'), ed.find(sc, 'SelectStorage')
    if ed.find(sc, 'PCSettings') is not None:
        raise ValueError('frontEnd_Options.xur already has the PC Settings button')
    # Rows are 35 units apart (Control 384, Video 418, Audio 454, Select Storage 489); the
    # buttons turn about one point (Position + Pivot, y 475.5), so the pivots follow the rows.
    vect = scene.section('VECT')
    ax, ay, az = struct.unpack('>3f', vect[ed.get(audio, 'Position') * 12:][:12])
    px, py, pz = struct.unpack('>3f', vect[ed.get(audio, 'Pivot') * 12:][:12])
    sx, sy, sz = struct.unpack('>3f', vect[ed.get(storage, 'Position') * 12:][:12])
    spx, spy, spz = struct.unpack('>3f', vect[ed.get(storage, 'Pivot') * 12:][:12])
    button = ed.clone(audio, 'PCSettings')
    ed.set(button, 'Text', 'PC Settings')
    ed.set(button, 'PressPath', PC_SCENE)
    ed.set(button, 'NavUp', 'AudioOptions')
    ed.set(button, 'NavDown', 'SelectStorage')
    ed.set(button, 'Position', (ax, sy, az))
    ed.set(button, 'Pivot', (px, py - (sy - ay), pz))
    ed.set(audio, 'NavDown', 'PCSettings')
    ed.set(storage, 'NavUp', 'PCSettings')
    ed.set(storage, 'Position', (sx, sy + 35, sz))
    ed.set(storage, 'Pivot', (spx, spy - 35, spz))
    sc['children'].insert(sc['children'].index(storage), button)
    return scene


PAUSE_SCENE = 'inGameMenu.xur'
# The pause menu's buttons top to bottom, with the new Achievements button after Options.
PAUSE_ORDER = ['XuiNavButton3', 'XuiNavButton7', 'SaveGameButton', 'LoadGameButton', 'XuiNavButton4',
               'Achievements', 'XuiNavButton2', 'XuiNavButton8']


def edit_pause(scene):
    """inGameMenu.xur (the pause menu): an "Achievements" button after Options, which opens the
    overlay's achievement list (patches/xui_pc_settings.cpp). The page has no room for an eighth
    row at the original spacing (about 60 units), so the eight rows are spread over 186..576
    (55.7 apart), which keeps them on the notepad. Each button turns about a point (Position +
    Pivot); moving both by the same amount keeps that turn."""
    ed = Editor(scene)
    sc = ed.find(scene.root, 'XuiScene1')
    if ed.find(sc, 'Achievements') is not None:
        raise ValueError('inGameMenu.xur already has the Achievements button')
    vect = scene.section('VECT')

    def vec(el, name):
        return struct.unpack('>3f', vect[ed.get(el, name) * 12:][:12])

    options, forensic = ed.find(sc, 'XuiNavButton4'), ed.find(sc, 'XuiNavButton2')
    old = {}
    for bid in PAUSE_ORDER:
        if bid != 'Achievements':
            el = ed.find(sc, bid)
            old[bid] = (el, vec(el, 'Position'), vec(el, 'Pivot'))
    button = ed.clone(options, 'Achievements')
    ed.set(button, 'Text', 'Achievements')
    # A plain XuiNavButton: no scene to open and no class of the title's (its NavButton class
    # opens PressPath); the press is handled in patches/xui_pc_settings.cpp.
    ed.remove(button, 'PressPath')
    ed.remove(button, 'ClassOverride')
    ox = old['XuiNavButton4'][1][0]
    fx = old['XuiNavButton2'][1][0]
    old['Achievements'] = (button, ((ox + fx) / 2, 0.0, 0.0), old['XuiNavButton4'][2])
    first, last = 186.108, 576.0
    step = (last - first) / (len(PAUSE_ORDER) - 1)
    for k, bid in enumerate(PAUSE_ORDER):
        el, (x, y, z), (px, py, pz) = old[bid]
        if bid == 'Achievements':
            y, py = old['XuiNavButton4'][1][1], old['XuiNavButton4'][2][1]  # turn as Options does
        ny = first + step * k
        ed.set(el, 'Position', (x, ny, z))
        ed.set(el, 'Pivot', (px, py - (ny - y), pz))
    ed.set(options, 'NavDown', 'Achievements')
    ed.set(forensic, 'NavUp', 'Achievements')
    ed.set(button, 'NavUp', 'XuiNavButton4')
    ed.set(button, 'NavDown', 'XuiNavButton2')
    sc['children'].insert(sc['children'].index(forensic), button)
    return scene


def make_pc_scene(options_blob, schema, title='PC Settings', row_defs=None, note_text=PC_NOTE):
    """frontEnd_PC.xur (or, with FX_ROWS, the Effects page), built from the Options scene so
    that it has its look: the same backdrop, title, row label, control and button styles, and
    back / select buttons."""
    row_defs = PC_ROWS if row_defs is None else row_defs
    scene = Scene(options_blob, schema)
    ed = Editor(scene)
    sc = ed.find(scene.root, 'XuiScene1')
    by_id = {scene.element_id(c): c for c in sc['children']}
    label_proto, list_proto, check_proto = by_id['XuiText27'], by_id['DifficultyList'], by_id['HelpText']
    button_proto = by_id['AudioOptions']
    keep = [by_id['MenuLabel'], by_id['XuiBackButton1'], by_id['XuiButton1']]
    ed.set(by_id['MenuLabel'], 'Text', title)
    # No ClassOverride: OptionsScene would write the profile's game options on every press.
    ed.remove(sc, 'ClassOverride')
    ed.set(sc, 'DefaultFocus', row_defs[0][0])
    vect = scene.section('VECT')

    def vec(el, name):
        return struct.unpack('>3f', vect[ed.get(el, name) * 12:][:12])

    lx, _, lz = vec(label_proto, 'Position')
    cx, _, cz = vec(check_proto, 'Position')
    ix, _, iz = vec(list_proto, 'Position')
    bx, by, bz = vec(button_proto, 'Position')
    bpx, bpy, bpz = vec(button_proto, 'Pivot')
    # One line per checkbox; a choice list takes two: its label, then the chooser where the
    # Options page has Difficulty's (the notepad is too narrow for both on one line), except
    # 'list_inline' rows, whose short label fits left of the chooser on one line.
    # Lines are 34 units apart, as on the Options page, which leaves room for 13 above the
    # select / back hints; a page with more lines (a note is one) has them closer together, so
    # that the last stays above the hints.
    notes = [] if not note_text else [note_text] if isinstance(note_text, str) else list(note_text)
    lines = sum({'list': 2, 'button_right': 0}.get(r[1], 1) for r in row_defs) + len(notes)
    y, step = 165.0, min(34.0, 34.0 * 12 / max(lines - 1, 1))
    rows = []
    ids = [r[0] for r in row_defs]
    kinds = [r[1] for r in row_defs]
    for n, (rid, kind, text, *target) in enumerate(row_defs):
        # Up and down skip the other half of a line of two buttons; left and right join them.
        up = ids[n - 2] if kind == 'button_right' else ids[n - 1]
        after = n + 2 if n + 1 < len(ids) and kinds[n + 1] == 'button_right' else n + 1
        down = ids[after % len(ids)]
        if kinds[n - 1] == 'button_right' and kind != 'button_right':
            up = ids[n - 2]  # the line's left button
        if kind == 'button_right':
            # On the line of the button before it: two half-width buttons that still turn
            # about the full button's pivot.
            y -= step
            by_row = y - 22.0
            # Placed by eye on the notepad (the text sits right of the box's middle).
            half, x0 = 140.0, 70.0
            left = rows[-1]
            ed.set(left, 'Width', half)
            ed.set(left, 'Position', (x0, by_row, bz))
            ed.set(left, 'Pivot', (bx + bpx - x0, bpy - (by_row - by), bpz))
            ed.set(left, 'NavRight', rid)
            c = ed.clone(button_proto, rid)
            ed.set(c, 'Text', text)
            ed.set(c, 'PressPath', target[0])
            ed.set(c, 'Width', half)
            ed.set(c, 'Position', (x0 + half, by_row, bz))
            ed.set(c, 'Pivot', (bx + bpx - x0 - half, bpy - (by_row - by), bpz))
            ed.set(c, 'NavLeft', ids[n - 1])
        elif kind == 'check':
            c = ed.clone(check_proto, rid)
            ed.set(c, 'Text', text)
            ed.set(c, 'Position', (cx, y, cz))
        elif kind == 'button':
            # Like PC Settings on the Options page: the button turns about its pivot, which
            # moves with it (see edit_options).
            # The button's text sits lower in its box than a checkbox's: 22 units up puts it on
            # the notepad line.
            c = ed.clone(button_proto, rid)
            by_row = y - 22.0
            ed.set(c, 'Text', text)
            ed.set(c, 'PressPath', target[0])
            ed.set(c, 'Position', (bx, by_row, bz))
            ed.set(c, 'Pivot', (bpx, bpy - (by_row - by), bpz))
        else:
            label = ed.clone(label_proto, rid + 'Label')
            ed.set(label, 'Text', text)
            ed.set(label, 'Position', (lx, y + 9.5, lz))
            ed.set(label, 'Width', 330.0 if kind == 'list' else 150.0)
            rows.append(label)
            # Inline: the chooser's text sits 2 units lower in its box than the label's.
            chooser_y = y + 11.5 if kind == 'list_inline' else y + step
            if kind == 'list':
                y += step
            c = ed.clone(list_proto, rid)
            ed.remove(c, 'ClassOverride')  # filled by patches/xui_pc_settings.cpp
            ed.set(c, 'Position', (ix, chooser_y, iz))
        ed.set(c, 'NavUp', up)
        ed.set(c, 'NavDown', down)
        rows.append(c)
        y += step
    for k, text in enumerate(notes):
        note = ed.clone(label_proto, 'PC_Note' if k == 0 else 'PC_Note%d' % (k + 1))
        ed.set(note, 'Text', text)
        ed.set(note, 'Position', (lx, y + 12.0 + 24.0 * k, lz))
        ed.set(note, 'Width', 460.0)
        ed.set(note, 'PointSize', 16.0)
        rows.append(note)
    sc['children'] = rows + keep
    return scene


def build_package(archive):
    """The edited assets.xzp: Options gains the PC Settings button, the pause menu an
    Achievements button, and frontEnd_PC.xur,
    frontEnd_PCFx.xur (its Graphics page) and frontEnd_PCIn.xur (Controls & Audio) are added."""
    schema = load_schema()
    header, files = xzp_read(read_archive_file(archive, PACKAGE))
    names = [n.lower() for n, _, _ in files]
    if PC_SCENE.lower() in names:
        raise SystemExit('%s is already in the package' % PC_SCENE)
    i = names.index('frontend_options.xur')
    name, blob, trailer = files[i]
    pc = make_pc_scene(blob, schema).serialize()
    fx = make_pc_scene(blob, schema, 'Graphics', FX_ROWS, None).serialize()
    inp = make_pc_scene(blob, schema, 'Controls & Audio', IN_ROWS, None).serialize()
    acc = make_pc_scene(blob, schema, 'Accessibility', ACC_ROWS, None).serialize()
    files[i] = (name, edit_options(Scene(blob, schema)).serialize(), trailer)
    names = [n.lower() for n, _, _ in files]
    p = names.index(PAUSE_SCENE.lower())
    pause = edit_pause(Scene(files[p][1], schema)).serialize()
    Scene(pause, schema)
    files[p] = (files[p][0], pause, files[p][2])
    files.insert(i + 1, (PC_SCENE, pc, trailer))
    files.insert(i + 2, (FX_SCENE, fx, trailer))
    files.insert(i + 3, (IN_SCENE, inp, trailer))
    files.insert(i + 4, (ACC_SCENE, acc, trailer))
    rt = make_pc_scene(blob, schema, 'Ray Tracing', RT_ROWS, RT_NOTE).serialize()
    files.insert(i + 5, (RT_SCENE, rt, trailer))
    adv = make_pc_scene(blob, schema, 'Advanced', ADV_ROWS, ADV_NOTE).serialize()
    files.insert(i + 6, (ADV_SCENE, adv, trailer))
    hdr = make_pc_scene(blob, schema, 'HDR', HDR_ROWS, HDR_NOTE).serialize()
    files.insert(i + 7, (HDR_SCENE, hdr, trailer))
    Scene(hdr, schema)
    Scene(adv, schema)
    Scene(acc, schema)
    Scene(rt, schema)
    # The larger-subtitle HUD scenes, each with a copy of the HUD's string tables (one per
    # language folder) under its own name.
    names = [n.lower() for n, _, _ in files]
    h = names.index(HUD_SCENE.lower())
    hud_name, hud_blob, hud_trailer = files[h]
    tables = [(n, b, t) for n, b, t in files if n.lower().endswith(SEP + HUD_SCENE.lower()[:-4] + '.xus')]
    for k, (variant, size) in enumerate(SUBTITLE_SCENES):
        made = make_subtitle_scene(hud_blob, schema, size).serialize()
        Scene(made, schema)
        files.insert(h + 1 + k, (variant, made, hud_trailer))
    for n, b, t in tables:
        folder = n.rsplit(SEP, 1)[0]
        for variant, _ in SUBTITLE_SCENES:
            files.append((folder + SEP + variant[:-4] + '.xus', b, t))
    # The edited scenes must read back.
    Scene(files[i][1], schema)
    Scene(pc, schema)
    Scene(fx, schema)
    Scene(inp, schema)
    return xzp_write(header, files)


# ---------------------------------------------------------------------------------------------
# Commands


def cmd_schema(args):
    schema = schema_from_dump(args.dump)
    with open(SCHEMA_PATH, 'w', newline='\n') as f:
        json.dump(schema, f, indent=1, sort_keys=True)
        f.write('\n')
    print('%d classes -> %s' % (len(schema['classes']), SCHEMA_PATH))


def scene_strings(blob):
    """The STRN strings of a scene, read without the schema (for the `names` command)."""
    nsec = struct.unpack('>H', blob[18:20])[0]
    table = 20 + (40 if struct.unpack('>I', blob[8:12])[0] & 1 else 0)
    for i in range(nsec):
        tag, off, size = struct.unpack('>4sII', blob[table + 12 * i:table + 12 + 12 * i])
        if tag == b'STRN':
            b, p, out = blob[off:off + size], 0, []
            while p < len(b):
                n = struct.unpack('>H', b[p:p + 2])[0]
                out.append(b[p + 2:p + 2 + 2 * n].decode('utf-16-be'))
                p += 2 + 2 * n
            return out
    return []


def cmd_names(args):
    _, files = xzp_read(read_archive_file(args.archive, PACKAGE))
    names = set()
    for name, blob, _ in files:
        if name.lower().endswith('.xur') and blob[:4] == b'XUIB':
            names.update(s for s in scene_strings(blob) if s.isidentifier())
    for n in sorted(names):
        print(n)


def describe_value(scene, t, v):
    if t == T_STRING:
        return repr(scene.string(v))
    if t == T_FLOAT:
        return '%g' % struct.unpack('>f', struct.pack('>I', v))[0]
    if t in (T_VECTOR, T_QUAT):
        sec, n = ('VECT', 12) if t == T_VECTOR else ('QUAT', 16)
        raw = (scene.section(sec) or b'')[v * n:v * n + n]
        return '(' + ', '.join('%g' % f for f in struct.unpack('>%df' % (n // 4), raw)) + ')' if len(raw) == n else '#%d' % v
    if t == T_COLOR:
        return '#%08X' % v
    if t == T_BOOL:
        return str(bool(v))
    return str(v)


def describe_block(scene, block, defs, indent):
    by_name = {d['name']: d for d in defs}
    lines = []
    for e in block['values']:
        d = by_name[e['def']]
        for v in e['values']:
            if d['type'] == T_OBJECT:
                lines.append('%s%s:' % (' ' * indent, e['def']))
                lines += describe_block(scene, v['block'], d.get('nested', []), indent + 2)
            else:
                lines.append('%s%s = %s' % (' ' * indent, e['def'], describe_value(scene, d['type'], v)))
    return lines


def cmd_show(args):
    schema = load_schema()
    _, files = xzp_read(read_archive_file(args.archive, PACKAGE))
    if not args.scene:
        for n, b, _ in files:
            print('%8d  %s' % (len(b), n))
        return 0
    blob = next((b for n, b, _ in files if n.lower() == args.scene.lower()), None)
    if blob is None:
        raise SystemExit('%s is not in the package' % args.scene)
    scene = Scene(blob, schema)

    def walk(el, depth):
        pad = '  ' * depth
        print('%s%s' % (pad, el['class']))
        for b, c in zip(el.get('blocks', []), reversed(class_chain(schema, el['class']))):
            for line in describe_block(scene, b, c['defs'], len(pad) + 4):
                print(line)
        tl = el.get('timeline')
        if tl:
            print('%s    [timeline: %d named frames %s, %d element timelines]' % (
                pad, len(tl['frames']), [(scene.string(f[0]), f[1], f[2], scene.string(f[3]) if f[3] else None)
                                         for f in tl['frames']], len(tl['timelines'] or [])))
        for c in el.get('children', []):
            walk(c, depth + 1)
    walk(scene.root, 0)


def cmd_build(args):
    out = os.path.join(args.out, *PACKAGE.split('\\'))
    data = build_package(args.archive)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, 'wb') as f:
        f.write(data)
    print('%s: %d bytes (PC Settings page added)' % (out, len(data)))


def cmd_roundtrip(args):
    schema = load_schema()
    data = read_archive_file(args.archive, PACKAGE)
    header, files = xzp_read(data)
    ok = xzp_write(header, files) == data
    print('assets.xzp: %d files, package rebuild %s' % (len(files), 'identical' if ok else 'DIFFERENT'))
    scenes = [(n, b) for n, b, _ in files if n.lower().endswith('.xur')]
    bad = 0
    for name, blob in scenes:
        try:
            out = Scene(blob, schema).serialize()
            same = out == blob
        except Exception as e:  # report every scene, then fail
            print('  %-32s ERROR %s' % (name, e))
            bad += 1
            continue
        if not same:
            bad += 1
            first = next((i for i in range(min(len(out), len(blob))) if out[i] != blob[i]), min(len(out), len(blob)))
            print('  %-32s DIFFERENT (%d vs %d bytes, first difference at %d)' % (name, len(out), len(blob), first))
        elif args.verbose:
            print('  %-32s identical (%d bytes)' % (name, len(blob)))
    print('%d scenes: %d identical, %d not' % (len(scenes), len(scenes) - bad, bad))
    return 0 if ok and bad == 0 else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    s = sub.add_parser('schema', help='make xui_schema.json from a class-registry dump')
    s.add_argument('dump')
    s.set_defaults(fn=cmd_schema)
    s = sub.add_parser('names', help='list identifier-like scene strings (class name candidates) '
                       'for --dump-xui-schema')
    s.add_argument('archive', help='Layer0.Arch00')
    s.set_defaults(fn=cmd_names)
    s = sub.add_parser('build', help='write the edited assets.xzp under OUT (the mods folder)')
    s.add_argument('archive', help='Layer0.Arch00')
    s.add_argument('out', help='mods folder; the package goes to OUT\\global\\ui\\XUI\\assets.xzp')
    s.set_defaults(fn=cmd_build)
    s = sub.add_parser('show', help='list the package, or print the element tree of one scene')
    s.add_argument('archive', help='Layer0.Arch00')
    s.add_argument('scene', nargs='?')
    s.set_defaults(fn=cmd_show)
    s = sub.add_parser('roundtrip', help='parse and rewrite every scene in the archive; must be byte-identical')
    s.add_argument('archive', help='Layer0.Arch00')
    s.add_argument('-v', '--verbose', action='store_true')
    s.set_defaults(fn=cmd_roundtrip)
    args = ap.parse_args()
    sys.exit(args.fn(args) or 0)


if __name__ == '__main__':
    main()
