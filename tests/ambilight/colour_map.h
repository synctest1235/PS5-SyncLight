
#ifndef COLOUR_MAP_H
#define COLOUR_MAP_H

#include <stdint.h>

#define WIDTH 32
#define HEIGHT 18
#define LED_COUNT 60

static void map_colours(
    const uint8_t *rgb,
    uint8_t leds[LED_COUNT][3])
{
    for (int i = 0; i < LED_COUNT; i++) {
        int x, y;

        if (i < 15) {
            // Right: bottom to top
            x = WIDTH - 1;
            y = HEIGHT - 1 - (i * 17 / 14);
        }
        else if (i < 45) {
            // Top: right to left
            x = WIDTH - 1 - ((i - 15) * 31 / 29);
            y = 0;
        }
        else {
            // Left: top to bottom
            x = 0;
            y = (i - 45) * 17 / 14;
        }

        int offset = (y * WIDTH + x) * 3;

        for (int c = 0; c < 3; c++) {
            leds[i][c] = rgb[offset + c] / 3;
        }
    }
}

#endif
