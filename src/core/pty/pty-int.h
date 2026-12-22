#ifndef DYN_PTY_INT_H
#define DYN_PTY_INT_H

#include "pty.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct dyn_pty {
    int mfd, efd, slot;
    pid_t pid;
    unsigned gen;
    int hup, reaped, exec_state, code, sig;
    uint8_t* rbuf;
    size_t rmax, rcap, rhead, rlen;
    uint8_t* wbuf;
    size_t wmax, wcap, whead, wlen;
    uint64_t accepted, delivered;
};

unsigned dyn_pty_generation(void);
int dyn_pty_reg_add(int fd);
void dyn_pty_reg_del(int slot, int fd);
int dyn_pty_open_pair(int* master, int* slave);
int dyn_pty_orphan_add(pid_t pid);
void dyn_pty_reap_later(pid_t pid);
void dyn_pty_orphan_reset(void);

#endif
