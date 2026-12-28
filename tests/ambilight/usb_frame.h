
#ifndef USB_FRAME_H
#define USB_FRAME_H

#include <stdint.h>
#include <string.h>

#define ZONE_COUNT 30
#define FRAME_SIZE 157
#define REPORT_SIZE 64
#define REPORT_COUNT 3

static void build_usb_frame(
    const uint8_t *rgb,
    uint8_t sequence,
    uint8_t reports[REPORT_COUNT][REPORT_SIZE])
{
    uint8_t frame[FRAME_SIZE] = {0};

    frame[0] = 0x53;
    frame[1] = 0x43;
    frame[2] = FRAME_SIZE >> 8;
    frame[3] = FRAME_SIZE & 0xff;
    frame[4] = sequence;
    frame[5] = 0x80;

    const int counts[] = {15, 30, 15};
    const int zones[] = {7, 16, 7};

    int led = 1;
    int offset = 6;

    for (int side = 0; side < 3; side++) {
        int count = counts[side];
        int n = zones[side];

        for (int i = 0; i < n; i++) {
            int first = led + i * count / n;
            int last = led + (i + 1) * count / n - 1;

            double pos = (i + 0.5) / n;
            int x, y;

            if (side == 0) {
                x = 30;
                y = (int)((1.0 - pos) * 18);
            } else if (side == 1) {
                x = (int)((1.0 - pos) * 32);
                y = 1;
            } else {
                x = 1;
                y = (int)(pos * 18);
            }

            int pixel = (y * 32 + x) * 3;

            frame[offset++] = first;
            frame[offset++] = rgb[pixel] / 3;
            frame[offset++] = rgb[pixel + 1] / 3;
            frame[offset++] = rgb[pixel + 2] / 3;
            frame[offset++] = last;
        }

        led += count;
    }

    uint8_t checksum = 0;

    for (int i = 0; i < FRAME_SIZE - 1; i++)
        checksum += frame[i];

    frame[FRAME_SIZE - 1] = checksum;

    memset(reports, 0, REPORT_COUNT * REPORT_SIZE);

    for (int i = 0; i < FRAME_SIZE; i++)
        reports[i / REPORT_SIZE][i % REPORT_SIZE] = frame[i];
}

#endif
