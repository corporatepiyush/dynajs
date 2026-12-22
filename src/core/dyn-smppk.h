#ifndef DYN_SMPPK_H
#define DYN_SMPPK_H

#include <stddef.h>
#include <stdint.h>
#include "dyn-sb.h"

enum {
    SMPPK_OK = 0,
    SMPPK_NEED = 1,
    SMPPK_EBAD = -1,
    SMPPK_ELONG = -2,
    SMPPK_ENOMEM = -3,
    SMPPK_EARG = -4
};

#define SMPPK_RESP 0x80000000u
#define SMPPK_GENERIC_NACK 0x80000000u
#define SMPPK_BIND_RECEIVER 0x00000001u
#define SMPPK_BIND_TRANSMITTER 0x00000002u
#define SMPPK_QUERY_SM 0x00000003u
#define SMPPK_SUBMIT_SM 0x00000004u
#define SMPPK_DELIVER_SM 0x00000005u
#define SMPPK_UNBIND 0x00000006u
#define SMPPK_REPLACE_SM 0x00000007u
#define SMPPK_CANCEL_SM 0x00000008u
#define SMPPK_BIND_TRANSCEIVER 0x00000009u
#define SMPPK_OUTBIND 0x0000000Bu
#define SMPPK_ENQUIRE_LINK 0x00000015u
#define SMPPK_SUBMIT_MULTI 0x00000021u
#define SMPPK_ALERT_NOTIFICATION 0x00000102u
#define SMPPK_DATA_SM 0x00000103u

#define SMPPK_ROK 0x00u
#define SMPPK_RINVMSGLEN 0x01u
#define SMPPK_RINVCMDLEN 0x02u
#define SMPPK_RINVCMDID 0x03u
#define SMPPK_RINVBNDSTS 0x04u
#define SMPPK_RSYSERR 0x08u
#define SMPPK_RMSGQFUL 0x14u
#define SMPPK_RTHROTTLED 0x58u
#define SMPPK_RINVTLVSTREAM 0xC0u
#define SMPPK_RINVTLVLEN 0xC2u
#define SMPPK_RUNKNOWNERR 0xFFu

#define SMPPK_TLV_DEST_ADDR_SUBUNIT 0x0005u
#define SMPPK_TLV_RECEIPTED_MESSAGE_ID 0x001Eu
#define SMPPK_TLV_USER_MESSAGE_REFERENCE 0x0204u
#define SMPPK_TLV_SOURCE_PORT 0x020Au
#define SMPPK_TLV_DEST_PORT 0x020Bu
#define SMPPK_TLV_SAR_MSG_REF_NUM 0x020Cu
#define SMPPK_TLV_SAR_TOTAL_SEGMENTS 0x020Eu
#define SMPPK_TLV_SAR_SEGMENT_SEQNUM 0x020Fu
#define SMPPK_TLV_SC_INTERFACE_VERSION 0x0210u
#define SMPPK_TLV_NETWORK_ERROR_CODE 0x0423u
#define SMPPK_TLV_MESSAGE_PAYLOAD 0x0424u
#define SMPPK_TLV_MESSAGE_STATE 0x0427u
#define SMPPK_TLV_CONGESTION_STATE 0x0428u

#define SMPPK_HDR_LEN 16u
#define SMPPK_MAX_TLVS 256u
#define SMPPK_MAX_DESTS 255u
#define SMPPK_SM_MAX 255u
#define SMPPK_MSGID_MAX 65u
#define SMPPK_SEQ_MAX 0x7FFFFFFFu

enum { SS_SYSID, SS_PASSWORD, SS_SYSTYPE, SS_RANGE, SS_SVC, SS_MSGID, SS_SCHED, SS_VALID, SS_FINAL, SS_SRC, SS_DST, SS_ESME, SS_COUNT };
enum { SV_VERSION, SV_ESM, SV_PROTO, SV_PRIO, SV_REGDLV, SV_REPL, SV_DC, SV_DEFMSG, SV_STATE, SV_ERRCODE, SV_SRCTON, SV_SRCNPI, SV_DSTTON, SV_DSTNPI, SV_ESMETON, SV_ESMENPI, SV_COUNT };

typedef struct {
    const char* p;
    uint32_t n;
} smppk_str_t;

typedef struct {
    uint16_t tag;
    uint16_t len;
    const uint8_t* p;
} smppk_tlv_t;

typedef struct {
    uint8_t flag, ton, npi;
    smppk_str_t addr;
} smppk_dest_t;

typedef struct {
    uint8_t ton, npi;
    smppk_str_t addr;
    uint32_t status;
} smppk_unsuc_t;

typedef struct {
    uint32_t len, id, status, seq;
    smppk_str_t s[SS_COUNT];
    uint8_t v[SV_COUNT];
    const uint8_t* sm;
    uint32_t sm_len;
    smppk_dest_t* dests;
    uint32_t ndests;
    smppk_unsuc_t* unsuc;
    uint32_t nunsuc;
    smppk_tlv_t* tlv;
    uint32_t ntlv;
    int owns;
} smppk_pdu_t;

/* Zeroes a PDU record before decode or encode. */
void smppk_pdu_init(smppk_pdu_t* p);
/* Frees the arrays smppk_decode allocated; the strings point into the decoded buffer. */
void smppk_pdu_free(smppk_pdu_t* p);
/* Decodes one whole PDU (n == command_length); returns 0 or the command_status to answer with. */
uint32_t smppk_decode(const uint8_t* raw, size_t n, smppk_pdu_t* out);
/* Appends one PDU (length computed, fields validated against SMPP 5.0 sizes); EARG on an invalid field. */
int smppk_encode(dyn_sb_t* out, const smppk_pdu_t* in);
/* Value of the first TLV with this tag, or NULL; *len gets its length. */
const uint8_t* smppk_tlv_get(const smppk_pdu_t* p, uint16_t tag, uint16_t* len);
/* Name such as "ESME_RTHROTTLED" for a command_status, or NULL when unknown. */
const char* smppk_status_name(uint32_t status);
/* Name such as "submit_sm_resp" for a command_id, or NULL when unknown. */
const char* smppk_command_name(uint32_t id);
/* 1 when s is empty or a valid 16-character SMPP time (absolute or relative). */
int smppk_time_ok(const char* s, size_t n);
/* Writes the 16-character absolute UTC time of unix_ms (years 2000..2099); returns 0, or -1 out of range. */
int smppk_time_absolute(char out[17], int64_t unix_ms);
/* Writes the relative time for 1000..2678400000 ms; returns 0, or -1 out of range. */
int smppk_time_relative(char out[17], uint64_t ms);
/* Maps "+491701234567", "4915", "Acme" to TON/NPI (1/1, 0/1, 5/0) and the address without "+"; 0 when invalid. */
int smppk_addr_classify(const char* s, size_t n, uint8_t* ton, uint8_t* npi, const char** out, size_t* outn);

typedef struct {
    dyn_sb_t buf;
    uint32_t max, need;
} smppk_frame_t;

void smppk_frame_init(smppk_frame_t* f, uint32_t max_len);
void smppk_frame_free(smppk_frame_t* f);
/* Drops the completed PDU; the next feed starts a new one. */
void smppk_frame_reset(smppk_frame_t* f);
/* OK when f->buf holds one whole PDU, NEED for more bytes, ELONG over max_len, EBAD under 16; *used = bytes consumed. */
int smppk_frame_feed(smppk_frame_t* f, const uint8_t* p, size_t n, size_t* used);

enum { SMPPK_ENC_GSM7 = 0, SMPPK_ENC_ASCII = 1, SMPPK_ENC_BINARY = 2, SMPPK_ENC_LATIN1 = 3, SMPPK_ENC_UCS2 = 8 };
enum { SMPPK_U_GSM7 = 0, SMPPK_U_UCS2 = 1, SMPPK_U_BYTES = 2 };

/* 1 when s is well-formed UTF-8 (no surrogates, no overlongs, at most U+10FFFF), else 0. */
int smppk_utf8_valid(const uint8_t* s, size_t n);
/* GSM7 if every character is in the GSM 03.38 default or extension table, UCS2 otherwise; EBAD on invalid UTF-8. */
int smppk_text_kind(const uint8_t* s, size_t n);
/* UTF-8 to one septet per byte (extension characters as ESC plus code); EBAD when a character has no GSM 03.38 code. */
int smppk_gsm_septets(const uint8_t* s, size_t n, dyn_sb_t* out);
/* Septets to UTF-8; an unknown extension code shows the default-table character, a trailing ESC a space. */
int smppk_gsm_to_utf8(const uint8_t* sept, size_t n, dyn_sb_t* out);
/* Packs septets LSB first after fill (0..6) zero bits, as GSM 03.38 does behind a UDH. */
int smppk_gsm_pack(const uint8_t* sept, size_t n, unsigned fill, dyn_sb_t* out);
/* Inverse of pack; a final zero septet that is only padding is dropped (an '@' ending an 8k-septet text is ambiguous). */
int smppk_gsm_unpack(const uint8_t* in, size_t n, unsigned fill, dyn_sb_t* sept_out);
/* Fill bits that start the text on a septet boundary behind a UDH of udh_len octets. */
unsigned smppk_gsm_fill(size_t udh_len);
/* UTF-8 to UTF-16BE; EBAD on invalid UTF-8. */
int smppk_ucs2_encode(const uint8_t* s, size_t n, dyn_sb_t* out);
/* UTF-16BE to UTF-8; unpaired surrogates and an odd trailing octet become U+FFFD. */
int smppk_ucs2_to_utf8(const uint8_t* in, size_t n, dyn_sb_t* out);
/* UTF-8 to ISO-8859-1 (or US-ASCII when ascii); EBAD on invalid UTF-8 or a character above the range. */
int smppk_latin1_encode(const uint8_t* s, size_t n, int ascii, dyn_sb_t* out);
/* ISO-8859-1 (or US-ASCII when ascii; bytes above 0x7F become U+FFFD) to UTF-8. */
int smppk_latin1_to_utf8(const uint8_t* in, size_t n, int ascii, dyn_sb_t* out);

/* Splits units into parts of at most part_cap (first_cap when one part suffices) without cutting an ESC pair or surrogate pair. */
int smppk_split(const uint8_t* u, size_t n, int kind, size_t first_cap, size_t part_cap, uint32_t* off, uint32_t* len, size_t max_parts, size_t* nparts);
/* Writes the concatenation UDH (6 octets with an 8-bit reference, 7 with a 16-bit one) and returns its length. */
size_t smppk_udh_concat(uint8_t out[7], uint16_t ref, unsigned total, unsigned seq, int wide);

typedef struct {
    uint16_t ref;
    uint8_t total, seq;
    int found;
} smppk_concat_t;

/* Parses the UDH at the start of ud; *udh_len includes UDHL; EBAD when it is truncated or an element overruns. */
int smppk_udh_parse(const uint8_t* ud, size_t n, size_t* udh_len, smppk_concat_t* c);

typedef struct smppk_reasm smppk_reasm_t;

typedef struct {
    dyn_sb_t data, meta;
    unsigned have, total;
} smppk_asm_t;

/* max_msgs messages; max_bytes (0: no limit) counts the part bytes and the kept first PDU of each message. */
smppk_reasm_t* smppk_reasm_new(size_t max_msgs, size_t max_bytes, uint64_t timeout_ms);
void smppk_reasm_free(smppk_reasm_t* r);
/* Stores one part; 1 when the message is complete (out filled, caller frees both buffers), 0 stored, negative on error. */
int smppk_reasm_add(smppk_reasm_t* r, uint64_t now, const uint8_t* key, size_t keyn, unsigned ref, unsigned total, unsigned seq, const uint8_t* data, size_t n, const uint8_t* meta, size_t metan, smppk_asm_t* out);
/* Removes one message whose first part is older than the timeout and returns its parts in order; 1 when one was taken, negative on out of memory (it stays). */
int smppk_reasm_expire(smppk_reasm_t* r, uint64_t now, smppk_asm_t* out);
size_t smppk_reasm_count(const smppk_reasm_t* r);
size_t smppk_reasm_bytes(const smppk_reasm_t* r);
/* Counters since creation: evicted for limits, duplicate parts, expired messages. */
void smppk_reasm_stats(const smppk_reasm_t* r, uint64_t* evicted, uint64_t* dups, uint64_t* expired);

typedef struct {
    const char *id, *sub, *dlvrd, *submit_date, *done_date, *stat, *err, *text;
    uint32_t id_n, sub_n, dlvrd_n, submit_date_n, done_date_n, stat_n, err_n, text_n;
} smppk_dlr_t;

/* Parses an SMPP Appendix B receipt text (id, sub, dlvrd, submit date, done date, stat, err, text); 1 when id and stat are present. */
int smppk_dlr_parse(const char* s, size_t n, smppk_dlr_t* d);
/* Formats a receipt text in the Appendix B layout. */
void smppk_dlr_format(dyn_sb_t* out, const char* id, const char* sub, const char* dlvrd, const char* submit_date, const char* done_date, const char* stat, const char* err, const char* text);
/* Name of a message_state value ("DELIVRD", "EXPIRED", ...), or NULL. */
const char* smppk_state_name(unsigned state);

typedef struct smppk_win smppk_win_t;

smppk_win_t* smppk_win_new(uint32_t window, uint64_t timeout_ms);
void smppk_win_free(smppk_win_t* w);
/* Takes the next free sequence number (1..0x7FFFFFFF, never in flight) for a request sent at now; 0 when the window is full or out of memory. */
uint32_t smppk_win_open(smppk_win_t* w, uint64_t now, uint32_t command_id, void* cookie);
/* Closes seq: returns 1 with its cookie and command_id when it was in flight, 0 when unknown (late or unsolicited). */
int smppk_win_close(smppk_win_t* w, uint32_t seq, uint32_t* command_id, void** cookie);
/* Removes the oldest request whose deadline passed; 1 and its seq/cookie, 0 when none. */
int smppk_win_expire(smppk_win_t* w, uint64_t now, uint32_t* seq, void** cookie);
/* Removes any in-flight request (for teardown); 1 and its seq/cookie, 0 when empty. */
int smppk_win_drain(smppk_win_t* w, uint32_t* seq, void** cookie);
uint32_t smppk_win_inflight(const smppk_win_t* w);
uint32_t smppk_win_size(const smppk_win_t* w);
/* Earliest deadline of any in-flight request, or 0 when none. */
uint64_t smppk_win_deadline(const smppk_win_t* w);
/* Delay before retry number attempt (0-based): min(max, base << attempt) scaled by 50..100 percent from jitter. */
uint64_t smppk_backoff(uint64_t base_ms, uint64_t max_ms, unsigned attempt, uint32_t jitter);

#endif
