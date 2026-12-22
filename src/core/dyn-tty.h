#ifndef DYN_TTY_H
#define DYN_TTY_H

#include "dyn-termkeys.h"

#include <stddef.h>
#include <stdint.h>
#include <termios.h>

#define DYN_TTY_UNDO_MAX 192
#define DYN_TTY_QUERY_MAX 256
#define DYN_TTY_SLOTS 16
#define DYN_TTY_VERSION_MAX 96

#define DYN_TTY_ALT 1u
#define DYN_TTY_PASTE 2u
#define DYN_TTY_FOCUS 4u
#define DYN_TTY_RESIZE 8u
#define DYN_TTY_SCHEME 16u
#define DYN_TTY_HIDE_CURSOR 32u
#define DYN_TTY_MOK 64u
#define DYN_TTY_BITS_ALL 127u

#define DYN_TTY_MOUSE_OFF 0u
#define DYN_TTY_MOUSE_CLICK 1u
#define DYN_TTY_MOUSE_DRAG 2u
#define DYN_TTY_MOUSE_ANY 3u

/* The terminal state a session turned on: DYN_TTY_* bits, mouse level (SGR encoding), kitty keyboard flags pushed (0 = none). */
typedef struct {
    unsigned bits, mouse, kitty;
} dyn_tty_modes_t;

/* Bytes that move the terminal from *cur to *want, then *cur = *want; a mode already in place emits nothing. Returns the byte count,
   or -1 when cap is too small or *want has an unknown bit, mouse level above 3 or kitty flags above 31 (*cur unchanged). */
ptrdiff_t dyn_tty_modes_apply(dyn_tty_modes_t* cur, const dyn_tty_modes_t* want, uint8_t* out, size_t cap);

/* Bytes that turn every mode of *cur off, last turned on first off (not applied to *cur); at most DYN_TTY_UNDO_MAX. */
size_t dyn_tty_modes_undo(const dyn_tty_modes_t* cur, uint8_t* out, size_t cap);

/* Raw input attributes from in: no echo, line editing, flow control or CR mapping, 8 bits, OPOST kept; isig keeps signal keys. */
void dyn_tty_raw_attrs(const struct termios* in, struct termios* out, int isig);

/* Probe replies that matter, filled in as the terminal answers; every flag is 0 until a reply proves it (unknown = off). */
typedef struct {
    uint8_t complete, kitty, sync, paste, focus, sgr_mouse, resize, scheme_mode;
    uint8_t scheme, has_fg, has_bg, has_pixels, nda1, version_len;
    uint8_t kitty_flags;
    uint16_t fg[3], bg[3];
    int32_t da1[8];
    uint32_t pixel_w, pixel_h;
    uint8_t version[DYN_TTY_VERSION_MAX];
} dyn_tty_caps_t;

typedef struct {
    dyn_tty_caps_t caps;
    int64_t deadline;
    uint8_t done;
} dyn_tty_probe_t;

/* Writes the query batch (DECRQM, kitty flags, XTVERSION, OSC 10/11, colour scheme, cell size, DA1 last) and arms the deadline. */
size_t dyn_tty_probe_begin(dyn_tty_probe_t* p, int64_t now_ms, int64_t timeout_ms, uint8_t* out, size_t cap);

/* Takes a decoded event: returns 1 when it was a reply to the batch (consumed), 0 for anything else; the DA1 reply ends the probe. */
int dyn_tty_probe_feed(dyn_tty_probe_t* p, const tk_event_t* ev);

/* Returns 1 once the probe is over (DA1 seen, or now_ms reached the deadline: then caps hold only what answered). */
int dyn_tty_probe_poll(dyn_tty_probe_t* p, int64_t now_ms);

/* Arms restore for fd: the saved attributes, and winch_fd (pipe write end, or -1) gets a byte on every SIGWINCH; slot 0.. or -errno. */
int dyn_tty_arm(int fd, const struct termios* saved, int winch_fd);

/* Replaces the bytes written to fd before the attributes are restored; one atomic switch, safe against a signal at any point. */
void dyn_tty_set_undo(int slot, const uint8_t* undo, size_t n);

/* Forgets the slot without restoring (the caller restored or closed the terminal). */
void dyn_tty_disarm(int slot);

/* Bounded blocking write for restore paths: retries EINTR and waits for POLLOUT up to about a second; async-signal-safe. */
void dyn_tty_write_all(int fd, const uint8_t* p, size_t n);

/* Writes the undo bytes, restores the attributes and disarms; async-signal-safe, once per slot. */
void dyn_tty_restore(int slot);

/* dyn_tty_restore for every armed slot of this process; async-signal-safe. */
void dyn_tty_restore_all(void);

/* Installs the process-wide guards once: atexit, TERM/HUP/INT/QUIT and fatal-signal handlers (only over SIG_DFL), the --timeout-ms hard stop hook. */
int dyn_tty_install(void);

/* Starts the watcher process that restores the terminal when this process dies by SIGKILL; pipe write end for dyn_tty_watch_*, or -errno. */
int dyn_tty_watch_start(int tty_fd);

/* Hands the watcher the attributes (S) and undo bytes (U) to restore with; 0 or -errno. */
int dyn_tty_watch_state(int wfd, const struct termios* saved, const uint8_t* undo, size_t n);

/* Tells the watcher the terminal was restored (it exits without touching it) and closes the pipe. */
void dyn_tty_watch_stop(int wfd);

#endif
