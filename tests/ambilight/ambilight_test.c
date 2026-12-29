
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <dlfcn.h>

#include <libavcodec/avcodec.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>

#include "usb_frame.h"

typedef struct handle handle_t;

static int (*usb_init)(void);
static void (*usb_exit)(void);
static handle_t *(*usb_open)(uint16_t, uint16_t);
static void (*usb_close)(handle_t *);
static int (*usb_detach)(handle_t *, int);
static int (*usb_claim)(handle_t *, int);
static int (*usb_release)(handle_t *, int);

static int (*usb_interrupt)(
    handle_t *, unsigned char, unsigned char *,
    int, int *, unsigned int);

#define LOAD(var, name) \
    if (!(*(void **)&var = dlsym(lib, name))) { \
        printf("ERROR: Missing %s\n", name); \
        goto cleanup; \
    }

int main(void)
{
    if (!freopen("/data/ambilight-test.log", "w", stdout))
        return 1;

    setvbuf(stdout, NULL, _IONBF, 0);

    printf("PS5 SyncLight playback test started\n");

    int result = 1;
    int initialized = 0;
    int claimed = 0;
    int frames = 0;
    int updates = 0;

    uint8_t sequence = 1;

    void *lib = NULL;
    handle_t *h = NULL;

    FILE *file = NULL;

    AVCodecContext *ctx = NULL;
    AVCodecParserContext *parser = NULL;
    AVFrame *frame = NULL;
    AVPacket *packet = NULL;
    struct SwsContext *sws = NULL;

    uint8_t buffer[4096 + AV_INPUT_BUFFER_PADDING_SIZE];
    uint8_t rgb[32 * 18 * 3 + 64] = {0};
    uint8_t reports[REPORT_COUNT][REPORT_SIZE];

    file = fopen("/data/ps5-test.h264", "rb");

    if (!file) {
        printf("ERROR: Recording not found\n");
        goto cleanup;
    }

    lib = dlopen("libSceUsbd.sprx", RTLD_NOW);

    if (!lib) {
        printf("ERROR: USB library unavailable\n");
        goto cleanup;
    }

    LOAD(usb_init, "sceUsbdInit");
    LOAD(usb_exit, "sceUsbdExit");
    LOAD(usb_open, "sceUsbdOpenDeviceWithVidPid");
    LOAD(usb_close, "sceUsbdClose");
    LOAD(usb_detach, "sceUsbdDetachKernelDriver");
    LOAD(usb_claim, "sceUsbdClaimInterface");
    LOAD(usb_release, "sceUsbdReleaseInterface");
    LOAD(usb_interrupt, "sceUsbdInterruptTransfer");

    if (usb_init() < 0) {
        printf("ERROR: USB initialization failed\n");
        goto cleanup;
    }

    initialized = 1;

    h = usb_open(0x1a86, 0xfe07);

    if (!h) {
        printf("ERROR: LED strip not found\n");
        goto cleanup;
    }

    printf("LED strip found\n");

    usb_detach(h, 0);

    if (usb_claim(h, 0) != 0) {
        printf("ERROR: USB claim failed\n");
        goto cleanup;
    }

    claimed = 1;

    const AVCodec *codec =
        avcodec_find_decoder(AV_CODEC_ID_H264);

    if (!codec)
        goto cleanup;

    ctx = avcodec_alloc_context3(codec);
    parser = av_parser_init(AV_CODEC_ID_H264);
    frame = av_frame_alloc();
    packet = av_packet_alloc();

    if (!ctx || !parser || !frame || !packet)
        goto cleanup;

    if (avcodec_open2(ctx, codec, NULL) < 0)
        goto cleanup;

    printf("Decoder initialized\n");
    printf("Starting LED playback\n");

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    size_t bytes;

    while ((bytes = fread(buffer, 1, 4096, file)) > 0) {

        memset(buffer + bytes, 0,
               AV_INPUT_BUFFER_PADDING_SIZE);

        uint8_t *data = buffer;
        int remaining = (int)bytes;

        while (remaining > 0) {

            int used = av_parser_parse2(
                parser, ctx,
                &packet->data,
                &packet->size,
                data, remaining,
                AV_NOPTS_VALUE,
                AV_NOPTS_VALUE, 0);

            if (used < 0)
                goto cleanup;

            data += used;
            remaining -= used;

            if (packet->size > 0 &&
                avcodec_send_packet(ctx, packet) == 0) {

                while (avcodec_receive_frame(ctx, frame) == 0) {

                    frames++;

                    // Update LEDs every second video frame.
                    if ((frames - 1) % 2 != 0)
                        continue;

                    sws = sws_getCachedContext(
                        sws,
                        frame->width,
                        frame->height,
                        frame->format,
                        32, 18,
                        AV_PIX_FMT_RGB24,
                        SWS_BILINEAR,
                        NULL, NULL, NULL);

                    if (!sws)
                        goto cleanup;

                    uint8_t *dst[4] = {
                        rgb, NULL, NULL, NULL
                    };

                    int stride[4] = {
                        32 * 3, 0, 0, 0
                    };

                    if (sws_scale(
                        sws,
                        (const uint8_t *const *)frame->data,
                        frame->linesize,
                        0, frame->height,
                        dst, stride) != 18)
                        goto cleanup;

                    build_usb_frame(
                        rgb, sequence, reports);

                    for (int i = 0; i < REPORT_COUNT; i++) {

                        int done = 0;

                        int rc = usb_interrupt(
                            h, 1, reports[i],
                            REPORT_SIZE, &done, 500);

                        if (rc != 0 || done != REPORT_SIZE) {
                            printf(
                                "ERROR: USB report %d failed\n",
                                i + 1);
                            goto cleanup;
                        }
                    }

                    updates++;
                    sequence = sequence % 254 + 1;

                    if (updates == 1 ||
                        updates % 30 == 0) {
                        printf("LED updates: %d\n", updates);
                    }

                    // Pace recorded playback at about 30 LED updates/sec.
                    struct timespec now;
                    clock_gettime(CLOCK_MONOTONIC, &now);

                    double elapsed =
                        (now.tv_sec - start.tv_sec) +
                        (now.tv_nsec - start.tv_nsec) / 1e9;

                    double wait =
                        updates / 30.0 - elapsed;

                    if (wait > 0 && wait < 1.0)
                        usleep((unsigned int)(wait * 1000000));
                }
            }

            if (used == 0 && packet->size == 0)
                break;
        }
    }

    printf("Decoded frames: %d\n", frames);
    printf("LED updates: %d\n", updates);
    printf("USB reports sent: %d\n",
           updates * REPORT_COUNT);

    if (updates > 0) {
        printf("SUCCESS: Ambilight playback completed\n");
        result = 0;
    }

cleanup:

    if (sws)
        sws_freeContext(sws);

    if (parser)
        av_parser_close(parser);

    avcodec_free_context(&ctx);
    av_frame_free(&frame);
    av_packet_free(&packet);

    if (file)
        fclose(file);

    if (claimed)
        usb_release(h, 0);

    if (h)
        usb_close(h);

    if (initialized)
        usb_exit();

    if (lib)
        dlclose(lib);

    printf("SyncLight test finished: %d\n", result);
    return result;
}
