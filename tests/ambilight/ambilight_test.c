
#include "usb_frame.h"
#include <time.h>
#include <stdio.h>
#include <stdint.h>
#include <libavcodec/avcodec.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
#include "colour_map.h"

int main(void)
{
#ifdef __linux__
    FILE *file = fopen("tests/ambilight/ps5-test.h264", "rb");
#else
    freopen("/data/ambilight-test.log", "w", stdout);
    FILE *file = fopen("/data/ps5-test.h264", "rb");
#endif

    if (!file) {
        printf("ERROR: Cannot open gameplay sample\n");
        return 1;
    }

    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) return 1;

    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    AVCodecParserContext *parser = av_parser_init(AV_CODEC_ID_H264);
    AVFrame *frame = av_frame_alloc();
    AVPacket *packet = av_packet_alloc();

    if (!ctx || !parser || !frame || !packet) return 1;
    if (avcodec_open2(ctx, codec, NULL) < 0) return 1;

    uint8_t buffer[4096 + AV_INPUT_BUFFER_PADDING_SIZE] = {0};
    uint8_t rgb[32 * 18 * 3 + 64] = {0};
    uint8_t leds[LED_COUNT][3];
    uint8_t reports[REPORT_COUNT][REPORT_SIZE];

    int frames = 0;
    int usb_frames = 0;

    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);

    size_t bytes;

    while ((bytes = fread(buffer, 1, 4096, file)) > 0) {
        uint8_t *data = buffer;
        int remaining = (int)bytes;

        for (int i = 0; i < AV_INPUT_BUFFER_PADDING_SIZE; i++)
            buffer[bytes + i] = 0;

        while (remaining > 0) {
            int used = av_parser_parse2(
                parser, ctx,
                &packet->data, &packet->size,
                data, remaining,
                AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0
            );

            if (used < 0) return 1;

            data += used;
            remaining -= used;

            if (packet->size > 0 &&
                avcodec_send_packet(ctx, packet) == 0) {

                while (avcodec_receive_frame(ctx, frame) == 0) {

                    struct SwsContext *sws = sws_getContext(
                        frame->width, frame->height,
                        frame->format,
                        32, 18, AV_PIX_FMT_RGB24,
                        SWS_BILINEAR,
                        NULL, NULL, NULL
                    );

                    if (!sws) return 1;

                    uint8_t *dst[4] = {rgb, NULL, NULL, NULL};
                    int stride[4] = {32 * 3, 0, 0, 0};

                    int rows = sws_scale(
                        sws,
                        (const uint8_t *const *)frame->data,
                        frame->linesize,
                        0, frame->height,
                        dst, stride
                    );

                    sws_freeContext(sws);

                    if (rows != 18) return 1;

                    frames++;

                    // Convert gameplay colours to LED colours
                    map_colours(rgb, leds);

                    // Generate USB reports
                    build_usb_frame(
                        rgb,
                        (uint8_t)frames,
                        reports
                    );

                    if (reports[0][0] != 0x53 ||
                        reports[0][1] != 0x43) {
                        printf("ERROR: Invalid USB frame\n");
                        return 1;
                    }

                    usb_frames++;

                    if (frames == 1) {
                        printf("Resolution: %dx%d\n",
                               frame->width, frame->height);

                        printf("RGB sample: %u, %u, %u\n",
                               rgb[0], rgb[1], rgb[2]);

                        printf("RGB frame size: %d bytes\n",
                               32 * 18 * 3);

                        printf("\nLED COLOUR MAPPING\n");
                        printf("Total LEDs: %d\n", LED_COUNT);

                        for (int i = 0; i < LED_COUNT; i++) {
                            printf("LED %02d: R=%u G=%u B=%u\n",
                                   i + 1,
                                   leds[i][0],
                                   leds[i][1],
                                   leds[i][2]);
                        }

                        printf("\nUSB REPORT GENERATION\n");
                        printf("Reports per frame: %d\n",
                               REPORT_COUNT);

                        printf("Report size: %d bytes\n",
                               REPORT_SIZE);

                        printf("First USB report:\n");

                        for (int i = 0; i < REPORT_SIZE; i++) {
                            printf("%02X ", reports[0][i]);
                        }

                        printf("\n");
                        fflush(stdout);
                    }
                }
            }

            if (used == 0 && packet->size == 0)
                break;
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &end);

    double seconds = (end.tv_sec - start.tv_sec)
        + (end.tv_nsec - start.tv_nsec) / 1000000000.0;

    printf("\nDecoded frames: %d\n", frames);
    printf("USB frames generated: %d\n", usb_frames);
    printf("USB reports generated: %d\n",
           usb_frames * REPORT_COUNT);

    printf("Elapsed time: %.2f seconds\n", seconds);

    printf("Decoding speed: %.2f FPS\n",
           seconds > 0 ? frames / seconds : 0.0);

    av_parser_close(parser);
    avcodec_free_context(&ctx);
    av_frame_free(&frame);
    av_packet_free(&packet);
    fclose(file);

    if (frames == 0) {
        printf("ERROR: No frames decoded\n");
        return 1;
    }

    printf("SUCCESS: Gameplay decoded into RGB colours\n");

    printf("SUCCESS: All %d LED colours mapped\n",
           LED_COUNT);

    printf("SUCCESS: USB reports generated\n");

    fflush(stdout);
    return 0;
}
