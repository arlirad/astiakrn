/*
 * Userspace drawing smoke test.
 *
 * Opens /dev/gfx, takes the display as master, allocates two scanout
 * buffers, maps them and paints colour bars, flipping between them.  It
 * parks on vblank after the last flip so the drawing stays on screen for a
 * screenshot; the console is suspended for as long as it holds master.
 *
 * Any failure exits with a step number so the serial log names the step.
 */

#include <astia/api/gfx.h>

#include <sys/ioctl.h>
#include <sys/mman.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static void message(const char* text) {
    (void) write(1, text, strlen(text));
}

static void hex(unsigned long value) {
    char out[19];

    const char* digits = "0123456789abcdef";

    out[0] = '0';
    out[1] = 'x';

    for (int index = 0; index < 16; ++index) {
        const unsigned shift = (unsigned) (15 - index) * 4;

        out[2 + index] = digits[(value >> shift) & 0xf];
    }

    out[18] = '\n';

    (void) write(1, out, sizeof out);
}

static int fail(const char* where, long value) {
    message("gfx-draw: fail ");
    message(where);
    message("=");
    hex((unsigned long) value);

    return 1;
}

static void paint(unsigned char* pixels, unsigned width, unsigned height, unsigned pitch,
                  unsigned phase) {
    static const unsigned colours[4] = {
        0x00ff0000u, /* red */
        0x0000ff00u, /* green */
        0x000000ffu, /* blue */
        0x00ffffffu, /* white */
    };

    for (unsigned y = 0; y < height; ++y) {
        unsigned* row = (unsigned*) (pixels + (unsigned long) y * pitch);

        for (unsigned x = 0; x < width; ++x) {
            const unsigned band = (x * 4) / width;

            row[x] = colours[(band + phase) & 3];
        }
    }
}

static long flip(int fd, unsigned handle, unsigned flags) {
    struct gfx_flip request;

    memset(&request, 0, sizeof request);

    request.buffer.handle = handle;
    request.flags         = flags;

    return ioctl(fd, GFX_IOCTL_PAGE_FLIP, &request);
}

static int allocate(int fd, const struct gfx_info* info, struct gfx_alloc* request) {
    memset(request, 0, sizeof *request);

    request->desc.width  = info->width;
    request->desc.height = info->height;
    request->desc.format = info->format;
    request->desc.usage  = GFX_USAGE_CPU_WRITE | GFX_USAGE_SCANOUT;

    return ioctl(fd, GFX_IOCTL_ALLOC_BUFFER, request) < 0 ? -1 : 0;
}

static void marker(const char* text) {
    (void) write(1, text, strlen(text));
}

static int export_buffer(int fd, unsigned handle) {
    struct gfx_fd_export request;

    memset(&request, 0, sizeof request);

    request.buffer.handle = handle;

    if (ioctl(fd, GFX_IOCTL_EXPORT_BUFFER, &request) < 0)
        return -1;

    return request.fd;
}

int main(void) {
    const int fd = open("/dev/gfx", O_RDWR);
    if (fd < 0)
        return fail("open", errno);

    message("gfx-draw: fd=");
    hex((unsigned long) fd);

    struct gfx_info info;

    memset(&info, 0, sizeof info);

    if (ioctl(fd, GFX_IOCTL_GET_INFO, &info) < 0)
        return fail("info", errno);

    message("gfx-draw: mode=");
    hex(((unsigned long) info.width << 32) | info.height);

    long result = ioctl(fd, GFX_IOCTL_TAKE_MASTER, 0);
    if (result < 0)
        return fail("take", errno);

    marker("gfx-draw: master\n");

    /* The mode was read above; re-read it so the geometry stays authoritative
       after a handoff. */
    memset(&info, 0, sizeof info);

    if (ioctl(fd, GFX_IOCTL_GET_INFO, &info) < 0 || info.width == 0 || info.height == 0)
        return fail("mode", errno);

    struct gfx_alloc first;
    struct gfx_alloc second;

    if (allocate(fd, &info, &first) < 0)
        return 4;

    if (allocate(fd, &info, &second) < 0)
        return 5;

    struct gfx_scanout_desc scanout;

    memset(&scanout, 0, sizeof scanout);

    scanout.buffer.handle  = first.info.handle;
    scanout.width          = info.width;
    scanout.visible_height = info.height;
    scanout.pitch          = first.info.pitch;
    scanout.format         = first.info.format;

    if (ioctl(fd, GFX_IOCTL_CREATE_SCANOUT, &scanout) < 0)
        return 6;

    const int first_fd = export_buffer(fd, first.info.handle);
    if (first_fd < 0)
        return 13;

    unsigned char* first_pixels =
        mmap(0, first.info.size, PROT_READ | PROT_WRITE, MAP_SHARED, first_fd, 0);
    if (first_pixels == MAP_FAILED)
        return 7;

    paint(first_pixels, info.width, info.height, first.info.pitch, 0);

    if (flip(fd, second.info.handle, GFX_FLIP_BLOCK) < 0)
        return 8;

    const int second_fd = export_buffer(fd, second.info.handle);
    if (second_fd < 0)
        return 14;

    unsigned char* second_pixels =
        mmap(0, second.info.size, PROT_READ | PROT_WRITE, MAP_SHARED, second_fd, 0);
    if (second_pixels == MAP_FAILED)
        return 9;

    paint(second_pixels, info.width, info.height, second.info.pitch, 1);

    if (flip(fd, first.info.handle, GFX_FLIP_BLOCK) < 0)
        return 10;

    paint(first_pixels, info.width, info.height, first.info.pitch, 2);

    if (flip(fd, second.info.handle, GFX_FLIP_BLOCK) < 0)
        return 11;

    marker("gfx-draw: bars on screen\n");

    /* Park with the second buffer (phase 1) on screen. */
    for (;;) {
        struct gfx_vblank vblank;

        memset(&vblank, 0, sizeof vblank);

        if (ioctl(fd, GFX_IOCTL_WAIT_VBLANK, &vblank) < 0)
            return 12;
    }
}
