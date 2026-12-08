"""Copies FFmpeg's libavcodec/vc1_block.c with probe calls added (see vc1ref.c):
vc1ref_probe at the start of every P-frame macroblock, and vc1ref_mark at the steps of a
1MV P macroblock (skip/4MV flags, MV data, CBP and TTMB, each inter block).

usage: patch_probe.py <FFmpeg vc1_block.c> <output .c>
The submodule itself is never changed.
"""
import os, sys

src, out = sys.argv[1:3]
text = open(src, encoding='utf-8').read()

def insert(anchor, code, after=True):
    global text
    if text.count(anchor) != 1:
        sys.exit('anchor found %d times (update patch_probe.py for this FFmpeg version):\n%s' % (text.count(anchor), anchor))
    text = text.replace(anchor, anchor + code if after else code + anchor)

insert('static int vc1_decode_p_mb(VC1Context *v)\n{\n    MpegEncContext *s = &v->s;\n    GetBitContext *const gb = &v->gb;\n',
       '    vc1ref_probe(s->mb_x, s->mb_y, get_bits_count(gb));\n')
insert('        skipped = v->s.mbskip_table[mb_pos];\n\n    if (!fourmv) { /* 1MV mode */\n',
       '    vc1ref_mark(\'S\', skipped | fourmv << 1, get_bits_count(gb));\n')
insert('            GET_MVDATA(dmv_x, dmv_y);\n\n            if (s->mb_intra) {\n                s->cur_pic.motion_val[1][s->block_index[0]][0] = 0;',
       '            vc1ref_mark(\'M\', mb_has_coeffs | s->mb_intra << 1 | dmv_x << 8 | (dmv_y & 0xFF) << 20, get_bits_count(gb));\n',
       after=False)
insert('                                VC1_TTMB_VLC_BITS, 2);\n            if (!s->mb_intra) ff_vc1_mc_1mv(v, 0);\n',
       '            vc1ref_mark(\'C\', cbp | mquant << 8 | ttmb << 16, get_bits_count(gb));\n')
insert('                              int *ttmb_out)\n{\n    MpegEncContext *s = &v->s;\n    GetBitContext *const gb = &v->gb;\n',
       '    vc1ref_mark(\'B\', n, get_bits_count(gb));\n')
text = ('void vc1ref_probe(int mb_x, int mb_y, int bit);\n'
        'void vc1ref_mark(int tag, int value, int bit);\n') + text
os.makedirs(os.path.dirname(out), exist_ok=True)
open(out, 'w', encoding='utf-8', newline='\n').write(text)
