
#ifndef USB_REPORTS_H
#define USB_REPORTS_H

#include <stdint.h>
#include <stdio.h>
#include "usb_frame.h"

static int send_reports(
    void *device,
    int (*write_report)(void *, const uint8_t *, int),
    uint8_t reports[REPORT_COUNT][REPORT_SIZE])
{
    for (int i = 0; i < REPORT_COUNT; i++) {
        int sent = write_report(
            device, reports[i], REPORT_SIZE
        );

        if (sent != REPORT_SIZE) {
            printf("ERROR: Report %d failed\n", i + 1);
            return -1;
        }
    }

    return 0;
}

#endif
