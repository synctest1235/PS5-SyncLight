#include <stdio.h>
#include <libavcodec/avcodec.h>

int main(void)
{
#ifdef __linux__
    FILE *log = fopen("ambilight-decoder.log", "w");
#else
    FILE *log = fopen("/data/ambilight-decoder.log", "w");
#endif

    if (!log)
        return 1;

    fprintf(log, "Decoder test started\n");
    fflush(log);

    const AVCodec *decoder = avcodec_find_decoder(AV_CODEC_ID_H264);

    if (!decoder) {
        fprintf(log, "ERROR: Decoder not found\n");
        fclose(log);
        return 1;
    }

    AVCodecContext *ctx = avcodec_alloc_context3(decoder);

    if (!ctx) {
        fprintf(log, "ERROR: Allocation failed\n");
        fclose(log);
        return 1;
    }

    if (avcodec_open2(ctx, decoder, NULL) < 0) {
        fprintf(log, "ERROR: Decoder initialization failed\n");
        avcodec_free_context(&ctx);
        fclose(log);
        return 1;
    }

    fprintf(log, "SUCCESS: H264 decoder initialized\n");
    printf("SUCCESS: H264 decoder initialized\n");

    avcodec_free_context(&ctx);
    fclose(log);

    return 0;
}
