/* Debug-only reference decoder for WMV3 movies (see README.md).
 *
 * usage: vc1ref <frames.bin> <extradata hex> <width> <height> [first frame] [last frame]
 * frames.bin: the video stream's frames (ASF media objects) in order, each as a u32 LE size
 * then the bytes (extract_frames.py writes it). Prints, for frames first..last, one line
 * per P-frame macroblock: "MB frame mb_x mb_y bit", the bit position (from the start of the
 * frame's data) where FFmpeg starts parsing that macroblock, followed by "  tag value bit"
 * lines for the steps inside it (patch_probe.py), then the decode result. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libavcodec/avcodec.h"
#include "libavutil/log.h"
#include "libavutil/mem.h"

static int g_frame = -1, g_first = 0, g_last = 0x7fffffff;

void vc1ref_probe(int mb_x, int mb_y, int bit)
{
    if (g_frame >= g_first && g_frame <= g_last)
        printf("MB %d %d %d %d\n", g_frame, mb_x, mb_y, bit);
}

void vc1ref_mark(int tag, int value, int bit)
{
    if (g_frame >= g_first && g_frame <= g_last)
        printf("  %c %08X %d\n", tag, (unsigned)value, bit);
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: vc1ref <frames.bin> <extradata hex> <width> <height> [first] [last]\n");
        return 2;
    }
    if (argc > 5) g_first = atoi(argv[5]);
    if (argc > 6) g_last = atoi(argv[6]);
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_WMV3);
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    size_t hexlen = strlen(argv[2]);
    ctx->extradata = av_mallocz(hexlen / 2 + AV_INPUT_BUFFER_PADDING_SIZE);
    ctx->extradata_size = (int)(hexlen / 2);
    for (size_t i = 0; i < hexlen / 2; i++) { unsigned b; sscanf(argv[2] + 2 * i, "%2x", &b); ctx->extradata[i] = (uint8_t)b; }
    ctx->width = atoi(argv[3]);
    ctx->height = atoi(argv[4]);
    ctx->thread_count = 1;
    ctx->err_recognition = AV_EF_EXPLODE;
    av_log_set_level(AV_LOG_ERROR);
    if (avcodec_open2(ctx, codec, NULL) < 0) { fprintf(stderr, "open failed\n"); return 1; }
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    for (g_frame = 0;; g_frame++) {
        uint32_t size;
        if (fread(&size, 4, 1, f) != 1) break;
        uint8_t *buf = av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
        if (fread(buf, 1, size, f) != size) break;
        av_packet_from_data(pkt, buf, (int)size);
        int ret = avcodec_send_packet(ctx, pkt);
        while (ret >= 0 && avcodec_receive_frame(ctx, frame) >= 0) av_frame_unref(frame);
        if (g_frame >= g_first && g_frame <= g_last)
            printf("FRAME %d size %u type %c result %d\n", g_frame, size,
                   av_get_picture_type_char(frame->pict_type ? frame->pict_type : AV_PICTURE_TYPE_NONE), ret);
        av_packet_unref(pkt);
        if (g_frame > g_last) break;
    }
    return 0;
}
