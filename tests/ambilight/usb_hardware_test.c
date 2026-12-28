
/* SyncLight multi-report USB LED test */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <dlfcn.h>
#include "usb_frame.h"
#include "usb_reports.h"

typedef struct {
    char unused[45];
    char message[3075];
} notify_t;

int sceKernelSendNotificationRequest(
    int, notify_t *, size_t, int);

static void say(const char *fmt, ...)
{
    notify_t req;
    memset(&req, 0, sizeof(req));

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(req.message, sizeof(req.message), fmt, ap);
    va_end(ap);

    sceKernelSendNotificationRequest(
        0, &req, sizeof(req), 0);

    printf("%s\n", req.message);
    fflush(stdout);

    FILE *f = fopen("/data/synctest.log", "a");

    if (f) {
        fprintf(f, "%s\n", req.message);
        fclose(f);
    }

    sleep(1);
}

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
        say("missing %s", name); \
        return 1; \
    }

int main(void)
{
    say("SyncLight multi-report test started");

    void *lib = dlopen("libSceUsbd.sprx", RTLD_NOW);

    if (!lib) {
        say("Cannot load USB library: %s", dlerror());
        return 1;
    }

    LOAD(usb_init, "sceUsbdInit");
    LOAD(usb_exit, "sceUsbdExit");
    LOAD(usb_open, "sceUsbdOpenDeviceWithVidPid");
    LOAD(usb_close, "sceUsbdClose");
    LOAD(usb_detach, "sceUsbdDetachKernelDriver");
    LOAD(usb_claim, "sceUsbdClaimInterface");
    LOAD(usb_release, "sceUsbdReleaseInterface");
    LOAD(usb_interrupt, "sceUsbdInterruptTransfer");

    say("USB library loaded");

    int rc = usb_init();

    if (rc < 0) {
        say("USB init failed: 0x%x", rc);
        return 1;
    }

    handle_t *h = usb_open(0x1a86, 0xfe07);

    if (!h) {
        say("LED strip not found");
        usb_exit();
        return 1;
    }

    say("LED strip found");
    say("detach: 0x%x", usb_detach(h, 0));

    rc = usb_claim(h, 0);
    say("claim: 0x%x", rc);

    if (rc != 0) {
        usb_close(h);
        usb_exit();
        return 1;
    }

    uint8_t rgb[32 * 18 * 3] = {0};
    uint8_t reports[REPORT_COUNT][REPORT_SIZE];

    // Generate an all-red test image
    for (int i = 0; i < 32 * 18; i++) {
        rgb[i * 3] = 240;
    }

    build_usb_frame(rgb, 1, reports);

    int successful = 0;

    for (int i = 0; i < REPORT_COUNT; i++) {
        int done = 0;

        rc = usb_interrupt(
            h, 1, reports[i],
            REPORT_SIZE, &done, 500);

        if (rc != 0 || done != REPORT_SIZE) {
            say("Report %d failed: rc=%d bytes=%d",
                i + 1, rc, done);
            break;
        }

        printf("Report %d sent: %d bytes\n",
               i + 1, done);

        successful++;
    }

    if (successful == REPORT_COUNT) {
        say("SUCCESS: All 3 USB reports sent");
    } else {
        say("ERROR: Only %d reports sent", successful);
    }

    sleep(5);

    usb_release(h, 0);
    usb_close(h);
    usb_exit();

    say("SyncLight hardware test finished");

    return successful == REPORT_COUNT ? 0 : 1;
}
