#include "fido-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FIDO)

#include <errno.h>
#include <stdio.h>

#if defined(__APPLE__)

#include <CoreFoundation/CoreFoundation.h>
#ifndef __BLOCKS__
typedef void (*dispatch_block_t)(void);
#endif
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDManager.h>

#define FIDO_QUEUE 128
#define FIDO_RUN_MODE CFSTR("dyna.fido")

struct fido_hid {
    IOHIDDeviceRef dev;
    CFRunLoopRef loop;
    size_t head;
    size_t count;
    int broken;
    uint8_t report[CTAP_PKT];
    uint8_t queue[FIDO_QUEUE][CTAP_PKT];
};

static void on_report(void* ctx, IOReturn result, void* sender, IOHIDReportType type, uint32_t id, uint8_t* report, CFIndex len)
{
    fido_hid_t* h = (fido_hid_t*)ctx;
    (void)sender;
    (void)type;
    (void)id;
    if (result != kIOReturnSuccess || len != CTAP_PKT || h->count == FIDO_QUEUE) {
        h->broken = 1;
        return;
    }
    memcpy(h->queue[(h->head + h->count) % FIDO_QUEUE], report, CTAP_PKT);
    h->count++;
}

static void on_removal(void* ctx, IOReturn result, void* sender)
{
    (void)result;
    (void)sender;
    ((fido_hid_t*)ctx)->broken = 1;
}

static int hid_send(void* u, const uint8_t pkt[CTAP_PKT])
{
    fido_hid_t* h = (fido_hid_t*)u;
    if (IOHIDDeviceSetReport(h->dev, kIOHIDReportTypeOutput, 0, pkt, CTAP_PKT) != kIOReturnSuccess)
        return -CTAP_E_TRANSPORT;
    return 0;
}

static int hid_recv(void* u, uint8_t pkt[CTAP_PKT], int timeout_ms)
{
    fido_hid_t* h = (fido_hid_t*)u;
    if (!h->count && !h->broken)
        CFRunLoopRunInMode(FIDO_RUN_MODE, (double)timeout_ms / 1000.0, true);
    if (h->count) {
        memcpy(pkt, h->queue[h->head], CTAP_PKT);
        h->head = (h->head + 1) % FIDO_QUEUE;
        h->count--;
        return 1;
    }
    return h->broken ? -CTAP_E_TRANSPORT : 0;
}

static uint32_t prop_u32(IOHIDDeviceRef dev, CFStringRef key)
{
    CFTypeRef v = IOHIDDeviceGetProperty(dev, key);
    int32_t n = 0;
    if (v && CFGetTypeID(v) == CFNumberGetTypeID() && !CFNumberGetValue((CFNumberRef)v, kCFNumberSInt32Type, &n))
        n = 0;
    return (uint32_t)n;
}

static void prop_str(IOHIDDeviceRef dev, CFStringRef key, char* out, size_t cap)
{
    CFTypeRef v = IOHIDDeviceGetProperty(dev, key);
    out[0] = 0;
    if (v && CFGetTypeID(v) == CFStringGetTypeID() && !CFStringGetCString((CFStringRef)v, out, (CFIndex)cap, kCFStringEncodingUTF8))
        out[0] = 0;
}

/* Returns an owned matching dictionary for the FIDO usage page and usage, or NULL. */
static CFDictionaryRef fido_matching(void)
{
    int page = (int)(CTAP_FIDO_USAGE >> 16), usage = (int)(CTAP_FIDO_USAGE & 0xFFFFu);
    CFNumberRef p = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &page);
    CFNumberRef q = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &usage);
    const void* keys[2];
    const void* values[2];
    CFDictionaryRef d = NULL;
    keys[0] = CFSTR(kIOHIDDeviceUsagePageKey);
    keys[1] = CFSTR(kIOHIDDeviceUsageKey);
    values[0] = p;
    values[1] = q;
    if (p && q)
        d = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (p)
        CFRelease(p);
    if (q)
        CFRelease(q);
    return d;
}

int fido_hid_list(fido_hid_info_t* out, size_t cap, size_t* n)
{
    IOHIDManagerRef mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    CFDictionaryRef match = fido_matching();
    CFSetRef set = NULL;
    const void** devs = NULL;
    CFIndex count = 0, i;
    int rc = CTAP_E_NOMEM;
    *n = 0;
    if (!mgr || !match)
        goto done;
    IOHIDManagerSetDeviceMatching(mgr, match);
    set = IOHIDManagerCopyDevices(mgr);
    rc = CTAP_OK;
    if (!set)
        goto done;
    count = CFSetGetCount(set);
    if (count <= 0)
        goto done;
    devs = (const void**)calloc((size_t)count, sizeof *devs);
    if (!devs) {
        rc = CTAP_E_NOMEM;
        goto done;
    }
    CFSetGetValues(set, devs);
    for (i = 0; i < count && *n < cap; i++) {
        IOHIDDeviceRef dev = (IOHIDDeviceRef)(uintptr_t)devs[i];
        fido_hid_info_t* d = &out[*n];
        uint64_t id = 0;
        if (IORegistryEntryGetRegistryEntryID(IOHIDDeviceGetService(dev), &id) != kIOReturnSuccess)
            continue;
        snprintf(d->path, sizeof d->path, "ioreg:%llu", (unsigned long long)id);
        d->vendor_id = prop_u32(dev, CFSTR(kIOHIDVendorIDKey));
        d->product_id = prop_u32(dev, CFSTR(kIOHIDProductIDKey));
        prop_str(dev, CFSTR(kIOHIDProductKey), d->product, sizeof d->product);
        prop_str(dev, CFSTR(kIOHIDManufacturerKey), d->manufacturer, sizeof d->manufacturer);
        (*n)++;
    }
done:
    free(devs);
    if (set)
        CFRelease(set);
    if (match)
        CFRelease(match);
    if (mgr)
        CFRelease(mgr);
    return rc;
}

int fido_hid_open(const char* path, fido_hid_t** out)
{
    unsigned long long id;
    char* end = NULL;
    io_service_t service;
    fido_hid_t* h;
    *out = NULL;
    if (strncmp(path, "ioreg:", 6) != 0 || path[6] < '0' || path[6] > '9')
        return CTAP_E_TRANSPORT;
    errno = 0;
    id = strtoull(path + 6, &end, 10);
    if (errno || !end || *end)
        return CTAP_E_TRANSPORT;
    h = (fido_hid_t*)calloc(1, sizeof *h);
    if (!h)
        return CTAP_E_NOMEM;
    service = IOServiceGetMatchingService(MACH_PORT_NULL, IORegistryEntryIDMatching(id));
    if (service) {
        h->dev = IOHIDDeviceCreate(kCFAllocatorDefault, service);
        IOObjectRelease(service);
    }
    if (!h->dev || !IOHIDDeviceConformsTo(h->dev, CTAP_FIDO_USAGE >> 16, CTAP_FIDO_USAGE & 0xFFFFu)
        || IOHIDDeviceOpen(h->dev, kIOHIDOptionsTypeNone) != kIOReturnSuccess) {
        if (h->dev)
            CFRelease(h->dev);
        free(h);
        return CTAP_E_TRANSPORT;
    }
    h->loop = CFRunLoopGetCurrent();
    IOHIDDeviceRegisterInputReportCallback(h->dev, h->report, CTAP_PKT, on_report, h);
    IOHIDDeviceRegisterRemovalCallback(h->dev, on_removal, h);
    IOHIDDeviceScheduleWithRunLoop(h->dev, h->loop, FIDO_RUN_MODE);
    *out = h;
    return CTAP_OK;
}

void fido_hid_close(fido_hid_t* h)
{
    if (!h)
        return;
    IOHIDDeviceUnscheduleFromRunLoop(h->dev, h->loop, FIDO_RUN_MODE);
    IOHIDDeviceRegisterRemovalCallback(h->dev, NULL, NULL);
    IOHIDDeviceClose(h->dev, kIOHIDOptionsTypeNone);
    CFRelease(h->dev);
    free(h);
}

#elif defined(__linux__)

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <linux/hidraw.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

struct fido_hid {
    int fd;
};

static int hid_send(void* u, const uint8_t pkt[CTAP_PKT])
{
    return ctap_fd_send(((fido_hid_t*)u)->fd, pkt);
}

static int hid_recv(void* u, uint8_t pkt[CTAP_PKT], int timeout_ms)
{
    return ctap_fd_recv(((fido_hid_t*)u)->fd, pkt, timeout_ms);
}

static int fd_is_fido(int fd)
{
    struct hidraw_report_descriptor d;
    struct stat st;
    int size = 0;
    if (fstat(fd, &st) || !S_ISCHR(st.st_mode) || ioctl(fd, HIDIOCGRDESCSIZE, &size) < 0 || size <= 0 || size > HID_MAX_DESCRIPTOR_SIZE)
        return 0;
    memset(&d, 0, sizeof d);
    d.size = (uint32_t)size;
    if (ioctl(fd, HIDIOCGRDESC, &d) < 0)
        return 0;
    return ctap_rdesc_is_fido(d.value, (size_t)size);
}

static int hidraw_path_ok(const char* path)
{
    size_t i, n = strlen(path);
    if (n < 12 || n > 15 || strncmp(path, "/dev/hidraw", 11) != 0)
        return 0;
    for (i = 11; i < n; i++) {
        if (path[i] < '0' || path[i] > '9')
            return 0;
    }
    return 1;
}

int fido_hid_list(fido_hid_info_t* out, size_t cap, size_t* n)
{
    DIR* dir = opendir("/dev");
    const struct dirent* e;
    *n = 0;
    if (!dir)
        return CTAP_E_TRANSPORT;
    while (*n < cap && (e = readdir(dir)) != NULL) {
        fido_hid_info_t* d = &out[*n];
        struct hidraw_devinfo info;
        char path[FIDO_PATH_MAX];
        int fd;
        if (strncmp(e->d_name, "hidraw", 6) != 0 || strlen(e->d_name) > 10)
            continue;
        snprintf(path, sizeof path, "/dev/%.10s", e->d_name);
        if (!hidraw_path_ok(path))
            continue;
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (fd_is_fido(fd)) {
            memset(d, 0, sizeof *d);
            memcpy(d->path, path, strlen(path) + 1);
            if (ioctl(fd, HIDIOCGRAWINFO, &info) >= 0) {
                d->vendor_id = (uint16_t)info.vendor;
                d->product_id = (uint16_t)info.product;
            }
            if (ioctl(fd, HIDIOCGRAWNAME(sizeof d->product - 1), d->product) < 0)
                d->product[0] = 0;
            (*n)++;
        }
        close(fd);
    }
    closedir(dir);
    return CTAP_OK;
}

int fido_hid_open(const char* path, fido_hid_t** out)
{
    fido_hid_t* h;
    int fd;
    *out = NULL;
    if (!hidraw_path_ok(path))
        return CTAP_E_TRANSPORT;
    h = (fido_hid_t*)calloc(1, sizeof *h);
    if (!h)
        return CTAP_E_NOMEM;
    fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0 || !fd_is_fido(fd)) {
        if (fd >= 0)
            close(fd);
        free(h);
        return CTAP_E_TRANSPORT;
    }
    h->fd = fd;
    *out = h;
    return CTAP_OK;
}

void fido_hid_close(fido_hid_t* h)
{
    if (!h)
        return;
    close(h->fd);
    free(h);
}

#else

struct fido_hid {
    int unused;
};

static int hid_send(void* u, const uint8_t pkt[CTAP_PKT])
{
    (void)u;
    (void)pkt;
    return -CTAP_E_UNSUPPORTED;
}

static int hid_recv(void* u, uint8_t pkt[CTAP_PKT], int timeout_ms)
{
    (void)u;
    (void)pkt;
    (void)timeout_ms;
    return -CTAP_E_UNSUPPORTED;
}

int fido_hid_list(fido_hid_info_t* out, size_t cap, size_t* n)
{
    (void)out;
    (void)cap;
    *n = 0;
    return CTAP_E_UNSUPPORTED;
}

int fido_hid_open(const char* path, fido_hid_t** out)
{
    (void)path;
    *out = NULL;
    return CTAP_E_UNSUPPORTED;
}

void fido_hid_close(fido_hid_t* h)
{
    free(h);
}

#endif

void fido_hid_bind(fido_hid_t* h, ctap_io_t* io)
{
    io->u = h;
    io->send = hid_send;
    io->recv = hid_recv;
}

#endif
