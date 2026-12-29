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
    r->root_fd = -1;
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

static int static_path_inside(const char* root_real, size_t rlen, const char* target_real)
{
    if (strcmp(target_real, root_real) == 0)
        return 1;
    if (rlen == 1 && root_real[0] == '/')
        return target_real[0] == '/';
    return strncmp(target_real, root_real, rlen) == 0 && target_real[rlen] == '/';
}

int dyn_static_open(dyn_static_root_t* r, const char* rel, int* status)
{
    char root_real[PATH_MAX];
    char cand[PATH_MAX];
    char target_real[PATH_MAX];
    size_t rlen;
    int n, fd;

    if (!r || !r->dir || !rel || rel[0] == '\0' || rel[0] == '/') {
        *status = 403;
        return -1;
    }
    if (!realpath(r->dir, root_real)) {
        int e = errno;
        *status = (e == EACCES || e == EPERM) ? 403 : 404;
        return -1;
    }
    rlen = strlen(root_real);
    while (rlen > 1 && root_real[rlen - 1] == '/')
        root_real[--rlen] = '\0';

    n = snprintf(cand, sizeof(cand), "%s/%s", root_real, rel);
    if (n < 0 || (size_t)n >= sizeof(cand)) {
        *status = 404;
        return -1;
    }
    if (!realpath(cand, target_real)) {
        int e = errno;
        if (e == EACCES || e == EPERM)
            *status = 403;
        else if (e == ENOENT || e == ENOTDIR || e == ELOOP || e == ENAMETOOLONG)
            *status = 404;
        else
            *status = 500;
        return -1;
    }
    if (!static_path_inside(root_real, rlen, target_real)) {
        *status = 403;
        return -1;
    }
    fd = open(target_real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        int e = errno;
        if (e == ELOOP || e == EACCES || e == EPERM)
            *status = 403;
        else if (e == ENOENT || e == ENOTDIR || e == ENAMETOOLONG)
            *status = 404;
        else
            *status = 500;
        return -1;
    }
    return fd;
}
#endif
