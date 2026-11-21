#ifndef DYN_TEXTK_HFINT_H
#define DYN_TEXTK_HFINT_H

#include "textk-trie.h"

#define HF_MAX_OPS 16u
#define HF_MAX_NODES ((size_t)1 << 24)
#define HF_MAX_ADDED 65536u
#define HF_MAX_TP 32u
#define HF_CHUNK ((size_t)16384)

enum { NZ_BERT = 1, NZ_NF, NZ_PRE, NZ_REPLACE, NZ_STRIP, NZ_PREPEND };
enum { PT_BERT = 1, PT_WS, PT_PUNCT, PT_META, PT_BL, PT_DIGITS, PT_SPLIT };
enum { M_WP = 1, M_UNI, M_BPE };
enum { D_NONE = 0, D_WP, D_META, D_BL };
enum { SC_ALWAYS = 0, SC_FIRST, SC_NEVER };
enum { CH_NONE = 0, CH_WS, CH_SPACE, CH_NOSPACE };
enum { CF_NOTSPACE = 1, CF_NOPREPEND = 2 };
enum { SB_REMOVED = 0, SB_ISOLATED, SB_PREV, SB_NEXT, SB_CONTIG };
enum { SP_STRING = 0, SP_GPT2, SP_CL100K, SP_O200K };
enum { TR_LONGEST = 0, TR_FIRST, TR_SECOND };
enum { TP_SPECIAL = 0, TP_A, TP_B };

typedef struct {
    uint8_t kind;
    uint8_t form;
    uint8_t left;
    uint8_t right;
    dyn_tk_bert_t bert;
    dyn_tk_pre_t* pre;
    uint8_t* data;
    size_t dlen;
    uint8_t* content;
    size_t clen;
    size_t run_min;
} nz_op_t;

typedef struct {
    uint8_t kind;
    uint8_t scheme;
    uint8_t split;
    uint8_t rlen;
    uint8_t repl[4];
    uint8_t prefix;
    uint8_t regex;
    uint8_t individual;
    uint8_t spl;
    uint8_t behavior;
    uint8_t invert;
    uint8_t* data;
    size_t dlen;
} pt_op_t;

typedef struct {
    uint32_t off;
    uint32_t len;
    uint32_t id;
    uint8_t special;
    uint8_t lstrip;
    uint8_t rstrip;
    uint8_t single;
} added_t;

typedef struct {
    uint8_t kind;
    uint8_t type;
    uint32_t id;
} tp_item_t;

struct dyn_tk_hf {
    int model;
    dyn_tk_wp_t* wp;
    dyn_tk_uni_t* uni;
    dyn_tk_hbpe_t* bpe;
    nz_op_t nz[HF_MAX_OPS];
    size_t nnz;
    pt_op_t pt[HF_MAX_OPS];
    size_t npt;
    added_t* added;
    size_t nadded;
    uint8_t* ablob;
    tk_trie_t* atrie;
    uint8_t afirst[256];
    uint32_t* aby_id;
    tp_item_t tp1[HF_MAX_TP];
    size_t ntp1;
    tp_item_t tp2[HF_MAX_TP];
    size_t ntp2;
    int has_pair;
    int roberta;
    int bl_trim;
    int bl_prefix;
    int dec;
    uint8_t dprefix[16];
    size_t dplen;
    int dcleanup;
    pt_op_t dmeta;
    uint32_t trunc_max;
    int trunc_left;
    int trunc_strategy;
    uint32_t pad_len;
    int pad_left;
    int has_pad;
    uint32_t pad_id;
    uint32_t pad_type;
    uint32_t vocab_size;
    uint32_t nmodel;
    int chunk_mode;
    int chunk_flags;
    size_t chunk;
    uint8_t chunk_ok[256];
};

int hf_what(dyn_tk_hferr_t* e, int code, size_t off, const char* a, const char* b);
int hf_token_text(const dyn_tk_hf_t* h, uint32_t id, const uint8_t** p, size_t* n, int* special);
void hf_chunk_setup(dyn_tk_hf_t* h);
int hf_encode_seq(const dyn_tk_hf_t* h, const uint8_t* text, size_t n, int want_off, int want_spec, size_t lead, dyn_tk_ebuf_t* eb);
int hf_bl_cp(uint8_t b, uint8_t* out);
int hf_bl_byte(uint32_t cp);

#endif
