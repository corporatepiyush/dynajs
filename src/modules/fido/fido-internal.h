#ifndef FIDO_INTERNAL_H
#define FIDO_INTERNAL_H

#include "dyna-nat.h"
#include "dyna-arg.h"
#include "core/dyn-harden.h"
#include "core/dyn-common.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FIDO)

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "core/dyn-ctapk.h"

#define FIDO_PATH_MAX 256
#define FIDO_DEVICES_MAX 64

typedef struct {
    char path[FIDO_PATH_MAX];
    char product[128];
    char manufacturer[128];
    uint32_t vendor_id;
    uint32_t product_id;
} fido_hid_info_t;

typedef struct fido_hid fido_hid_t;

/* Blocking, any thread; every int result is a CTAP_E_* code. */
DYN_MUST_USE int fido_hid_list(fido_hid_info_t* out, size_t cap, size_t* n);
DYN_MUST_USE int fido_hid_open(const char* path, fido_hid_t** out);
void fido_hid_close(fido_hid_t* h);
void fido_hid_bind(fido_hid_t* h, ctap_io_t* io);

extern const ctap_crypto_t fido_ossl;

/* Set by the C tests only: replaces the HID backend of every path-opened Authenticator. */
extern const ctap_io_t* fido_test_io;

#endif
#endif
