#ifndef DYN_TEXTK_H
#define DYN_TEXTK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    DYN_TK_OK = 0,
    DYN_TK_E_NOMEM = -1,
    DYN_TK_E_UTF8 = -2,
    DYN_TK_E_FORMAT = -3,
    DYN_TK_E_LIMIT = -4,
    DYN_TK_E_DUP = -5,
    DYN_TK_E_BYTES = -6,
    DYN_TK_E_SPECIAL = -7,
    DYN_TK_E_ARG = -8,
    DYN_TK_E_ID = -9,
    DYN_TK_E_UNK = -10,
    DYN_TK_E_TRUNC = -11,
    DYN_TK_E_CANCEL = -12
};

enum { DYN_TK_NFC = 0, DYN_TK_NFD = 1, DYN_TK_NFKC = 2, DYN_TK_NFKD = 3 };

enum { DYN_TK_PAT_CL100K = 0, DYN_TK_PAT_O200K = 1, DYN_TK_NPAT = 2, DYN_TK_PAT_GPT2 = 8 };

enum { DYN_TK_MODE_TEXT = 0, DYN_TK_MODE_ALLOW = 1, DYN_TK_MODE_DENY = 2 };

enum {
    DYN_TK_GC_LU = 0,
    DYN_TK_GC_LL,
    DYN_TK_GC_LT,
    DYN_TK_GC_LM,
    DYN_TK_GC_LO,
    DYN_TK_GC_MN,
    DYN_TK_GC_MC,
    DYN_TK_GC_ME,
    DYN_TK_GC_ND,
    DYN_TK_GC_NL,
    DYN_TK_GC_NO,
    DYN_TK_GC_PC,
    DYN_TK_GC_PD,
    DYN_TK_GC_PS,
    DYN_TK_GC_PE,
    DYN_TK_GC_PI,
    DYN_TK_GC_PF,
    DYN_TK_GC_PO,
    DYN_TK_GC_SM,
    DYN_TK_GC_SC,
    DYN_TK_GC_SK,
    DYN_TK_GC_SO,
    DYN_TK_GC_ZS,
    DYN_TK_GC_ZL,
    DYN_TK_GC_ZP,
    DYN_TK_GC_CC,
    DYN_TK_GC_CF,
    DYN_TK_GC_CS,
    DYN_TK_GC_CO,
    DYN_TK_GC_CN
};

#define DYN_TK_MAX_ID 0xFFFFFFu
#define DYN_TK_MAX_TOKEN_LEN 65535u
#define DYN_TK_MAX_SPECIALS 4096u

typedef struct dyn_tk_vocab dyn_tk_vocab_t;

typedef struct {
    uint8_t clean;
    uint8_t chinese;
    uint8_t strip;
    uint8_t lower;
    uint8_t marks;
} dyn_tk_bert_t;

typedef struct {
    uint8_t* p;
    size_t n;
    uint32_t* ost;
    uint32_t* oen;
} dyn_tk_nstr_t;
typedef struct dyn_tk_wp dyn_tk_wp_t;
typedef struct dyn_tk_uni dyn_tk_uni_t;

typedef struct {
    const uint8_t* p;
    size_t n;
    double score;
} dyn_tk_piece_t;

typedef struct {
    const uint8_t* p;
    size_t n;
    uint32_t id;
} dyn_tk_tok_t;

typedef struct {
    uint32_t* ids;
    uint32_t* off;
    uint8_t* spec;
    size_t n;
    size_t cap;
    int want_off;
    int want_spec;
} dyn_tk_ebuf_t;
typedef struct dyn_tk_enc dyn_tk_enc_t;

typedef struct {
    const uint8_t* text;
    size_t len;
    uint32_t id;
} dyn_tk_special_t;

typedef struct {
    int code;
    size_t line;
    size_t offset;
} dyn_tk_err_t;

typedef struct {
    uint32_t* ids;
    size_t cap;
    size_t n;
    int grow;
} dyn_tk_out_t;

/* Process-wide malloc/realloc/free for every textk allocation; NULL restores libc. Set once, before any use. */
void dyn_tk_set_allocator(void* (*malloc_fn)(size_t), void* (*realloc_fn)(void*, size_t), void (*free_fn)(void*));

/* 1 when s[0..n) is well-formed UTF-8 (no overlong, surrogate or > U+10FFFF); else 0 with *bad = offset of the first bad byte. */
int dyn_tk_utf8_valid(const uint8_t* s, size_t n, size_t* bad);

/* Copy s[0..n) to out (room for 3 n bytes) with each maximal ill-formed subpart replaced by one U+FFFD (Python errors="replace"); returns the length. */
size_t dyn_tk_utf8_scrub(const uint8_t* s, size_t n, uint8_t* out);

/* UTF-16 code units of valid UTF-8 s[0..n). */
size_t dyn_tk_utf16_len(const uint8_t* s, size_t n);

/* General_Category (DYN_TK_GC_*) of cp in Unicode 17.0.0; Cn for cp > 0x10FFFF. */
unsigned dyn_tk_gc(uint32_t cp);

/* Unicode White_Space of cp. */
int dyn_tk_is_space(uint32_t cp);

/* UAX #15 normalization form of valid UTF-8 s[0..n): returns 1 with *out NULL when s is already in the form (nothing allocated), 0 with *out
   from dyn_tk_free_buf (length *outn), DYN_TK_E_NOMEM or DYN_TK_E_ARG. Encoded surrogates (WTF-8) pass through unchanged; other invalid bytes become U+FFFD. */
int dyn_tk_normalize(int form, const uint8_t* s, size_t n, uint8_t** out, size_t* outn);

/* dyn_tk_normalize that also returns, per output byte, the source byte range [ost, oen) of its character (composites cover all their sources); both NULL when returning 1. */
int dyn_tk_normalize_aligned(int form, const uint8_t* s, size_t n, uint8_t** out, size_t* outn, uint32_t** ost, uint32_t** oen);

/* 1 when s[0..n) is in the form. */
int dyn_tk_is_normalized(int form, const uint8_t* s, size_t n);

void dyn_tk_free_buf(void* p);

/* Simple_Lowercase_Mapping of cp (cp itself when none). */
uint32_t dyn_tk_lower(uint32_t cp);

/* Canonical_Combining_Class of cp. */
unsigned dyn_tk_ccc(uint32_t cp);

/* End offset of the pre-token starting at pos < n of valid UTF-8 s[0..n) under pattern (the text end is n, for $ and lookahead). */
size_t dyn_tk_split_next(int pattern, const uint8_t* s, size_t n, size_t pos);

/* Parse a .tiktoken file (base64 token, rank per line; ranks unique, all 256 bytes present) and specials; NULL on error with *err set. */
dyn_tk_vocab_t* dyn_tk_vocab_parse(const uint8_t* data, size_t n, int pattern, const dyn_tk_special_t* sp, size_t nsp, dyn_tk_err_t* err);

/* Take / drop a reference; the vocabulary is immutable and safe to share across threads. */
dyn_tk_vocab_t* dyn_tk_vocab_ref(dyn_tk_vocab_t* v);

void dyn_tk_vocab_unref(dyn_tk_vocab_t* v);

/* Id space size (largest id + 1) and number of rank tokens. */
uint32_t dyn_tk_vocab_size(const dyn_tk_vocab_t* v);

uint32_t dyn_tk_vocab_ranks(const dyn_tk_vocab_t* v);

int dyn_tk_vocab_pattern(const dyn_tk_vocab_t* v);

/* Number of specials, and the i-th one (text points into the vocabulary). */
size_t dyn_tk_vocab_nspecial(const dyn_tk_vocab_t* v);

int dyn_tk_vocab_special(const dyn_tk_vocab_t* v, size_t i, const uint8_t** text, size_t* len, uint32_t* id);

/* Bytes of token or special id; DYN_TK_E_ID when id is not in the vocabulary. */
int dyn_tk_token_bytes(const dyn_tk_vocab_t* v, uint32_t id, const uint8_t** p, size_t* n);

/* Per-thread encoder over v (v must outlive it); cache_slots is rounded up to a power of two, 0 disables the piece cache. */
dyn_tk_enc_t* dyn_tk_enc_new(const dyn_tk_vocab_t* v, size_t cache_slots);

void dyn_tk_enc_free(dyn_tk_enc_t* e);

/* Encode valid UTF-8 s[0..n); mode[i] (DYN_TK_MODE_*) per special, NULL = all text. Without grow it stops before the first piece that does not fit. */
int dyn_tk_encode(dyn_tk_enc_t* e, const uint8_t* s, size_t n, const uint8_t* mode, dyn_tk_out_t* out, size_t* read);

/* Pieces of at least n bytes (2..65) use the heap merge instead of the scan; default 65. */
void dyn_tk_enc_set_large_min(dyn_tk_enc_t* e, size_t n);

/* Offset and index of the denied special that made dyn_tk_encode return DYN_TK_E_SPECIAL. */
size_t dyn_tk_enc_hit_offset(const dyn_tk_enc_t* e);

size_t dyn_tk_enc_hit_index(const dyn_tk_enc_t* e);

/* Bytes the ids decode to, or DYN_TK_E_ID with *bad = index of the first unknown id. */
int dyn_tk_decode_size(const dyn_tk_vocab_t* v, const uint32_t* ids, size_t n, size_t* total, size_t* bad);

/* Write the bytes of ids (checked by dyn_tk_decode_size) to out. */
void dyn_tk_decode_into(const dyn_tk_vocab_t* v, const uint32_t* ids, size_t n, uint8_t* out);

/* HuggingFace BertNormalizer (tokenizers 0.21: clean_text, handle_chinese_chars, NFD + drop Mn when strip, per-code-point lowercase, marks: drop every Mn/Mc/Me as StripAccents) of valid UTF-8 s[0..n).
   With want_align, ost/oen give for every output byte the source byte range of its character, or are NULL when output byte i maps to source byte i. */
int dyn_tk_bert_normalize(const dyn_tk_bert_t* cfg, const uint8_t* s, size_t n, int want_align, dyn_tk_nstr_t* out);

void dyn_tk_nstr_free(dyn_tk_nstr_t* o);

/* ASCII punctuation or General_Category P*, as BertPreTokenizer. */
int dyn_tk_is_punct(uint32_t cp);

/* Decode the code point at s[*i] (< n) and advance *i; a malformed byte gives U+FFFD and advances by one. */
uint32_t dyn_tk_utf8_next(const uint8_t* s, size_t n, size_t* i);

/* BertPreTokenizer: next word in s[*pos..n) (whitespace removed, each punctuation character alone); 0 at the end. */
int dyn_tk_bert_next(const uint8_t* s, size_t n, size_t* pos, size_t* start, size_t* end);

/* Append (id, start, end) to a growing buffer; off is kept only when want_off; DYN_TK_E_NOMEM leaves the buffer valid. */
int dyn_tk_ebuf_push(dyn_tk_ebuf_t* b, uint32_t id, size_t start, size_t end);

int dyn_tk_ebuf_push_sp(dyn_tk_ebuf_t* b, uint32_t id, size_t start, size_t end, int special);

void dyn_tk_ebuf_free(dyn_tk_ebuf_t* b);

/* WordPiece over toks (text without the prefix handling, id any 32-bit); prefix is the continuing_subword_prefix; a word of more than max_chars
   code points or one with no tokenization becomes the unk token (has_unk) or DYN_TK_E_UNK. max_nodes bounds the trie (DYN_TK_E_LIMIT). */
dyn_tk_wp_t* dyn_tk_wp_new(const dyn_tk_tok_t* toks, size_t n, const uint8_t* prefix, size_t plen, uint32_t max_chars, int has_unk, uint32_t unk_id,
    size_t max_nodes, int* err);

/* dyn_tk_wp_new over arrays it takes over (token blob, per-token offset, length and id), also on failure; they must come from dyn_tk_malloc. */
dyn_tk_wp_t* dyn_tk_wp_adopt(uint8_t* blob, uint32_t* off, uint32_t* len, uint32_t* id, size_t n, const uint8_t* prefix, size_t plen, uint32_t max_chars, int has_unk,
    uint32_t unk_id, size_t max_nodes, int* err);

void dyn_tk_wp_free(dyn_tk_wp_t* w);

/* Greedy longest-match-first (linear time, failure links) of valid UTF-8 word w[0..n); appends ids with byte offsets in w (base added) when out->want_off. */
int dyn_tk_wp_word(const dyn_tk_wp_t* w, const uint8_t* s, size_t n, size_t base, dyn_tk_ebuf_t* out);

/* The same by the textbook scan (every end, hash-free trie walk); the reference the fast path is checked against. */
int dyn_tk_wp_word_naive(const dyn_tk_wp_t* w, const uint8_t* s, size_t n, size_t base, dyn_tk_ebuf_t* out);

/* Text of the token with id (prefix included); DYN_TK_E_ID when absent. */
int dyn_tk_wp_token(const dyn_tk_wp_t* w, uint32_t id, const uint8_t** p, size_t* n);

size_t dyn_tk_wp_nodes(const dyn_tk_wp_t* w);

/* Bytes held by the vocabulary structures (trie, failure links, token table). */
size_t dyn_tk_wp_bytes(const dyn_tk_wp_t* w);

/* Id of the token with exactly this text (a later duplicate wins), or DYN_TK_E_ID. */
int dyn_tk_wp_lookup(const dyn_tk_wp_t* w, const uint8_t* s, size_t n, uint32_t* id);

/* SentencePiece Unigram as HuggingFace tokenizers 0.21 (id = index in pieces, a later duplicate wins; unk score = min score - 10; consecutive unk characters fuse;
   byte_fallback uses <0xXX> pieces). max_nodes bounds the trie (DYN_TK_E_LIMIT). */
dyn_tk_uni_t* dyn_tk_uni_new(const dyn_tk_piece_t* pieces, size_t n, int has_unk, uint32_t unk_id, int byte_fallback, size_t max_nodes, int* err);

/* dyn_tk_uni_new over arrays it takes over (blob, per-piece offset, length and score), also on failure; they must come from dyn_tk_malloc. */
dyn_tk_uni_t* dyn_tk_uni_adopt(uint8_t* blob, uint32_t* off, uint32_t* len, double* score, size_t n, int has_unk, uint32_t unk_id, int byte_fallback, size_t max_nodes, int* err);

void dyn_tk_uni_free(dyn_tk_uni_t* u);

/* Best path (Viterbi, a tie keeps the earliest start) of valid UTF-8 s[0..n); appends ids with byte offsets (base added); DYN_TK_E_UNK when a character has no piece and there is no unk. */
int dyn_tk_uni_text(const dyn_tk_uni_t* u, const uint8_t* s, size_t n, size_t base, dyn_tk_ebuf_t* out);

int dyn_tk_uni_piece(const dyn_tk_uni_t* u, uint32_t id, const uint8_t** p, size_t* n);

size_t dyn_tk_uni_nodes(const dyn_tk_uni_t* u);

size_t dyn_tk_uni_bytes(const dyn_tk_uni_t* u);

int dyn_tk_uni_lookup(const dyn_tk_uni_t* u, const uint8_t* s, size_t n, uint32_t* id);

typedef struct dyn_tk_hbpe dyn_tk_hbpe_t;

typedef struct {
    const uint8_t* prefix;
    size_t plen;
    const uint8_t* suffix;
    size_t slen;
    const uint8_t* unk;
    size_t ulen;
    int has_unk;
    int fuse_unk;
    int byte_fallback;
    int ignore_merges;
} dyn_tk_hbpe_cfg_t;

/* HuggingFace BPE model over arrays it takes over (token blob, offset, length, id; later duplicates win), merges to be added in rank order; NULL with *err on failure. */
dyn_tk_hbpe_t* dyn_tk_hbpe_adopt(uint8_t* blob, uint32_t* off, uint32_t* len, uint32_t* id, size_t n, size_t nmerges, const dyn_tk_hbpe_cfg_t* cfg, int* err);

/* Add the next merge (rank = call index) of tokens a and b whose join (b without the continuing prefix) is a token: DYN_TK_E_ID for a missing token, DYN_TK_E_FORMAT when b lacks the prefix. */
int dyn_tk_hbpe_add_merge(dyn_tk_hbpe_t* b, const uint8_t* a, size_t an, const uint8_t* c, size_t cn);

void dyn_tk_hbpe_free(dyn_tk_hbpe_t* b);

/* Tokens of one word as HuggingFace BPE (lowest rank first, leftmost on ties); ids with absolute byte offsets (base added); DYN_TK_E_UNK when a piece needs the unk token and it is not in the vocabulary. */
int dyn_tk_hbpe_word(const dyn_tk_hbpe_t* b, const uint8_t* w, size_t n, size_t base, dyn_tk_ebuf_t* out);

int dyn_tk_hbpe_token(const dyn_tk_hbpe_t* b, uint32_t id, const uint8_t** p, size_t* n);

int dyn_tk_hbpe_lookup(const dyn_tk_hbpe_t* b, const uint8_t* s, size_t n, uint32_t* id);

size_t dyn_tk_hbpe_bytes(const dyn_tk_hbpe_t* b);

/* End of the extended grapheme cluster (UAX #29, Unicode 17) starting at pos < n of UTF-8 s[0..n); a malformed byte is one U+FFFD. */
size_t dyn_tk_grapheme_end(const uint8_t* s, size_t n, size_t pos);

typedef struct dyn_tk_pre dyn_tk_pre_t;

/* Parse a sentencepiece precompiled_charsmap (u32 trie byte size, double-array units, NUL-separated UTF-8 replacements); NULL with *err (DYN_TK_E_FORMAT) when truncated or not UTF-8. */
dyn_tk_pre_t* dyn_tk_pre_new(const uint8_t* blob, size_t n, int* err);

void dyn_tk_pre_free(dyn_tk_pre_t* p);

/* Replacement of the shortest charsmap key that prefixes s[0..n) (NUL ends the search), 1 with *r, *rn (points into p), or 0. */
int dyn_tk_pre_transform(const dyn_tk_pre_t* p, const uint8_t* s, size_t n, const uint8_t** r, size_t* rn);

/* The tokenizers Precompiled normalizer of valid UTF-8 s[0..n): graphemes under 6 bytes first, else character by character; returns 1 when nothing was replaced,
   else 0 with out->p (free with dyn_tk_nstr_free) and, with want_align, ost/oen as tokenizers aligns it (positionally). */
int dyn_tk_pre_normalize(const dyn_tk_pre_t* p, const uint8_t* s, size_t n, int want_align, dyn_tk_nstr_t* out);

typedef struct dyn_tk_hf dyn_tk_hf_t;

typedef struct {
    int code;
    size_t offset;
    char what[96];
} dyn_tk_hferr_t;

typedef struct {
    int add_special;
    int want_off;
    int want_masks;
    uint32_t max_len;
    int trunc_left;
    uint32_t pad_to;
    int pad_left;
    int pair;
    const uint8_t* text2;
    size_t n2;
    int want_types;
    int trunc_side_set;
    int pad_side_set;
    int no_trunc;
    int no_pad;
} dyn_tk_hfopt_t;

typedef struct {
    uint32_t* ids;
    uint32_t* off;
    uint8_t* spec;
    uint8_t* att;
    uint8_t* typ;
    uint8_t* seq;
    size_t n;
    size_t na;
    size_t nb;
} dyn_tk_hfout_t;

/* Load a HuggingFace tokenizer.json (WordPiece or Unigram model, the common normalizers, pre-tokenizers, post-processors and decoders, added tokens);
   NULL with err->code DYN_TK_E_FORMAT and err->what naming the first unsupported or malformed part. */
dyn_tk_hf_t* dyn_tk_hf_load(const uint8_t* json, size_t n, dyn_tk_hferr_t* err);

void dyn_tk_hf_free(dyn_tk_hf_t* h);

/* Encode valid UTF-8; max_len/pad_to 0 and sides without their _left or _side_set flag are the file's; no_trunc: no truncation at all; no_pad: no file padding.
   Truncation is tokenizers' truncate_encodings (DYN_TK_E_TRUNC); off (byte offsets) only with want_off, spec and att only with want_masks. */
int dyn_tk_hf_encode(const dyn_tk_hf_t* h, const uint8_t* text, size_t n, const dyn_tk_hfopt_t* o, dyn_tk_hfout_t* out);

void dyn_tk_hfout_free(dyn_tk_hfout_t* out);

typedef struct {
    const uint8_t* a;
    size_t an;
    const uint8_t* b;
    size_t bn;
    int pair;
} dyn_tk_hfrow_t;

typedef struct {
    uint32_t* ids;
    uint8_t* att;
    uint8_t* typ;
    uint32_t* lengths;
    uint32_t* off;
    uint8_t* spec;
    uint8_t* seq;
    size_t rows;
    size_t length;
} dyn_tk_hfbatch_t;

/* Row-major rows x length matrices padded to the longest row or the longer pad target; o's pair, text2, want_masks, want_types are unused; off, spec, seq need want_off.
   On failure out is empty; *bad_row is the row whose encode failed, else SIZE_MAX (rows x length over max_slots: DYN_TK_E_LIMIT; or DYN_TK_E_NOMEM). */
int dyn_tk_hf_encode_batch(const dyn_tk_hf_t* h, const dyn_tk_hfrow_t* rows, size_t n, const dyn_tk_hfopt_t* o, size_t max_slots, dyn_tk_hfbatch_t* out,
    size_t* bad_row);

void dyn_tk_hfbatch_free(dyn_tk_hfbatch_t* b);

/* run calls fn(arg, w) for w < workers (worker 0 on the calling thread, fewer is fine) and returns after all; stop is polled by worker 0 only and
   ends the batch with DYN_TK_E_CANCEL. grain: most rows per chunk, 0 = automatic. Results and errors do not depend on workers or grain. */
typedef struct {
    void (*run)(void* ctx, unsigned workers, void (*fn)(void* arg, unsigned worker), void* arg);
    void* run_ctx;
    unsigned workers;
    size_t grain;
    int (*stop)(void* ctx);
    void* stop_ctx;
} dyn_tk_hfrun_t;

/* dyn_tk_hf_encode_batch with rows split over run's workers (NULL: serial). */
int dyn_tk_hf_encode_batch_run(const dyn_tk_hf_t* h, const dyn_tk_hfrow_t* rows, size_t n, const dyn_tk_hfopt_t* o, size_t max_slots, const dyn_tk_hfrun_t* run,
    dyn_tk_hfbatch_t* out, size_t* bad_row);

/* Input bytes after which encode may cut the text into independently processed chunks (0: default 16384); results do not depend on it. */
void dyn_tk_hf_set_chunk(dyn_tk_hf_t* h, size_t n);

/* Decode ids to UTF-8 as the file's decoder (specials dropped when skip_special); DYN_TK_E_ID for an unknown id; free with dyn_tk_free_buf. */
#define DYN_TK_DECODE_MAX ((size_t)1 << 30)

int dyn_tk_hf_decode(const dyn_tk_hf_t* h, const uint32_t* ids, size_t n, int skip_special, uint8_t** out, size_t* outn);

uint32_t dyn_tk_hf_vocab_size(const dyn_tk_hf_t* h);

/* Bytes held by the model structures; 1 for a WordPiece model, 2 for Unigram in dyn_tk_hf_model. */
size_t dyn_tk_hf_bytes(const dyn_tk_hf_t* h);

int dyn_tk_hf_model(const dyn_tk_hf_t* h);

/* The i-th added token (file order): text (valid for the life of h), id. */
size_t dyn_tk_hf_nadded(const dyn_tk_hf_t* h);

int dyn_tk_hf_added(const dyn_tk_hf_t* h, size_t i, const uint8_t** p, size_t* n, uint32_t* id);

/* Id of a token text (model vocabulary or added token), or DYN_TK_E_ID. */
int dyn_tk_hf_token_id(const dyn_tk_hf_t* h, const uint8_t* s, size_t n, uint32_t* id);

/* Defaults from the file: truncation max_length (0 none), padding length (0 none, DYN_TK_HF_PAD_LONGEST for BatchLongest). */
uint32_t dyn_tk_hf_trunc_max(const dyn_tk_hf_t* h);

uint32_t dyn_tk_hf_pad_len(const dyn_tk_hf_t* h);

int dyn_tk_hf_pad_id(const dyn_tk_hf_t* h, uint32_t* id);

int dyn_tk_hf_pad_left(const dyn_tk_hf_t* h);

#define DYN_TK_HF_PAD_LONGEST 0xFFFFFFFFu

#ifdef __cplusplus
}
#endif

#endif
