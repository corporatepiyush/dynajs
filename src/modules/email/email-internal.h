#ifndef EMAIL_INTERNAL_H
#define EMAIL_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

// A growing byte buffer with a hard cap; once a put fails, every later put fails too and `bad` says why.
typedef struct {
    uint8_t* p;
    size_t n, cap, max;
    int bad;
} EBuf;

enum { EB_OK = 0, EB_NOMEM = 1, EB_LIMIT = 2 };

void eb_init(EBuf* b, size_t max);
void eb_free(EBuf* b);
void eb_reserve(EBuf* b, size_t extra);
int eb_put(EBuf* b, const void* data, size_t n);
int eb_putc(EBuf* b, int c);
int eb_puts(EBuf* b, const char* s);
// Takes the bytes (NUL-terminated, malloc'd) and resets the buffer.
uint8_t* eb_take(EBuf* b, size_t* n);

// Room for one more element: the array doubles when it is full (capacity 8, then 16, 32 ...); 0 or -1 on no memory.
int ec_grow(void** p, size_t n, size_t esz);

// Parse error classes, mapped to EmailError codes by the module.
typedef enum { ER_OK = 0, ER_SYNTAX, ER_LIMIT, ER_ENCODING, ER_HEADER, ER_ANOMALY, ER_NOMEM } EmailRc;

typedef struct {
    EmailRc rc;
    size_t offset;
    char msg[160];
} EmailErr;

void ee_set(EmailErr* e, EmailRc rc, size_t offset, const char* msg);

// ---- encodings (email-enc.c) ----

#define EC_ANOM_CHARSET 1
#define EC_ANOM_WORD_CAP 2

// Decodes a quoted-printable body or (header = 1) a Q-encoded word text; invalid escapes pass through unchanged.
int qp_decode(const uint8_t* in, size_t n, int header, EBuf* out);
int qp_encode(const uint8_t* in, size_t n, int header, size_t max_line, EBuf* out);
int b64_decode_lenient(const uint8_t* in, size_t n, EBuf* out);
int b64_encode_lines(const uint8_t* in, size_t n, size_t width, EBuf* out);
// Bytes in a named charset to UTF-8; *known is 0 for an unsupported charset (the bytes are read as Latin-1).
int charset_to_utf8(const char* name, size_t nlen, const uint8_t* in, size_t n, EBuf* out, int* known);
// Decodes every RFC 2047 encoded word in `in`; words_left counts down the cap and *flags collects EC_ANOM_*.
int decode_words(const uint8_t* in, size_t n, EBuf* out, size_t* words_left, int* flags);
// Encodes UTF-8 text as encoded words of at most 75 characters, separated by single spaces.
int encode_words(const uint8_t* in, size_t n, int use_b, EBuf* out);
// True when base64 gives the shorter encoded words for this text, false when Q does.
int words_prefer_b(const uint8_t* in, size_t n);
int utf8_valid(const uint8_t* p, size_t n);
// A safe display basename of an untrusted filename, or NULL (with *n = 0) when nothing is left; the result is malloc'd.
uint8_t* safe_filename(const uint8_t* in, size_t n, size_t* outn);

// ---- addresses and dates (email-addr.c) ----

typedef struct {
    uint8_t* name;
    size_t name_len;
    uint8_t* addr;
    size_t addr_len, local_len;
    int has_name;
} EAddr;

typedef struct {
    EAddr* v;
    size_t n, cap;
} EAddrList;

void eal_free(EAddrList* l);
// Parses an address-list; a malformed item sets *bad (and err for the first one) but the good ones are kept.
int parse_address_list(const uint8_t* s, size_t n, size_t* words_left, int* flags, EAddrList* out, int* bad, EmailErr* err);
int format_mailbox(const EAddr* a, int utf8, EBuf* out, EmailErr* err);
int name_looks_like_address(const uint8_t* s, size_t n);
// An RFC 5322 date to milliseconds since the epoch; 0 on success, -1 when it does not parse.
int parse_date(const uint8_t* s, size_t n, double* ms);
void format_date(double ms, char out[40]);
// A bare addr-spec for the SMTP envelope: validated, domain lowercased; 0 on success.
int normalize_addr_spec(const uint8_t* s, size_t n, EBuf* out, EmailErr* err);


// ---- MIME parsing (email-parse.c) ----

typedef struct {
    uint8_t *k, *v;
    size_t klen, vlen;
} EKV;

typedef struct {
    uint8_t *name, *lname, *value;
    size_t name_len, value_len;
} EHdr;

typedef enum {
    AN_DUP_SINGLETON, AN_BARE_CR_LF, AN_NON_ASCII_HEADER, AN_UNSAFE_FILENAME, AN_UNTERMINATED, AN_UNKNOWN_CHARSET, AN_BAD_ENCODING,
    AN_EXTERNAL_BODY, AN_MALFORMED_HEADER
} EAnomCode;

typedef struct {
    EAnomCode code;
    char header[40];
    char part[40];
    char msg[120];
} EAnom;

typedef struct EPart {
    const char *path, *ctype;
    EKV *params, *dparams;
    size_t nparams, ndparams;
    // disp: 0 none, 1 inline, 2 attachment
    int disp;
    uint8_t *raw_fn, *safe_fn, *cid;
    size_t raw_fn_len, safe_fn_len, cid_len;
    const char* encoding;
    EHdr* hdrs;
    size_t nhdrs;
    size_t header_end;
    uint8_t* body;
    size_t blen;
    uint8_t* text;
    size_t text_len;
    int is_attachment, is_message;
    struct EPart** kids;
    size_t nkids;
} EPart;

typedef struct {
    int decode_bodies, strict;
    size_t max_message, max_decoded, max_depth, max_parts, max_headers, max_words;
} EParseOpts;

typedef struct {
    EPart* root;
    EPart *text_part, *html_part;
    EPart** attachments;
    size_t nattach;
    EAnom* anoms;
    size_t nanoms;
    size_t header_end;
    size_t parts, decoded_total, words_left;
    void* arena;
} EParse;

// Parses a whole message; on failure the parse is already freed. A parsed message is released with email_parse_free.
int email_parse(const uint8_t* raw, size_t n, const EParseOpts* o, EParse* out, EmailErr* err);
void email_parse_free(EParse* p);
// Reads just the top-level header block (stops at the first blank line).
int email_parse_headers_only(const uint8_t* raw, size_t n, size_t max_bytes, size_t max_headers, int strict, EHdr** hdrs, size_t* nh, void** arena,
    EAnom** anoms, size_t* nanoms, EmailErr* err);
void email_arena_free(void* arena);
const char* anom_code_name(EAnomCode c);
// The first header with this lowercase name, or NULL.
const EHdr* part_header(const EPart* p, const char* lname);


// ---- composing (email-compose.c) ----

typedef struct {
    const uint8_t *name, *val;
    size_t nlen, vlen;
} CHdr;

typedef struct {
    const uint8_t *filename, *data, *cid;
    size_t fnlen, dlen, cidlen;
    const char* ctype;
    int inline_disp;
    // enc: 0 auto, 1 base64, 2 quoted-printable, 3 7bit, 4 8bit, 5 binary
    int enc;
    int is_text;
} CAtt;

typedef struct {
    EAddrList from, to, cc, reply_to;
    const uint8_t *subject, *message_id, *in_reply_to, *text, *html;
    size_t subject_len, mid_len, irt_len, text_len, html_len;
    int has_date, has_text, has_html;
    double date_ms;
    uint8_t** refs;
    size_t *refs_len, nrefs;
    CHdr* extra;
    size_t nextra;
    CAtt* atts;
    size_t natt;
} ComposeIn;

typedef struct {
    int utf8_headers;
    const char* boundary_prefix;
    size_t line_len;
} ComposeOpts;

int email_compose(const ComposeIn* in, const ComposeOpts* o, EBuf* out, EmailErr* err);
int email_random(void* buf, size_t n);
// "<unique@domain>"; the domain is checked by the caller.
int email_message_id(const uint8_t* domain, size_t dlen, EBuf* out);

// ---- Authentication-Results (email-auth.c) ----

typedef struct {
    char *k, *v;
} APair;

typedef struct {
    char *method, *result, *reason;
    APair* props;
    size_t nprops;
} AResult;

typedef struct {
    char* authserv;
    int version;
    AResult* res;
    size_t nres;
} AuthRes;

int parse_auth_results(const uint8_t* s, size_t n, AuthRes* out, EmailErr* err);
void auth_res_free(AuthRes* a);

#endif
