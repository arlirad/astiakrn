#pragma once

/*
 * astia/api/vt.h - virtual terminal control.
 *
 * The ioctls a program issues on /dev/ttvN to inspect or switch the active
 * virtual terminal.  Values follow Linux <linux/vt.h> so portable console
 * tools keep working; terminal numbers are 1-based there (VT 1 is ttv0).
 */

#ifdef __cplusplus
extern "C" {
#endif

#define VT_OPENQRY 0x5600    /* get a free VT number (int) */
#define VT_GETSTATE 0x5603   /* state of all VTs (struct vt_stat) */
#define VT_ACTIVATE 0x5606   /* make VT n (int) the active one */
#define VT_WAITACTIVE 0x5607 /* wait until VT n is active (int) */

struct vt_stat {
    unsigned short v_active; /* active VT */
    unsigned short v_signal; /* signal to send */
    unsigned short v_state;  /* bit mask of open VTs */
};

#ifdef __cplusplus
}
#endif
