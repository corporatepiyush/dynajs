#ifndef DYN_FSTK_H
#define DYN_FSTK_H

#include <stddef.h>
#include <stdint.h>

#define FSTK_MAX_TERM 65535u
#define FSTK_MAX_EDITS 2u
#define FSTK_MAX_IMAGE (UINT32_MAX - 1u)

enum {
    FSTK_DONE = 0,
    FSTK_HIT = 1,
    FSTK_MORE = 2,
    FSTK_OK = 0,
    FSTK_E_NOMEM = -1,
    FSTK_E_ORDER = -2,
    FSTK_E_LIMIT = -3,
    FSTK_E_FORMAT = -4,
    FSTK_E_UTF8 = -5,
    FSTK_E_ARG = -6,
};

typedef struct fstk_builder fstk_builder_t;
typedef struct fstk_iter fstk_iter_t;

/* Zero fields take the FSTK_MAX_* defaults; larger values are clamped to them. */
typedef struct {
    size_t max_term;
    size_t max_image;
} fstk_limits_t;

/* A view of an image; the caller keeps the image bytes alive and unchanged while the view or its iterators live. */
typedef struct {
    const uint8_t* body;
    size_t body_len;
    uint64_t n_terms;
    uint32_t n_nodes;
    uint32_t max_len;
} fstk_t;

/* term points into the iterator and is valid until the next call on it. */
typedef struct {
    const uint8_t* term;
    size_t len;
    uint64_t value;
    unsigned distance;
} fstk_hit_t;

/* Terms go in strictly increasing memcmp order; after NOMEM or an image limit the builder only accepts free. */
fstk_builder_t* fstk_builder_new(const fstk_limits_t* limits);
int fstk_builder_add(fstk_builder_t* b, const uint8_t* term, size_t len, uint64_t value);
/* On FSTK_OK the caller owns *image and releases it with free(). */
int fstk_builder_finish(fstk_builder_t* b, uint8_t** image, size_t* image_len);
void fstk_builder_free(fstk_builder_t* b);

/* open validates the whole image; attach checks the header only (reads stay bounds checked, results unchecked). */
int fstk_open(fstk_t* f, const uint8_t* image, size_t len);
int fstk_attach(fstk_t* f, const uint8_t* image, size_t len);
/* open, and also FSTK_E_FORMAT unless every stored term is well-formed UTF-8. */
int fstk_open_utf8(fstk_t* f, const uint8_t* image, size_t len);
/* 1 found, 0 absent, negative on a corrupt image. Values from an untrusted image are arbitrary. */
int fstk_get(const fstk_t* f, const uint8_t* key, size_t len, uint64_t* value);

/* Terms starting with prefix, in byte order; free with fstk_iter_free. */
int fstk_prefix(const fstk_t* f, const uint8_t* prefix, size_t len, fstk_iter_t** out);
/* Terms within max_edits (0..2) code points of the UTF-8 query; transpositions = optimal string alignment. */
int fstk_fuzzy(const fstk_t* f, const uint8_t* query, size_t len, unsigned max_edits, int transpositions, fstk_iter_t** out);
/* FSTK_HIT, FSTK_DONE, FSTK_MORE after max_steps arcs (0 = no budget) or a negative error, which is permanent. */
int fstk_iter_next(fstk_iter_t* it, size_t max_steps, fstk_hit_t* hit);
void fstk_iter_free(fstk_iter_t* it);

#endif
