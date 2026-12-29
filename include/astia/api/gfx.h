#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * astia/api/gfx.h - userspace display ABI for /dev/gfx.
 *
 * One character device exposes the display to a single master (a compositor).
 * Buffers are kernel objects identified by a per-open handle and shareable as
 * file descriptors; the display master flips them onto the scanout at vertical
 * blank and receives completion events on the same descriptor.
 *
 * The ABI is fixed-width and pointer-free so 32-bit and 64-bit userspace see
 * the same structures.  Reserved fields must be zero on input.  Every request
 * passes the exact structure size: through the syscall a mismatch is -EFAULT
 * (the ring validates before the device sees it), while malformed contents
 * are -EINVAL and an unknown request is -ENOTTY.
 *
 * This header is the contract: the ioctl numbers and structure layouts below
 * cannot change once a client ships.  The static assertions at the bottom are
 * part of the contract, not documentation.
 *
 * GFX_IOCTL_EXPORT_BUFFER installs a descriptor for one buffer: mmap() that
 * descriptor (offset 0, MAP_SHARED) to share its frames, pass it to another
 * process over a UNIX socket, and GFX_IOCTL_IMPORT_BUFFER there turns it back
 * into a handle for the same buffer - the handle aliases the shared buffer,
 * so writes through any holder are visible to all of them, not a private
 * copy.  mmap() of the device descriptor shares the front (currently scanned
 * out) buffer: offset must be 0, flags MAP_SHARED, and length at most the
 * buffer size reported by GFX_IOCTL_ALLOC_BUFFER.  Only the display master
 * may map it, and it reports size 0 until a scanout exists.  A mapping is a
 * snapshot of that buffer at mmap time - a later flip does not move it - and
 * msync() writes userspace pixels back where the display can read them.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* version                                                             */
/* ------------------------------------------------------------------ */

#define GFX_ABI_VERSION 1

/* ------------------------------------------------------------------ */
/* formats and usage                                                   */
/* ------------------------------------------------------------------ */

/* Value order, matching the DRM convention: XRGB8888 is 0xXXRRGGBB in a
   32-bit word, regardless of the byte order the scanout engine uses. */
enum gfx_format {
    GFX_FORMAT_XRGB8888 = 1,
    GFX_FORMAT_ARGB8888 = 2,
};

enum gfx_buffer_usage {
    GFX_USAGE_CPU_WRITE = 1u << 0,
    GFX_USAGE_SCANOUT   = 1u << 1,
};

/* ------------------------------------------------------------------ */
/* device information                                                  */
/* ------------------------------------------------------------------ */

struct gfx_info {
    uint32_t abi_version;
    uint32_t flags;
    uint32_t display_count; /* 1 in the current ABI */
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t format;      /* enum gfx_format */
    uint32_t max_buffers; /* per open context */
    uint64_t max_buffer_bytes;
    uint64_t vblank_sequence; /* current counter */
};

/* ------------------------------------------------------------------ */
/* buffer objects                                                      */
/* ------------------------------------------------------------------ */

struct gfx_buffer_desc {
    uint32_t width;
    uint32_t height;
    uint32_t pitch; /* 0 = driver chooses */
    uint32_t format;
    uint32_t usage;
    uint32_t reserved;
};

struct gfx_buffer_info {
    uint32_t handle;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t format;
    uint32_t reserved;
    uint64_t size; /* mmap length */
};

struct gfx_alloc {
    struct gfx_buffer_desc desc;
    struct gfx_buffer_info info; /* out */
};

struct gfx_handle {
    uint32_t handle;
    uint32_t reserved;
};

struct gfx_fd_export {
    struct gfx_handle buffer;
    int32_t           fd; /* out */
    uint32_t          reserved;
};

struct gfx_fd_import {
    int32_t                fd;
    uint32_t               reserved;
    struct gfx_buffer_info info; /* out */
};

/* Import a mappable external buffer (a PRIME/dmabuf descriptor) as a
   read-only handle.  The kernel keeps the backing file alive with the handle;
   the handle may be flipped with GFX_IOCTL_PAGE_FLIP when its geometry matches
   the display, and freed with GFX_IOCTL_FREE_BUFFER.  `offset` is relative to
   the start of the mapping; `stride` is in bytes. */
struct gfx_dmabuf_import {
    int32_t                fd;
    uint32_t               offset;
    uint32_t               width;
    uint32_t               height;
    uint32_t               stride;
    uint32_t               format; /* enum gfx_format */
    uint32_t               flags;  /* must be 0 */
    uint32_t               reserved;
    struct gfx_buffer_info info; /* out */
};

/* ------------------------------------------------------------------ */
/* scanout and page flips                                              */
/* ------------------------------------------------------------------ */

struct gfx_scanout_desc {
    struct gfx_handle buffer;
    uint32_t          width;
    uint32_t          visible_height;
    uint32_t          pitch;
    uint32_t          format;
    uint32_t          reserved;
};

enum gfx_flip_flags {
    GFX_FLIP_EVENT = 1u << 0, /* queue a completion event */
    GFX_FLIP_BLOCK = 1u << 1, /* wait for completion in the ioctl */
};

struct gfx_flip {
    struct gfx_handle buffer;
    uint32_t          flags;
    uint32_t          reserved;
    uint64_t          user_data; /* echoed in the event */
    uint64_t          sequence;  /* out: completion vblank (GFX_FLIP_BLOCK) */
};

struct gfx_vblank {
    uint64_t sequence; /* v1: must be 0 on input; out: observed */
    uint64_t reserved;
};

/* ------------------------------------------------------------------ */
/* events                                                              */
/* ------------------------------------------------------------------ */

enum gfx_event_type {
    GFX_EVENT_VBLANK        = 1,
    GFX_EVENT_FLIP_COMPLETE = 2,
    GFX_EVENT_MASTER_LOST   = 3,
    GFX_EVENT_OVERFLOW      = 4,
};

struct gfx_event {
    uint32_t type;
    uint32_t flags;
    uint64_t sequence;
    uint64_t user_data;
};

/*
 * Events are read from the same descriptor with read().  Each record is a
 * struct gfx_event and a read returns whole records only.  With O_NONBLOCK
 * and no pending event, read returns -EAGAIN; poll() reports POLLIN while an
 * event is pending.
 *
 * GFX_EVENT_MASTER_LOST ends master ownership: after it has been read and the
 * queue is empty, read() returns 0 (end of stream) and poll() reports
 * POLLERR.  Taking master again clears that state.
 *
 * GFX_EVENT_OVERFLOW is delivered lazily when events had to be dropped.  It
 * precedes the surviving queued events and its user_data is the number of
 * events dropped since the previous overflow report.
 */

/* ------------------------------------------------------------------ */
/* ioctl requests                                                      */
/* ------------------------------------------------------------------ */

/*
 * The argument of every request is the structure named below, passed with
 * its exact size.  Requests marked "none" take a null argument and size 0.
 *
 *   GFX_IOCTL_GET_INFO        gfx_info          out
 *   GFX_IOCTL_ALLOC_BUFFER    gfx_alloc         in/out
 *   GFX_IOCTL_FREE_BUFFER     gfx_handle        in
 *   GFX_IOCTL_EXPORT_BUFFER   gfx_fd_export     in/out
 *   GFX_IOCTL_IMPORT_BUFFER   gfx_fd_import     in/out
 *   GFX_IOCTL_IMPORT_DMABUF   gfx_dmabuf_import in/out
 *   GFX_IOCTL_CREATE_SCANOUT  gfx_scanout_desc  in
 *   GFX_IOCTL_DESTROY_SCANOUT none
 *   GFX_IOCTL_PAGE_FLIP       gfx_flip          in/out
 *   GFX_IOCTL_WAIT_VBLANK     gfx_vblank        in/out
 *   GFX_IOCTL_TAKE_MASTER     none
 *   GFX_IOCTL_DROP_MASTER     none
 */
#define GFX_IOCTL_GET_INFO 0x6701
#define GFX_IOCTL_ALLOC_BUFFER 0x6702
#define GFX_IOCTL_FREE_BUFFER 0x6703
#define GFX_IOCTL_EXPORT_BUFFER 0x6704
#define GFX_IOCTL_IMPORT_BUFFER 0x6705
#define GFX_IOCTL_CREATE_SCANOUT 0x6706
#define GFX_IOCTL_DESTROY_SCANOUT 0x6707
#define GFX_IOCTL_PAGE_FLIP 0x6708
#define GFX_IOCTL_WAIT_VBLANK 0x6709
#define GFX_IOCTL_TAKE_MASTER 0x670a
#define GFX_IOCTL_DROP_MASTER 0x670b
/* New requests use the Linux _IOWR encoding so libc's generic ioctl
   passthrough knows the payload size: _IOWR('g', 0x0c, struct gfx_dmabuf_import). */
#define GFX_IOCTL_IMPORT_DMABUF 0xC040670Cu

#ifdef __cplusplus
} /* extern "C" */
#endif

/* Layout contract.  C++ consumers use static_assert; C11 consumers use
   _Static_assert.  Older C has no compile-time form and skips the check. */
#if defined(__cplusplus)
#define GFX_LAYOUT_ASSERT(condition) static_assert(condition, #condition)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define GFX_LAYOUT_ASSERT(condition) _Static_assert(condition, #condition)
#else
#define GFX_LAYOUT_ASSERT(condition)
#endif

GFX_LAYOUT_ASSERT(sizeof(struct gfx_info) == 48);
GFX_LAYOUT_ASSERT(offsetof(struct gfx_info, max_buffer_bytes) == 32);
GFX_LAYOUT_ASSERT(offsetof(struct gfx_info, vblank_sequence) == 40);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_buffer_desc) == 24);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_buffer_info) == 32);
GFX_LAYOUT_ASSERT(offsetof(struct gfx_buffer_info, size) == 24);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_alloc) == 56);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_handle) == 8);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_fd_export) == 16);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_fd_import) == 40);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_dmabuf_import) == 64);
GFX_LAYOUT_ASSERT(offsetof(struct gfx_dmabuf_import, info) == 32);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_scanout_desc) == 28);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_flip) == 32);
GFX_LAYOUT_ASSERT(offsetof(struct gfx_flip, sequence) == 24);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_vblank) == 16);
GFX_LAYOUT_ASSERT(sizeof(struct gfx_event) == 24);
GFX_LAYOUT_ASSERT(offsetof(struct gfx_event, sequence) == 8);
