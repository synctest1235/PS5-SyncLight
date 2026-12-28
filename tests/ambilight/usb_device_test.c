
#include <stdio.h>
#include <stdint.h>
#include "usb_frame.h"

int main(void)
{
    uint8_t rgb[32 * 18 * 3] = {0};
    uint8_t reports[REPORT_COUNT][REPORT_SIZE];
    uint8_t frame[FRAME_SIZE];

    for (int i = 0; i < 32 * 18; i++) {
        rgb[i * 3] = 240;
    }

    build_usb_frame(rgb, 1, reports);

    for (int i = 0; i < FRAME_SIZE; i++) {
        frame[i] = reports[i / REPORT_SIZE]
                          [i % REPORT_SIZE];
    }

    uint8_t sum = 0;

    for (int i = 0; i < FRAME_SIZE - 1; i++) {
        sum += frame[i];
    }

    if (sum != frame[FRAME_SIZE - 1]) {
        printf("ERROR: Invalid checksum\n");
        return 1;
    }

    int expected = 1;

    for (int i = 0; i < ZONE_COUNT; i++) {
        int offset = 6 + i * 5;
        int first = frame[offset];
        int last = frame[offset + 4];

        if (first != expected ||
            last < first || last > 60) {
            printf("ERROR: Invalid LED range\n");
            return 1;
        }

        expected = last + 1;
    }

    if (expected != 61)
        return 1;

    printf("SUCCESS: Checksum valid\n");
    printf("SUCCESS: All 60 LEDs covered\n");
    return 0;
}
