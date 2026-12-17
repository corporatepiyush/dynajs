#ifndef DYN_IMPORTMAP_H
#define DYN_IMPORTMAP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IMAP_OK = 0,
    IMAP_ERR_INVAL = -1,
    IMAP_ERR_NOMEM = -2,
    IMAP_ERR_JSON = -3,
    IMAP_ERR_UNMAPPED = -4,
    IMAP_ERR_BLOCKED = -5,
    IMAP_ERR_BACKTRACK = -6
} dyn_imap_rc_t;

typedef struct dyn_importmap dyn_importmap_t;

/* Parse a WHATWG HTML import map JSON document resolved against base_dir.
 * Returns NULL on parse/memory error and writes a diagnostic into err_buf. */
dyn_importmap_t* dyn_importmap_parse(const char* json, size_t json_len,
                                     const char* base_dir,
                                     char* err_buf, size_t err_cap);

/* Merge src into dst per the WHATWG import map merging rules. */
int dyn_importmap_merge(dyn_importmap_t* dst, const dyn_importmap_t* src);

/* Free an import map returned by dyn_importmap_parse. */
void dyn_importmap_free(dyn_importmap_t* map);

/* Resolve specifier imported from base_script through map into a heap-allocated string.
 * Caller frees *out_resolved with free(). Returns IMAP_OK or a negative dyn_imap_rc_t. */
int dyn_importmap_resolve(const dyn_importmap_t* map,
                          const char* base_script,
                          const char* specifier,
                          char** out_resolved,
                          char* err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif
