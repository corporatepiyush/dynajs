#include "http-static-open.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_HTTP)

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

dyn_static_root_t* dyn_static_root_new(const char* dir)
{
    dyn_static_root_t* r = (dyn_static_root_t*)calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    r->dir = strdup(dir);
    if (!r->dir) {
        free(r);
        return NULL;
    }
    r->root_fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    return r;
}

void dyn_static_root_free(dyn_static_root_t* r)
{
    if (!r)
        return;
    if (r->root_fd >= 0)
        close(r->root_fd);
    free(r->dir);
    free(r);
}

static int open_walk_from(int root_fd, const char* rel, int* status)
{
    int cur_fd = root_fd;
    const char* p = rel;

    for (;;) {
        const char* slash = strchr(p, '/');
        size_t seglen = slash ? (size_t)(slash - p) : strlen(p);
        int is_dir = (slash != NULL);
        char seg[256];
        int next_fd;

        if (seglen == 0 || seglen >= sizeof(seg)) {
            *status = seglen == 0 ? 403 : 404;
            if (cur_fd != root_fd)
                close(cur_fd);
            return -1;
        }
        if ((seglen == 1 && p[0] == '.') || (seglen == 2 && p[0] == '.' && p[1] == '.')) {
            *status = 403;
            if (cur_fd != root_fd)
                close(cur_fd);
            return -1;
        }
        memcpy(seg, p, seglen);
        seg[seglen] = '\0';
        next_fd = openat(cur_fd, seg,
            O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (is_dir ? O_DIRECTORY : 0));
        if (cur_fd != root_fd)
            close(cur_fd);
        if (next_fd < 0) {
            int e = errno;
            if (e == ELOOP || e == EACCES || e == EPERM)
                *status = 403;
            else if (e == ENOENT || e == ENOTDIR || e == ENAMETOOLONG)
                *status = 404;
            else
                *status = 500;
            return -1;
        }
        if (!is_dir)
            return next_fd;
        cur_fd = next_fd;
        p = slash + 1;
    }
}

int dyn_static_open(dyn_static_root_t* r, const char* rel, int* status)
{
    int tmp_root = -1;
    int fd;

    if (!r || !rel || rel[0] == '\0' || rel[0] == '/') {
        *status = 403;
        return -1;
    }
    if (r->root_fd >= 0)
        return open_walk_from(r->root_fd, rel, status);
    tmp_root = open(r->dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (tmp_root < 0) {
        *status = 404;
        return -1;
    }
    fd = open_walk_from(tmp_root, rel, status);
    close(tmp_root);
    return fd;
}
#endif
