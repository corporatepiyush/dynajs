#ifndef DS_COMMON_H
#define DS_COMMON_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void dyn_ds_hash_seed(uint64_t seed0, uint64_t seed1);

uint64_t dyn_ds_xxh64(const void* data, size_t len, uint64_t seed);

typedef struct dyn_ds_ops {
    size_t size;
    uint64_t (*hash)(const void* elem, void* ud);
    int (*eq)(const void* a, const void* b, void* ud);
    int (*cmp)(const void* a, const void* b, void* ud);
    void (*release)(void* elem, void* ud);
    void (*copy)(void* dst, const void* src, void* ud);
    void* ud;
} dyn_ds_ops;

#define DYN_DS_FIXED_SEED 0x5DB1E995C3A5C85CULL
#define DYN_DS_MAX_ITEMS (1u << 28)

typedef struct {
    uint64_t h;
    const char* k;
    uint32_t n;
    uint32_t used;
    uintptr_t v;
} dyn_ds_sent;

typedef struct {
    dyn_ds_sent* e;
    uint32_t cap, n;
} dyn_ds_smap;

typedef struct {
    uint32_t k;
    uint32_t used;
    uint32_t v;
} dyn_ds_ient;

typedef struct {
    dyn_ds_ient* e;
    uint32_t cap, n;
    uint64_t seed;
} dyn_ds_imap;

typedef int (*ii_tok_fn)(void* ud, const char* tok, size_t n);

int dyn_ds_cmp_f64(const void* a, const void* b, void* ud);

uint64_t dyn_ds_strhash(const char* p, size_t n);

void dyn_ds_smap_free(dyn_ds_smap* m);

dyn_ds_sent* dyn_ds_smap_find(const dyn_ds_smap* m, const char* k, size_t n, uint64_t h);

dyn_ds_sent* dyn_ds_smap_insert(dyn_ds_smap* m, const char* k, size_t n, uint64_t h, uintptr_t v);

void dyn_ds_smap_remove(dyn_ds_smap* m, dyn_ds_sent* s);

void dyn_ds_imap_init(dyn_ds_imap* m);

void dyn_ds_imap_free(dyn_ds_imap* m);

dyn_ds_ient* dyn_ds_imap_find(const dyn_ds_imap* m, uint32_t k);

uint8_t* dyn_ds_bytes_dup(const char* p, size_t n);

/* Byte sink for core encoders: put appends n bytes; 0, or -1 to stop the encoder. */
typedef struct {
    void* ud;
    int (*put)(void* ud, const uint8_t* p, size_t n);
} dyn_ds_sink;

/* Byte source for core decoders: get copies n bytes (-1 when short), left counts what remains, charge reserves
   decoded bytes against the caller's budget (-1 over it). */
typedef struct {
    void* ud;
    int (*get)(void* ud, uint8_t* p, size_t n);
    size_t (*left)(void* ud);
    int (*charge)(void* ud, uint64_t n);
} dyn_ds_source;

/* Buffered little-endian writer over a sink; err sticks after the first failed put. */
typedef struct {
    const dyn_ds_sink* s;
    size_t n;
    int err;
    uint8_t b[1024];
} dyn_ds_wbuf;

void dyn_ds_wbuf_init(dyn_ds_wbuf* w, const dyn_ds_sink* s);

void dyn_ds_wbuf_put(dyn_ds_wbuf* w, uint64_t v, unsigned bytes);

/* Flushes what is buffered; 0, or -1 when any put failed. */
int dyn_ds_wbuf_end(dyn_ds_wbuf* w);

/* Reads a little-endian value of 1..8 bytes; 0, or -1 when the source is short. */
int dyn_ds_src_le(const dyn_ds_source* s, unsigned bytes, uint64_t* out);


#define DYN_DS_SKETCH_EXT 0xFFFFFFFFu
#define DYN_DS_SKETCH_SEEDED 0xFFFFFFFEu
#define DYN_DS_SKETCH_RAW 0
#define DYN_DS_SKETCH_ALT 1
#define DYN_DS_SKETCH_MAX_SPARSE (1u << 22)

/* Appends n raw bytes and a LEB128 varint to w. */
void dyn_ds_wbuf_bytes(dyn_ds_wbuf* w, const uint8_t* p, size_t n);
void dyn_ds_wbuf_uvarint(dyn_ds_wbuf* w, uint64_t v);

/* Reads a LEB128 varint of at most 64 bits; 0, or -1 when short or overlong. */
int dyn_ds_src_uvarint(const dyn_ds_source* s, uint64_t* out);

/* Sketch cell codecs: a kind byte (RAW, or ALT = sparse u64 deltas / u8 runs) then the cells; the writer picks the
   shorter, ALT u64 only up to DYN_DS_SKETCH_MAX_SPARSE cells. */
void dyn_ds_put_u64s(dyn_ds_wbuf* w, const uint64_t* v, size_t n);
void dyn_ds_put_u8s(dyn_ds_wbuf* w, const uint8_t* v, size_t n);

/* Reads the kind byte and checks n cells of elem bytes can come from what is left (RAW) or the sparse cap (ALT u64);
   0, or -1. Run before allocating the cells. */
int dyn_ds_cells_head(const dyn_ds_source* s, size_t n, unsigned elem, uint8_t* kind);

/* Decodes n cells of the kind read by dyn_ds_cells_head into v; 0, or -1 on a short or malformed body. */
int dyn_ds_get_u64s(const dyn_ds_source* s, uint8_t kind, uint64_t* v, size_t n);
int dyn_ds_get_u8s(const dyn_ds_source* s, uint8_t kind, uint8_t* v, size_t n);

enum { DYN_SEG_SUM,
    DYN_SEG_MIN,
    DYN_SEG_MAX };

#ifdef __cplusplus
}
#endif

#endif
