"""Writes the video frames (ASF media objects) of a .wmv as frames.bin for vc1ref.c, and prints
the video stream's size and codec extradata.

usage: py -I extract_frames.py <movie.wmv> <frames.bin>
"""
import struct, sys, uuid

d = open(sys.argv[1], 'rb').read()
guid = lambda b: str(uuid.UUID(bytes_le=bytes(b)))
HDR_SP = 'b7dc0791-a9b7-11cf-8ee6-00c00c205365'   # stream properties
HDR_FP = '8cabdca1-a947-11cf-8ee4-00c00c205365'   # file properties
VIDEO = 'bc19efc0-5b4d-11cf-a8fd-00805f5c442b'
DATA = '75b22636-668e-11cf-a6d9-00aa0062ce6c'

size = struct.unpack_from('<Q', d, 16)[0]
count = struct.unpack_from('<I', d, 24)[0]
p, packet_size, video = 30, None, None
for _ in range(count):
    g, sz = guid(d[p:p + 16]), struct.unpack_from('<Q', d, p + 16)[0]
    if g == HDR_FP:
        packet_size = struct.unpack_from('<I', d, p + 24 + 68)[0]
    if g == HDR_SP and guid(d[p + 24:p + 40]) == VIDEO:
        video = struct.unpack_from('<H', d, p + 72)[0] & 0x7F
        bi = p + 78 + 11
        bsz = struct.unpack_from('<I', d, bi)[0]
        w, h = struct.unpack_from('<ii', d, bi + 4)
        print('video stream', video, d[bi + 16:bi + 20].decode(), w, h, 'extradata', d[bi + 40:bi + bsz].hex())
    p += sz
assert guid(d[size:size + 16]) == DATA and video is not None
total = struct.unpack_from('<Q', d, size + 40)[0]
p = size + 50

def vlen(t, off):
    if t == 0: return 0, 0
    if t == 1: return d[off], 1
    if t == 2: return struct.unpack_from('<H', d, off)[0], 2
    return struct.unpack_from('<I', d, off)[0], 4

objects = {}  # media object number -> bytearray (fragments placed at their offsets)
order = []
for i in range(total):
    base = q = p + i * packet_size
    ec = d[q]; q += 1
    if ec & 0x80: q += ec & 0x0F
    lt, pt = d[q], d[q + 1]; q += 2
    multi, seqt, padt, plt = lt & 1, (lt >> 1) & 3, (lt >> 3) & 3, (lt >> 5) & 3
    rlt, offt, mnt = pt & 3, (pt >> 2) & 3, (pt >> 4) & 3
    plen, k = vlen(plt, q); q += k
    _, k = vlen(seqt, q); q += k
    pad, k = vlen(padt, q); q += k
    q += 6
    if multi:
        pf = d[q]; q += 1
        n, plt2 = pf & 0x3F, (pf >> 6) & 3
    else:
        n = 1
    for _ in range(n):
        sn = d[q] & 0x7F; q += 1
        mo, k = vlen(mnt, q); q += k
        off, k = vlen(offt, q); q += k
        rl, k = vlen(rlt, q); q += k
        osz = struct.unpack_from('<I', d, q)[0] if rl >= 8 else None
        q += rl
        if multi:
            L, k = vlen(plt2, q); q += k
        else:
            L = (plen or packet_size) - (q - base) - pad
        if sn == video:
            if mo not in objects:
                objects[mo] = bytearray(osz)
                order.append(mo)
            objects[mo][off:off + L] = d[q:q + L]
        q += L
with open(sys.argv[2], 'wb') as fh:
    for mo in order:
        fh.write(struct.pack('<I', len(objects[mo])) + objects[mo])
print('frames', len(order))
