#include <stdio.h>
#include <libavcodec/avcodec.h>

int main(void)
{
    const AVCodec *decoder =
        avcodec_find_decoder(AV_CODEC_ID_H264);

    if (!decoder) {
        printf("ERROR: H264 decoder not found\n");
        return 1;
    }

    AVCodecContext *ctx =
        avcodec_alloc_context3(decoder);

    if (!ctx) {
        printf("ERROR: Allocation failed\n");
        return 1;
    }

    if (avcodec_open2(ctx, decoder, NULL) < 0) {
        printf("ERROR: Decoder initialization failed\n");
        avcodec_free_context(&ctx);
        return 1;
    }

    printf("SUCCESS: H264 decoder initialized\n");

    avcodec_free_context(&ctx);
    return 0;
}
