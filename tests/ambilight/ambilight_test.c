
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <dlfcn.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <libavcodec/avcodec.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>

#include "usb_frame.h"

#define LIVE_PORT 7520
#define TEST_SECONDS 30
#define UPDATE_INTERVAL 33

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

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);

    return (uint64_t)ts.tv_sec * 1000 +
           ts.tv_nsec / 1000000;
}

static int connect_stream(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0)
        return -1;

    struct timeval timeout = {3, 0};

    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                   &timeout, sizeof(timeout)) != 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
                   &timeout, sizeof(timeout)) != 0) {
        close(fd);
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));

    addr.sin_family = AF_INET;
    addr.sin_port = htons(LIVE_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr,
                sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    const char *request =
        "GET /video.h264 HTTP/1.0\r\n"
        "Host: 127.0.0.1:7520\r\n"
        "Connection: close\r\n\r\n";

    size_t length = strlen(request);
    size_t sent = 0;

    while (sent < length) {
        ssize_t n = send(fd, request + sent,
                         length - sent, 0);

        if (n <= 0) {
            close(fd);
            return -1;
        }

        sent += (size_t)n;
    }

    // Read the HTTP headers before decoding video.
    char header[8192] = {0};
    size_t used = 0;
    int complete = 0;

    while (used < sizeof(header) - 1) {

        if (recv(fd, header + used, 1, 0) != 1)
            break;

        used++;

        if (used >= 4 &&
            memcmp(header + used - 4,
                   "\r\n\r\n", 4) == 0) {
            complete = 1;
            break;
        }
    }

    int status = 0;
    sscanf(header, "HTTP/%*s %d", &status);

    printf("HTTP status: %d\n", status);

    if (!complete || status != 200) {
        close(fd);
        return -1;
    }

    // This test expects a raw H264 HTTP response.
    for (char *p = header; *p; p++) {
        if ((p == header || p[-1] == '\n') &&
            strncasecmp(p, "Transfer-Encoding:", 18) == 0) {
            printf("ERROR: Unsupported HTTP transfer encoding\n");
            close(fd);
            return -1;
        }
    }

    return fd;
}

int main(void)
{
    if (!freopen("/data/ambilight-live.log", "w", stdout))
        return 1;

    setvbuf(stdout, NULL, _IONBF, 0);

    printf("PS5 SyncLight live test started\n");

    int result = 1;
    int initialized = 0;
    int claimed = 0;
    int frames = 0;
    int updates = 0;
    int fd = -1;

    uint8_t sequence = 1;

    void *lib = NULL;
    handle_t *h = NULL;

    AVCodecContext *ctx = NULL;
    AVCodecParserContext *parser = NULL;
    AVFrame *frame = NULL;
    AVPacket *packet = NULL;
    struct SwsContext *sws = NULL;

    uint8_t buffer[4096 + AV_INPUT_BUFFER_PADDING_SIZE];
    uint8_t rgb[32 * 18 * 3 + 64] = {0};
    uint8_t reports[REPORT_COUNT][REPORT_SIZE];

    fd = connect_stream();

    if (fd < 0) {
        printf("ERROR: Cannot connect to PBS stream\n");
        goto cleanup;
    }

    printf("Live video stream connected\n");

    lib = dlopen("libSceUsbd.sprx", RTLD_NOW);

    if (!lib)
        goto cleanup;

    LOAD(usb_init, "sceUsbdInit");
    LOAD(usb_exit, "sceUsbdExit");
    LOAD(usb_open, "sceUsbdOpenDeviceWithVidPid");
    LOAD(usb_close, "sceUsbdClose");
    LOAD(usb_detach, "sceUsbdDetachKernelDriver");
    LOAD(usb_claim, "sceUsbdClaimInterface");
    LOAD(usb_release, "sceUsbdReleaseInterface");
    LOAD(usb_interrupt, "sceUsbdInterruptTransfer");

    if (usb_init() < 0)
        goto cleanup;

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
    printf("Starting 30-second live Ambilight test\n");

    uint64_t start = now_ms();
    uint64_t last_update = 0;

    while (now_ms() - start < TEST_SECONDS * 1000) {

        ssize_t bytes = recv(fd, buffer, 4096, 0);

        if (bytes <= 0) {
            printf("ERROR: Stream interrupted: %zd\n", bytes);
            goto cleanup;
        }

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

                    uint64_t now = now_ms();

                    if (last_update &&
                        now - last_update < UPDATE_INTERVAL)
                        continue;

                    last_update = now;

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
                            printf("ERROR: USB transfer failed\n");
                            goto cleanup;
                        }
                    }

                    updates++;
                    sequence = sequence % 254 + 1;

                    if (updates == 1 ||
                        updates % 30 == 0) {
                        printf("Frames: %d | LED updates: %d\n",
                               frames, updates);
                    }
                }
            }

            if (used == 0 && packet->size == 0)
                break;
        }
    }

    printf("Decoded frames: %d\n", frames);
    printf("Total LED updates: %d\n", updates);

    if (updates > 0) {
        printf("SUCCESS: Live Ambilight test completed\n");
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

    if (claimed)
        usb_release(h, 0);

    if (h)
        usb_close(h);

    if (initialized)
        usb_exit();

    if (lib)
        dlclose(lib);

    if (fd >= 0)
        close(fd);

    printf("Live test finished: %d\n", result);

    return result;
}
