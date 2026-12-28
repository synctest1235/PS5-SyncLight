
#include <stdio.h>
#include <stdint.h>
#include "usb_frame.h"

int main(void)
{
    uint8_t rgb[32 * 18 * 3] = {0};
    uint8_t reports[REPORT_COUNT][REPORT_SIZE];

    for (int y = 0; y < 18; y++) {
        for (int x = 0; x < 32; x++) {
            int p = (y * 32 + x) * 3;

            if (x >= 24)
                rgb[p + 2] = 240;
            else if (x <= 7)
                rgb[p] = 240;
            else
                rgb[p + 1] = 240;
        }
    }

    build_usb_frame(rgb, 1, reports);

    for (int i = 0; i < REPORT_COUNT; i++) {
        printf("Report %d:\n", i + 1);

        for (int j = 0; j < REPORT_SIZE; j++)
            printf("%02X ", reports[i][j]);

        printf("\n");
    }

    printf("SUCCESS: Generated %d USB reports\n",
           REPORT_COUNT);

    return 0;
}
