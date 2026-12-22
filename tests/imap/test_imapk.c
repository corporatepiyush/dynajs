/*
 * test_imapk.c -- src/core/imapk, the IMAP4rev2 client kernel (S9 M3 slice I1): streaming response parser,
 * modified UTF-7 codec, command builder. Pure C17, no I/O, no engine: every call can run on a pool thread.
 * Oracles: RFC 9051 sections 6-8 server lines (SELECT/EXAMINE/LIST/LIST-EXTENDED/NAMESPACE/STATUS/ESEARCH/APPEND/
 * COPY/MOVE/UID/IDLE examples and the section 8 session incl. the ENVELOPE/BODY FETCH and the BODY[HEADER] literal),
 * RFC 3501 7.4.2 multipart BODYSTRUCTURE, RFC 7162 VANISHED/MODSEQ/HIGHESTMODSEQ, RFC 4315 APPENDUID/COPYUID,
 * RFC 2971 ID, RFC 3516 BINARY literal8, RFC 3501 5.1.3 mUTF-7 example, errata 7343 (SP before empty resp-text
 * optional) and 7323 (BADCHARSET list; the bare-atom form of the 6.4.4 example is also accepted).
 * Known RFC example typos rejected on purpose (strict single SP): 6.3.9 "LIST () "."  "INBOX"" and 6.3.10
 * "NAMESPACE (("INBOX." ".")) NIL  NIL".
 * Contract notes (no comments in src): views are valid until the next feed/reset; a response wholly inside one
 * fed chunk is parsed in place (zero copy), else buffered; a literal is only recognised at the end of a non-status
 * line after SP or "("; tag <= 32 octets; mUTF-7 decode is canonical-only (adjacent base64 runs, directly
 * representable ASCII, non-zero pad bits, lone surrogates and U+0000 refused) so encode(decode(x)) == x.
 * Seeded: DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS scales. [split] byte-by-byte and random-chunk equivalence,
 * [gen] random token trees vs the generator's model, [oom] every allocation index fails once, live count 0,
 * [fuzz] src/fuzz/fuzz_imapk.c (framer vs whole-buffer model, re-serialise/re-parse, mUTF-7 vs a bit-level
 * model, seq-set vs a split model, builder round trip, date-time round trip) over seeds and mutations.
 */
#include "dyn-imapk.h"
#include "../../src/core/dyn-sat.h"
#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static long live, fail_at, nalloc;

static void* t_realloc(void* ud, void* p, size_t n)
{
    void* q;
    (void)ud;
    if (!n) {
        if (p)
            live--;
        free(p);
        return NULL;
    }
    if (fail_at && ++nalloc == fail_at)
        return NULL;
    {
        int fresh = !p;
        q = realloc(p, n);
        if (q && fresh)
            live++;
    }
    return q;
}

static uint8_t* dup_exact(const char* s, size_t n)
{
    uint8_t* p = malloc(n ? n : 1);
    if (!p)
        abort();
    memcpy(p, s, n);
    return p;
}

static int feed_split(imapk_parser_t* p, const uint8_t* s, size_t n, size_t step, size_t* consumed)
{
    size_t at = 0, u;
    int rc = IMAPK_NEED;
    while (at < n) {
        size_t c = step && n - at > step ? step : n - at;
        rc = imapk_feed(p, s + at, c, &u);
        at += u;
        if (rc != IMAPK_NEED)
            break;
    }
    *consumed = at;
    return rc;
}

static int parse1(const char* wire, size_t n, imapk_cfg_t* cfg, imapk_parser_t* p, size_t step, size_t* used)
{
    uint8_t* b = dup_exact(wire, n);
    size_t u;
    int rc;
    imapk_parser_init(p, cfg);
    rc = feed_split(p, b, n, step, &u);
    if (used)
        *used = u;
    if (rc == IMAPK_OK && step == 0) {
        static uint8_t keep[70000];
        if (u <= sizeof keep) {
            memcpy(keep, b, u);
            rc = imapk_parse_frame(p, keep, u);
        }
    }
    free(b);
    return rc;
}

typedef struct {
    const char* w;
    int kind, status, data, code;
    unsigned long long num;
} vec_t;

#define U IMAPK_R_UNTAGGED
#define T IMAPK_R_TAGGED
static const vec_t vecs[] = {
    { "* 172 EXISTS\r\n", U, 0, IMAPK_D_EXISTS, 0, 172 },
    { "* OK [UIDVALIDITY 3857529045] UIDs valid\r\n", U, IMAPK_S_OK, 0, IMAPK_C_UIDVALIDITY, 0 },
    { "* OK [UIDNEXT 4392] Predicted next UID\r\n", U, IMAPK_S_OK, 0, IMAPK_C_UIDNEXT, 0 },
    { "* FLAGS (\\Answered \\Flagged \\Deleted \\Seen \\Draft)\r\n", U, 0, IMAPK_D_FLAGS, 0, 0 },
    { "* OK [PERMANENTFLAGS (\\Deleted \\Seen \\*)] Limited\r\n", U, IMAPK_S_OK, 0, IMAPK_C_PERMANENTFLAGS, 0 },
    { "* LIST () \"/\" INBOX\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "A142 OK [READ-WRITE] SELECT completed\r\n", T, IMAPK_S_OK, 0, IMAPK_C_READ_WRITE, 0 },
    { "* OK [CLOSED] Previous mailbox is now closed\r\n", U, IMAPK_S_OK, 0, IMAPK_C_CLOSED, 0 },
    { "* OK [PERMANENTFLAGS ()] No permanent flags permitted\r\n", U, IMAPK_S_OK, 0, IMAPK_C_PERMANENTFLAGS, 0 },
    { "* 22 EXPUNGE\r\n", U, 0, IMAPK_D_EXPUNGE, 0, 22 },
    { "* 14 FETCH (UID 1305 FLAGS (\\Seen \\Deleted))\r\n", U, 0, IMAPK_D_FETCH, 0, 14 },
    { "* ENABLED CONDSTORE\r\n", U, 0, IMAPK_D_ENABLED, 0, 0 },
    { "a1 OK Conditional Store enabled\r\n", T, IMAPK_S_OK, 0, 0, 0 },
    { "* CAPABILITY IMAP4rev2 STARTTLS AUTH=GSSAPI LOGINDISABLED\r\n", U, 0, IMAPK_D_CAPABILITY, 0, 0 },
    { "* STATUS blurdybloop (MESSAGES 231 UIDNEXT 44292)\r\n", U, 0, IMAPK_D_STATUS, 0, 0 },
    { "* LIST (\\Noselect) \".\" #news.\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* LIST (\\Noselect) \"/\" ~/Mail/foo\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* LIST (\\Subscribed \\NonExistent) \"/\" \"Fruit/Peach\"\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* LIST () \"/\" \"Foo\" (\"CHILDINFO\" (\"SUBSCRIBED\"))\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* LIST () \".\" \"foo\" (CHILDINFO (\"SUBSCRIBED\"))\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* LIST () \"/\" \"NewMailbox\" (\"OLDNAME\" (\"OldMailbox\"))\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* STATUS \"INBOX\" (MESSAGES 17 UNSEEN 16)\r\n", U, 0, IMAPK_D_STATUS, 0, 0 },
    { "* NAMESPACE ((\"\" \"/\")) NIL NIL\r\n", U, 0, IMAPK_D_NAMESPACE, 0, 0 },
    { "* NAMESPACE ((\"\" \"/\")) ((\"~\" \"/\")) ((\"#shared/\" \"/\") (\"#public/\" \"/\")(\"#ftp/\" \"/\")(\"#news.\" \".\"))\r\n", U, 0, IMAPK_D_NAMESPACE, 0, 0 },
    { "* NAMESPACE ((\"\" \"/\")(\"#mh/\" \"/\" \"X-PARAM\" (\"FLAG1\" \"FLAG2\"))) NIL NIL\r\n", U, 0, IMAPK_D_NAMESPACE, 0, 0 },
    { "* ESEARCH (TAG \"A282\") MIN 2 COUNT 3\r\n", U, 0, IMAPK_D_ESEARCH, 0, 0 },
    { "* ESEARCH (TAG \"A283\") ALL 2,10:11\r\n", U, 0, IMAPK_D_ESEARCH, 0, 0 },
    { "* ESEARCH (TAG \"A284\")\r\n", U, 0, IMAPK_D_ESEARCH, 0, 0 },
    { "* ESEARCH (TAG \"A285\") UID MIN 7 MAX 3800\r\n", U, 0, IMAPK_D_ESEARCH, 0, 0 },
    { "* ESEARCH UID COUNT 17 ALL 4:18,21,28\r\n", U, 0, IMAPK_D_ESEARCH, 0, 0 },
    { "* ESEARCH (TAG \"G283\") ALL 3:15,27,29:103\r\n", U, 0, IMAPK_D_ESEARCH, 0, 0 },
    { "B283 NO [BADCHARSET UTF-8] KOI8-R is not supported\r\n", T, IMAPK_S_NO, 0, IMAPK_C_BADCHARSET, 0 },
    { "B284 NO [BADCHARSET (UTF-8 \"US-ASCII\")] no\r\n", T, IMAPK_S_NO, 0, IMAPK_C_BADCHARSET, 0 },
    { "+ Ready for literal data\r\n", IMAPK_R_CONT, 0, 0, 0, 0 },
    { "A003 OK [APPENDUID 38505 3955] APPEND completed\r\n", T, IMAPK_S_OK, 0, IMAPK_C_APPENDUID, 0 },
    { "A004 OK [COPYUID 38505 304,319:320 3956:3958] Done\r\n", T, IMAPK_S_OK, 0, IMAPK_C_COPYUID, 0 },
    { "* NO [UIDNOTSTICKY] Non-persistent UIDs\r\n", U, IMAPK_S_NO, 0, IMAPK_C_UIDNOTSTICKY, 0 },
    { "* LIST () \".\" funny\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* OK [UIDVALIDITY 1]\r\n", U, IMAPK_S_OK, 0, IMAPK_C_UIDVALIDITY, 0 },
    { "+ idling\r\n", IMAPK_R_CONT, 0, 0, 0, 0 },
    { "A002 OK IDLE terminated\r\n", T, IMAPK_S_OK, 0, 0, 0 },
    { "* 2 FETCH (FLAGS (\\Deleted \\Seen))\r\n", U, 0, IMAPK_D_FETCH, 0, 2 },
    { "* OK [COPYUID 432432 42:69 1202:1229]\r\n", U, IMAPK_S_OK, 0, IMAPK_C_COPYUID, 0 },
    { "* 23 FETCH (FLAGS (\\Seen) UID 4827313)\r\n", U, 0, IMAPK_D_FETCH, 0, 23 },
    { "* OK IMAP4rev2 server ready\r\n", U, IMAPK_S_OK, 0, 0, 0 },
    { "* NO Disk is 98% full, please delete unnecessary data\r\n", U, IMAPK_S_NO, 0, 0, 0 },
    { "A223 NO COPY failed: disk is full\r\n", T, IMAPK_S_NO, 0, 0, 0 },
    { "* BAD Command line too long\r\n", U, IMAPK_S_BAD, 0, 0, 0 },
    { "* PREAUTH IMAP4rev2 server logged in as Smith\r\n", U, IMAPK_S_PREAUTH, 0, 0, 0 },
    { "* BYE Autologout; idle for too long\r\n", U, IMAPK_S_BYE, 0, 0, 0 },
    { "* CAPABILITY STARTTLS AUTH=GSSAPI IMAP4rev2 LOGINDISABLED XPIG-LATIN\r\n", U, 0, IMAPK_D_CAPABILITY, 0, 0 },
    { "* ENABLED CONDSTORE QRESYNC\r\n", U, 0, IMAPK_D_ENABLED, 0, 0 },
    { "* 23 FETCH (FLAGS (\\Seen) RFC822.SIZE 44827 UID 447)\r\n", U, 0, IMAPK_D_FETCH, 0, 23 },
    { "+ Ready for additional command text\r\n", IMAPK_R_CONT, 0, 0, 0, 0 },
    { "* OK [CAPABILITY STARTTLS AUTH=SCRAM-SHA-256 LOGINDISABLED IMAP4rev2] IMAP4rev2 Service Ready\r\n", U, IMAPK_S_OK, 0, IMAPK_C_CAPABILITY, 0 },
    { "* LIST () \"/\" INBOX (\"OLDNAME\" (\"inbox\"))\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* 12 FETCH (FLAGS (\\Seen) INTERNALDATE \"17-Jul-1996 02:44:25 -0700\" RFC822.SIZE 4286 ENVELOPE (\"Wed, 17 Jul 1996 02:23:25 -0700 (PDT)\" \"IMAP4rev2 WG mtg summary and minutes\" ((\"Terry Gray\" NIL \"gray\" \"cac.washington.edu\")) ((\"Terry Gray\" NIL \"gray\" \"cac.washington.edu\")) ((\"Terry Gray\" NIL \"gray\" \"cac.washington.edu\")) ((NIL NIL \"imap\" \"cac.washington.edu\")) ((NIL NIL \"minutes\" \"CNRI.Reston.VA.US\")(\"John Klensin\" NIL \"KLENSIN\" \"MIT.EDU\")) NIL NIL \"<B27397-0100000@cac.washington.ed>\") BODY (\"TEXT\" \"PLAIN\" (\"CHARSET\" \"US-ASCII\") NIL NIL \"7BIT\" 3028 92))\r\n", U, 0, IMAPK_D_FETCH, 0, 12 },
    { "* 12 FETCH (FLAGS (\\Seen \\Deleted))\r\n", U, 0, IMAPK_D_FETCH, 0, 12 },
    { "* BYE IMAP4rev2 server terminating connection\r\n", U, IMAPK_S_BYE, 0, 0, 0 },
    { "a006 OK LOGOUT completed\r\n", T, IMAPK_S_OK, 0, 0, 0 },
    { "* 1 FETCH (BODYSTRUCTURE ((\"TEXT\" \"PLAIN\" (\"CHARSET\" \"US-ASCII\") NIL NIL \"7BIT\" 1152 23)(\"TEXT\" \"PLAIN\" (\"CHARSET\" \"US-ASCII\" \"NAME\" \"cc.diff\") \"<960723163407.20117h@cac.washington.edu>\" \"Compiler diff\" \"BASE64\" 4554 73) \"MIXED\"))\r\n", U, 0, IMAPK_D_FETCH, 0, 1 },
    { "* 3 FETCH (BODYSTRUCTURE ((\"TEXT\" \"PLAIN\" NIL NIL NIL \"7BIT\" 10 1 NIL NIL NIL NIL)(\"MESSAGE\" \"RFC822\" NIL NIL NIL \"7BIT\" 342 (NIL \"s\" NIL NIL NIL NIL NIL NIL NIL NIL) (\"IMAGE\" \"PNG\" (\"NAME\" \"a.png\") NIL NIL \"BASE64\" 100 NIL (\"attachment\" (\"FILENAME\" \"a.png\")) (\"en\" \"de\") \"loc\" 7 (1 \"x\" (2))) 12) \"MIXED\" (\"BOUNDARY\" \"b\") (\"inline\" NIL) \"en\" NIL))\r\n", U, 0, IMAPK_D_FETCH, 0, 3 },
    { "* VANISHED (EARLIER) 300:310,405,411\r\n", U, 0, IMAPK_D_VANISHED, 0, 0 },
    { "* VANISHED 405,407,410,425\r\n", U, 0, IMAPK_D_VANISHED, 0, 0 },
    { "* OK [HIGHESTMODSEQ 715194045007] Highest\r\n", U, IMAPK_S_OK, 0, IMAPK_C_HIGHESTMODSEQ, 0 },
    { "* 1 FETCH (UID 4 MODSEQ (12121231000))\r\n", U, 0, IMAPK_D_FETCH, 0, 1 },
    { "a103 OK [MODIFIED 7,9] Conditional STORE failed\r\n", T, IMAPK_S_OK, 0, IMAPK_C_MODIFIED, 0 },
    { "* OK [NOMODSEQ] Sorry, this mailbox format doesn't support modsequences\r\n", U, IMAPK_S_OK, 0, IMAPK_C_NOMODSEQ, 0 },
    { "* SEARCH 2 5 6 (MODSEQ 917162500)\r\n", U, 0, IMAPK_D_SEARCH, 0, 0 },
    { "* SEARCH\r\n", U, 0, IMAPK_D_SEARCH, 0, 0 },
    { "* 4 RECENT\r\n", U, 0, IMAPK_D_RECENT, 0, 4 },
    { "* LSUB () \".\" #news.comp.mail.misc\r\n", U, 0, IMAPK_D_LSUB, 0, 0 },
    { "* ID (\"name\" \"Cyrus\" \"version\" \"1.5\" \"os\" \"sunos\" \"os-version\" \"5.5\" \"support-url\" \"mailto:cyrus-bugs+@andrew.cmu.edu\")\r\n", U, 0, IMAPK_D_ID, 0, 0 },
    { "* ID NIL\r\n", U, 0, IMAPK_D_ID, 0, 0 },
    { "* LIST (\\HasNoChildren) \"/\" \"[Gmail]/Sent Mail\"\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* LIST (\\HasNoChildren) \"/\" [Gmail]/Drafts\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* LIST (\\Noselect) \"\\\\\" {5}\r\nfoo\\b\r\n", U, 0, IMAPK_D_LIST, 0, 0 },
    { "* 7 FETCH (BINARY[1] ~{4}\r\n\x00\x01\x02\x03 BINARY.SIZE[2] 99)\r\n", U, 0, IMAPK_D_FETCH, 0, 7 },
    { "* 8 FETCH (BODY[1.2.HEADER.FIELDS (DATE FROM)]<0> {5}\r\nab\r\nc BODY[TEXT] NIL BODY[] \"\" X-GM-LABELS (\\Inbox foo))\r\n", U, 0, IMAPK_D_FETCH, 0, 8 },
    { "+ dGVzdA==\r\n", IMAPK_R_CONT, 0, 0, 0, 0 },
    { "+\r\n", IMAPK_R_CONT, 0, 0, 0, 0 },
    { "a OK\r\n", T, IMAPK_S_OK, 0, 0, 0 },
    { "* OK [ALERT] System shutdown in 10 minutes\r\n", U, IMAPK_S_OK, 0, IMAPK_C_ALERT, 0 },
    { "* OK [XFOO some arbitrary text] fine\r\n", U, IMAPK_S_OK, 0, IMAPK_C_OTHER, 0 },
    { "* XUNKNOWN (a \"b\" {1}\r\nc) 7\r\n", U, 0, IMAPK_D_OTHER, 0, 0 },
    { "+ Ready {3}\r\n", IMAPK_R_CONT, 0, 0, 0, 0 },
    { "a OK see {3}\r\n", T, IMAPK_S_OK, 0, 0, 0 },
    { "* OK utf8 text \xc3\xa4\xe5\x8f\xb0\r\n", U, IMAPK_S_OK, 0, 0, 0 },
};

static const char* bad[] = {
    "* 1 EXISTS\n", "* 1 EXISTS\r\r\n", "* 1 EXISTS\rx\r\n", "* X \"a\\qb\"\r\n", "* X \"ab\r\n", "* X \"\xc3\x28\"\r\n",
    "* X a  b\r\n", "* X a \r\n", "* X a(b)\r\n", "* 0 FETCH (UID 1)\r\n", "* 1 FETCH ()\r\n", "* 1 FETCH (UID)\r\n",
    "* 1 FETCH (UID 0)\r\n", "* 1 FETCH (UID 4294967296)\r\n", "* 1 FETCH (INTERNALDATE \"31-Feb-2020 00:00:00 +0000\")\r\n",
    "* 1 FETCH (INTERNALDATE \"17-jul-1996 02:44:25 -0700\")\r\n", "* 1 FETCH (ENVELOPE (NIL NIL NIL NIL NIL NIL NIL NIL NIL))\r\n",
    "* 1 FETCH (BODYSTRUCTURE (\"TEXT\" \"PLAIN\" NIL NIL NIL \"7BIT\" 3))\r\n",
    "* 1 FETCH (BODY (\"TEXT\" \"PLAIN\" NIL NIL NIL \"7BIT\" 3 1 NIL))\r\n",
    "* 1 FETCH (BODYSTRUCTURE ((\"TEXT\" \"PLAIN\" NIL NIL NIL \"7BIT\" 3 1)))\r\n", "A OK [COPYUID 1 1:3 4:5] x\r\n",
    "A OK [APPENDUID 0 1] x\r\n", "* OK [PERMANENTFLAGS \\Seen] x\r\n", "* FLAGS (\\Seen \\*)\r\n", "* LIST () \"ab\" x\r\n",
    "* ESEARCH MIN 0\r\n", "* SEARCH 0\r\n", "* VANISHED 1:*\r\n", "* X {99999999999999999999}\r\n", "* CAPABILITY\r\n",
    "* OK bad \xff text\r\n", "* OK [ALERT x] y\r\n", "* OK [UIDNEXT] y\r\n", "* 1 FETCH (BODY[0] NIL)\r\n",
    "* 1 FETCH (BODY[1.0.TEXT] NIL)\r\n", "* 1 FETCH (BODY.PEEK[] NIL)\r\n", "* 1 FETCH (BINARY[1.TEXT] NIL)\r\n",
    "abcdefghijabcdefghijabcdefghijabc OK x\r\n", "a XX done\r\n", "a+ OK x\r\n", "* X \x01\r\n", "* X {3}\r\na\x00" "c\r\n",
    "* X a{3}\r\nabc\r\n", "* OK [UIDVALIDITY 1]x\r\n", "* 1 FETCH (FLAGS (\\Seen)(\\Answered))\r\n", "* OK [READ-WRITE\r\n",
    "* ID (\"a\")\r\n", "* NAMESPACE NIL NIL\r\n", "* STATUS x (MESSAGES)\r\n", "* STATUS x (UIDNEXT 0)\r\n", "* X ~{2}\r\nab \r\n",
    "* 1 FETCH (MODSEQ (0))\r\n", "A OK [COPYUID] x\r\n", "A OK [APPENDUID] x\r\n", "A OK [COPYUID 1] x\r\n", "* LIST (\\Noselect) \"/\" \"a\" (\"X\")\r\n", "* EXISTS\r\n", "* 1 EXPUNGE x\r\n", "\r\n",
};

static void dumps(imapk_buf_t* o, const uint8_t* s, size_t n, size_t step, imapk_cfg_t* cfg)
{
    imapk_parser_t p;
    size_t at = 0, u;
    imapk_parser_init(&p, cfg);
    while (at < n) {
        size_t c = step && n - at > step ? step : n - at;
        int rc = imapk_feed(&p, s + at, c, &u);
        at += u;
        if (rc == IMAPK_OK) {
            const imapk_resp_t* r = &p.resp;
            uint32_t i;
            char h[64];
            snprintf(h, sizeof h, "%d %d %d %d %llu %llu|", r->kind, r->status, r->data, r->code, (unsigned long long)r->num, (unsigned long long)r->cnum);
            imapk_buf_put(o, h, strlen(h));
            for (i = 0; i < r->nnodes; i++) {
                snprintf(h, sizeof h, "%u.%u.%u.%u:", r->nodes[i].type, r->nodes[i].fl, r->nodes[i].nkids, r->nodes[i].end);
                imapk_buf_put(o, h, strlen(h));
                imapk_buf_put(o, r->base + r->nodes[i].off, r->nodes[i].type == IMAPK_T_LIST ? 0 : r->nodes[i].len);
            }
            imapk_buf_put(o, r->base + r->text, r->textn);
            imapk_buf_put(o, "\n", 1);
        } else if (rc != IMAPK_NEED) {
            imapk_buf_put(o, "ERR", 3);
            break;
        }
    }
    imapk_parser_free(&p);
}

static void test_vectors(void)
{
    size_t k, step, u;
    imapk_parser_t p;
    imapk_buf_t all;
    imapk_buf_init(&all, NULL);
    for (k = 0; k < sizeof vecs / sizeof vecs[0]; k++) {
        const vec_t* v = &vecs[k];
        size_t n = strlen(v->w);
        if (strstr(v->w, "BINARY[1] ~{4}"))
            n = 31 + strlen(v->w + 31);
        for (step = 0; step < 3; step++) {
            int rc = parse1(v->w, n, NULL, &p, step == 2 ? 1 : step == 1 ? 7 : 0, &u);
            FK_CHECK(rc == IMAPK_OK, "vector %zu step %zu rc %d: %s", k, step, rc, v->w);
            if (rc == IMAPK_OK) {
                FK_CHECK(p.resp.kind == v->kind && p.resp.status == v->status && p.resp.data == v->data && p.resp.code == v->code
                        && p.resp.num == v->num && u == n,
                    "vector %zu fields k%d s%d d%d c%d n%llu u%zu", k, p.resp.kind, p.resp.status, p.resp.data, p.resp.code,
                    (unsigned long long)p.resp.num, u);
            }
            imapk_parser_free(&p);
        }
        imapk_buf_put(&all, v->w, n);
    }
    {
        imapk_buf_t a, b, c;
        uint8_t* s = dup_exact(all.p, all.n);
        imapk_buf_init(&a, NULL);
        imapk_buf_init(&b, NULL);
        imapk_buf_init(&c, NULL);
        dumps(&a, s, all.n, 0, NULL);
        dumps(&b, s, all.n, 1, NULL);
        dumps(&c, s, all.n, 13, NULL);
        FK_CHECK(a.n == b.n && !memcmp(a.p, b.p, a.n) && a.n == c.n && !memcmp(a.p, c.p, a.n), "[split] transcript whole/byte/13 differ");
        imapk_buf_put(&a, "", 1);
        FK_CHECK(!strstr(a.p, "ERR"), "transcript has an error");
        a.n--;
        {
            fk_rng_t r = fk_stream("split");
            unsigned long it, iters = fk_iters(40);
            for (it = 0; it < iters; it++) {
                imapk_parser_t q;
                imapk_buf_t d;
                size_t at = 0, uu;
                imapk_buf_init(&d, NULL);
                imapk_parser_init(&q, NULL);
                while (at < all.n) {
                    size_t ch = fk_split(&r, all.n - at);
                    int rc = imapk_feed(&q, s + at, ch, &uu);
                    at += uu;
                    if (rc == IMAPK_OK)
                        imapk_buf_put(&d, "+", 1);
                    else if (rc != IMAPK_NEED)
                        break;
                }
                FK_CHECK(d.n == sizeof vecs / sizeof vecs[0] && at == all.n, "[split] random chunking lost responses %zu", d.n);
                imapk_parser_free(&q);
                imapk_buf_free(&d);
            }
        }
        imapk_buf_free(&a);
        imapk_buf_free(&b);
        imapk_buf_free(&c);
        free(s);
    }
    imapk_buf_free(&all);
}

static size_t vfind(const char* s)
{
    size_t k;
    for (k = 0; k < sizeof vecs / sizeof vecs[0]; k++)
        if (strstr(vecs[k].w, s))
            return k;
    abort();
}

static void test_details(void)
{
    imapk_parser_t p;
    imapk_buf_t o;
    imapk_att_t a;
    uint32_t it = 0, kinds = 0;
    char w[600];
    const char* hdr = "Date: Wed, 17 Jul 1996 02:23:25 -0700 (PDT)\r\nFrom: Terry Gray <gray@cac.washington.edu>\r\n"
                      "Subject: IMAP4rev2 WG mtg summary and minutes\r\nTo: imap@cac.washington.edu\r\n"
                      "cc: minutes@CNRI.Reston.VA.US, John Klensin <KLENSIN@MIT.EDU>\r\n"
                      "Message-Id: <B27397-0100000@cac.washington.edu>\r\nMIME-Version: 1.0\r\nContent-Type: TEXT/PLAIN; CHARSET=US-ASCII\r\n\r\n";
    int n = snprintf(w, sizeof w, "* 12 FETCH (BODY[HEADER] {%zu}\r\n%s)\r\n", strlen(hdr), hdr);
    FK_CHECK(strlen(hdr) == 342, "section 8 header literal is {342}");
    imapk_buf_init(&o, NULL);
    FK_CHECK(parse1(w, (size_t)n, NULL, &p, 0, NULL) == IMAPK_OK, "section 8 BODY[HEADER] literal");
    FK_CHECK(imapk_fetch_next(&p.resp, &it, &a) == 1 && a.kind == IMAPK_A_BODY_SECTION && p.resp.nodes[a.value].type == IMAPK_T_LIT
            && p.resp.nodes[a.value].len == strlen(hdr) && !memcmp(p.resp.base + p.resp.nodes[a.value].off, hdr, strlen(hdr)),
        "BODY[HEADER] literal payload view");
    imapk_parser_free(&p);
    FK_CHECK(parse1(vecs[vfind("INTERNALDATE")].w, strlen(vecs[vfind("INTERNALDATE")].w), NULL, &p, 0, NULL) == IMAPK_OK, "section 8 FETCH");
    it = 0;
    while (imapk_fetch_next(&p.resp, &it, &a) == 1) {
        kinds |= 1u << a.kind;
        if (a.kind == IMAPK_A_INTERNALDATE)
            FK_CHECK(a.num == 837596665ull, "INTERNALDATE unix %llu", (unsigned long long)a.num);
        if (a.kind == IMAPK_A_RFC822_SIZE)
            FK_CHECK(a.num == 4286, "RFC822.SIZE");
    }
    FK_CHECK(kinds == ((1u << IMAPK_A_FLAGS) | (1u << IMAPK_A_INTERNALDATE) | (1u << IMAPK_A_RFC822_SIZE) | (1u << IMAPK_A_ENVELOPE) | (1u << IMAPK_A_BODY)),
        "section 8 FETCH att kinds %x", kinds);
    imapk_parser_free(&p);
    FK_CHECK(parse1(vecs[1].w, strlen(vecs[1].w), NULL, &p, 0, NULL) == IMAPK_OK && p.resp.cnum == 3857529045ull, "UIDVALIDITY value");
    imapk_parser_free(&p);
    FK_CHECK(parse1(vecs[vfind("COPYUID 38505")].w, strlen(vecs[vfind("COPYUID 38505")].w), NULL, &p, 0, NULL) == IMAPK_OK && p.resp.cnum == 38505
            && p.resp.cnitems == 3,
        "COPYUID");
    imapk_parser_free(&p);
    FK_CHECK(parse1(vecs[vfind("{5}\r\nfoo")].w, strlen(vecs[vfind("{5}\r\nfoo")].w), NULL, &p, 0, NULL) == IMAPK_OK, "literal mailbox");
    o.n = 0;
    FK_CHECK(imapk_str(&p.resp, p.resp.nodes[p.resp.nodes[p.resp.first].end].end, &o) == IMAPK_OK && o.n == 5 && !memcmp(o.p, "foo\\b", 5),
        "literal mailbox value");
    o.n = 0;
    FK_CHECK(imapk_str(&p.resp, p.resp.nodes[p.resp.first].end, &o) == IMAPK_OK && o.n == 1 && o.p[0] == '\\', "escaped delimiter");
    imapk_parser_free(&p);
    {
        const char* x = "* X a {3}\r\nabc\r\n";
        size_t u;
        FK_CHECK(parse1(x, strlen(x), NULL, &p, 0, &u) == IMAPK_OK && u == strlen(x), "SP literal");
        imapk_parser_free(&p);
        x = "* X a{3}\r\nabc\r\n";
        FK_CHECK(parse1(x, strlen(x), NULL, &p, 0, &u) == IMAPK_EBAD && u == 10, "literal needs SP or ( before it: rc/used %zu", u);
        imapk_parser_free(&p);
        x = "* X {3}\r\na\x00" "c\r\n";
        FK_CHECK(parse1(x, 14, NULL, &p, 0, &u) == IMAPK_EBAD && u == 10, "NUL in {n} refused by the framer: used %zu", u);
        imapk_parser_free(&p);
        {
            imapk_cfg_t cfg;
            imapk_cfg_default(&cfg);
            cfg.flags = IMAPK_F_LITNUL;
            FK_CHECK(parse1(x, 14, &cfg, &p, 0, &u) == IMAPK_OK, "LITNUL accepts NUL");
            imapk_parser_free(&p);
        }
        x = "+ Ready {3}\r\n* 1 EXISTS\r\n";
        FK_CHECK(parse1(x, strlen(x), NULL, &p, 0, &u) == IMAPK_OK && u == 13 && p.resp.kind == IMAPK_R_CONT, "continuation text is never a literal");
        imapk_parser_free(&p);
        x = "a1 NO see {3}\r\n* 1 EXISTS\r\n";
        FK_CHECK(parse1(x, strlen(x), NULL, &p, 0, &u) == IMAPK_OK && u == 15, "tagged text is never a literal");
        imapk_parser_free(&p);
    }
    {
        char cw[600];
        size_t at = (size_t)snprintf(cw, sizeof cw, "A1 OK [COPYUID 9 ");
        uint32_t q;
        for (q = 0; q < 65; q++)
            at = dyn_snp_adv(at, sizeof cw, snprintf(cw + at, sizeof cw - at, "%s%u", q ? "," : "", 2 * q + 1));
        at = dyn_snp_adv(at, sizeof cw, snprintf(cw + at, sizeof cw - at, " 100:164] done\r\n"));
        FK_CHECK(parse1(cw, at, NULL, &p, 0, NULL) == IMAPK_OK, "COPYUID with 65 source ranges and one destination range");
        imapk_parser_free(&p);
        cw[at - 12] = '3';
        FK_CHECK(parse1(cw, at, NULL, &p, 0, NULL) == IMAPK_EBAD, "COPYUID 65 vs 64 refused");
        imapk_parser_free(&p);
    }
    {
        uint8_t* z = dup_exact("* 1 EXISTS\r\n* 2 EXISTS\r\n", 24);
        size_t u1, u2;
        imapk_parser_init(&p, NULL);
        FK_CHECK(imapk_feed(&p, z, 24, &u1) == IMAPK_OK && u1 == 12 && p.resp.base == z, "zero copy when the response is inside one chunk");
        FK_CHECK(imapk_feed(&p, z + 12, 5, &u2) == IMAPK_NEED && imapk_feed(&p, z + 17, 7, &u2) == IMAPK_OK && p.resp.base != z + 12
                && !memcmp(p.resp.base, z + 12, 12),
            "buffered copy when the response spans chunks");
        imapk_parser_free(&p);
        free(z);
    }
    imapk_buf_free(&o);
}

static void test_bad(void)
{
    size_t k, step;
    imapk_parser_t p;
    for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        size_t n = strlen(bad[k]);
        if (!strcmp(bad[k], "* X {3}\r\na"))
            n = 14;
        for (step = 0; step < 2; step++) {
            int rc = parse1(bad[k], n, NULL, &p, step, NULL);
            FK_CHECK(rc < 0, "malformed %zu accepted (rc %d): %s", k, rc, bad[k]);
            imapk_parser_free(&p);
        }
    }
}

static int lim(const char* w, size_t line, uint64_t lit, uint64_t resp, uint32_t depth, uint32_t items)
{
    imapk_cfg_t c;
    imapk_parser_t p;
    int rc;
    imapk_cfg_default(&c);
    c.line_max = line;
    c.literal_max = lit;
    c.resp_max = resp;
    c.depth_max = depth;
    c.items_max = items;
    rc = parse1(w, strlen(w), &c, &p, 1, NULL);
    imapk_parser_free(&p);
    return rc;
}

static void test_limits(void)
{
    const uint64_t L = IMAPK_LITERAL_MAX_DEFAULT, R = IMAPK_RESP_MAX_DEFAULT;
    FK_CHECK(lim("* 1 EXISTS\r\n", 10, L, R, 64, 100) == IMAPK_OK, "line 10 at max 10");
    FK_CHECK(lim("* 1 EXISTS\r\n", 9, L, R, 64, 100) == IMAPK_ELONG, "line 10 at max 9");
    FK_CHECK(lim("* 1 EXISTS\r\n", 0, L, R, 64, 100) == IMAPK_ELONG, "line max 0");
    FK_CHECK(lim("* X {5}\r\nabcde\r\n", 100, 5, R, 64, 100) == IMAPK_OK, "literal 5 at max 5");
    FK_CHECK(lim("* X {6}\r\nabcdef\r\n", 100, 5, R, 64, 100) == IMAPK_ELONG, "literal 6 at max 5");
    FK_CHECK(lim("* X {0}\r\n\r\n", 100, 0, R, 64, 100) == IMAPK_OK, "literal 0 at max 0");
    FK_CHECK(lim("* X {1}\r\na\r\n", 100, 0, R, 64, 100) == IMAPK_ELONG, "literal 1 at max 0");
    FK_CHECK(lim("* X {9223372036854775807}\r\n", 100, L, R, 64, 100) == IMAPK_ELONG, "literal 2^63-1");
    FK_CHECK(lim("* X {9223372036854775808}\r\n", 100, ~0ull, ~0ull, 64, 100) == IMAPK_ELONG, "literal 2^63 overflows");
    FK_CHECK(lim("* X (((a)))\r\n", 100, L, R, 3, 100) == IMAPK_OK, "depth 3 at max 3");
    FK_CHECK(lim("* X ((((a))))\r\n", 100, L, R, 3, 100) == IMAPK_ELONG, "depth 4 at max 3");
    FK_CHECK(lim("* X (a)\r\n", 100, L, R, 0, 100) == IMAPK_ELONG, "depth max 0");
    FK_CHECK(lim("* 1 FETCH (BODY[] NIL)\r\n", 100, L, R, 1, 100) == IMAPK_ELONG, "section counts as depth");
    FK_CHECK(lim("* X (a b) c\r\n", 100, L, R, 64, 4) == IMAPK_OK, "items 4 at max 4");
    FK_CHECK(lim("* X (a b) c\r\n", 100, L, R, 64, 3) == IMAPK_ELONG, "items 4 at max 3");
    FK_CHECK(lim("* X a\r\n", 100, L, R, 64, 0) == IMAPK_ELONG, "items max 0");
    FK_CHECK(lim("* X {3}\r\nabc\r\n", 100, L, 14, 64, 100) == IMAPK_OK, "resp 14 at max 14");
    FK_CHECK(lim("* X {3}\r\nabc\r\n", 100, L, 13, 64, 100) == IMAPK_ELONG, "resp 14 at max 13");
    FK_CHECK(lim("* X {3}\r\nabc\r\n", 100, L, 11, 64, 100) == IMAPK_ELONG, "literal past resp max");
    FK_CHECK(lim("abcdefghijabcdefghijabcdefghijab OK x\r\n", 100, L, R, 64, 100) == IMAPK_OK, "tag 32");
    FK_CHECK(lim("abcdefghijabcdefghijabcdefghijabc OK x\r\n", 100, L, R, 64, 100) == IMAPK_EBAD, "tag 33");
    FK_CHECK(lim("abcdefghijabcdefghij OK see {3}\r\n", 100, L, R, 64, 100) == IMAPK_OK, "20-octet tag status text is never a literal");
    FK_CHECK(lim("* 1 FETCH (UID 1) X OK {3}\r\nabc\r\n", 100, L, R, 64, 100) == IMAPK_EBAD, "data line literal");
    FK_CHECK(lim("* 1 FETCH (UID 4294967295)\r\n", 100, L, R, 64, 100) == IMAPK_OK, "UID max");
    FK_CHECK(lim("* 4294967295 EXISTS\r\n", 100, L, R, 64, 100) == IMAPK_OK && lim("* 4294967296 EXISTS\r\n", 100, L, R, 64, 100) == IMAPK_EBAD, "EXISTS 32-bit");
    FK_CHECK(lim("* X 9223372036854775807\r\n", 100, L, R, 64, 100) == IMAPK_OK, "number64 max");
}

static void test_utf7(void)
{
    static const struct {
        const char *u, *m;
    } ok[] = { { "~peter/mail/\xe5\x8f\xb0\xe5\x8c\x97/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", "~peter/mail/&U,BTFw-/&ZeVnLIqe-" }, { "&", "&-" },
        { "\xc3\xa4", "&AOQ-" }, { "\xf0\x9f\x98\x80", "&2D3eAA-" }, { "a&b\xc3\xa4&", "a&-b&AOQ-&-" }, { "", "" }, { "\x01", "&AAE-" },
        { "INBOX", "INBOX" } };
    static const char* nok[] = { "&", "&AOQ", "&AOQ-&AOQ-", "&AGE-", "&2D0-", "&3gA-", "&AOR-", "&AOQA-", "\xc3\xa4", "&A-", "&AAA-", "a\tb", "&*-" };
    size_t k;
    imapk_buf_t o;
    imapk_buf_init(&o, NULL);
    for (k = 0; k < sizeof ok / sizeof ok[0]; k++) {
        o.n = 0;
        FK_CHECK(imapk_mutf7_encode(&o, ok[k].u, strlen(ok[k].u)) == IMAPK_OK && o.n == strlen(ok[k].m) && !memcmp(o.p, ok[k].m, o.n), "encode %zu", k);
        o.n = 0;
        FK_CHECK(imapk_mutf7_decode(&o, ok[k].m, strlen(ok[k].m)) == IMAPK_OK && o.n == strlen(ok[k].u) && !memcmp(o.p, ok[k].u, o.n), "decode %zu", k);
    }
    for (k = 0; k < sizeof nok / sizeof nok[0]; k++) {
        o.n = 0;
        FK_CHECK(imapk_mutf7_decode(&o, nok[k], strlen(nok[k])) == IMAPK_EBAD, "decode accepted %s", nok[k]);
    }
    o.n = 0;
    FK_CHECK(imapk_mutf7_encode(&o, "a\0b", 3) == IMAPK_EBAD && imapk_mutf7_encode(&o, "\xed\xa0\x80", 3) == IMAPK_EBAD, "encode refuses NUL/surrogate");
    o.n = 0;
    FK_CHECK(imapk_mbox_decode(&o, "\xc3\xa4&-", 4, IMAPK_F_UTF8) == IMAPK_OK && o.n == 4, "UTF8=ACCEPT pass-through");
    FK_CHECK(imapk_mbox_decode(&o, "\xc3", 1, IMAPK_F_UTF8) == IMAPK_EBAD, "UTF8=ACCEPT validates");
    imapk_buf_free(&o);
}

static void test_seq(void)
{
    imapk_range_t r[8];
    size_t n;
    imapk_cmd_t c;
    uint32_t v1[] = { 1, 2, 3, 5, 7, 8 }, v2[] = { 3, 2 }, v3[] = { 0 }, v4[] = { 4294967295u };
    FK_CHECK(imapk_seqset_parse("1:3,5,7:*", 9, IMAPK_SEQ_STAR, r, 8, &n) == IMAPK_OK && n == 3 && r[2].hi == 0, "seq parse");
    FK_CHECK(imapk_seqset_has(r, n, 9, 10) && !imapk_seqset_has(r, n, 4, 10) && !imapk_seqset_has(r, n, 11, 10), "seq has");
    FK_CHECK(imapk_seqset_parse("1:3,5,7:*", 9, 0, r, 8, &n) == IMAPK_EBAD, "seq star refused for uid-set");
    FK_CHECK(imapk_seqset_parse("$", 1, IMAPK_SEQ_DOLLAR, r, 8, &n) == IMAPK_SEQ_LAST && imapk_seqset_parse("$", 1, 0, r, 8, &n) == IMAPK_EBAD, "seq $");
    {
        static const char* const mixed[] = { "$1", "$:2", "$,1", "1,$", "1:$", "$$", "$ " };
        size_t k;
        for (k = 0; k < sizeof mixed / sizeof mixed[0]; k++)
            FK_CHECK(imapk_seqset_parse(mixed[k], strlen(mixed[k]), IMAPK_SEQ_DOLLAR, r, 8, &n) == IMAPK_EBAD, "seq $ stands alone: %s", mixed[k]);
    }
    FK_CHECK(imapk_seqset_parse("0", 1, 0, r, 8, &n) == IMAPK_EBAD && imapk_seqset_parse("1:", 2, 0, r, 8, &n) == IMAPK_EBAD
            && imapk_seqset_parse("1,,2", 4, 0, r, 8, &n) == IMAPK_EBAD && imapk_seqset_parse("01", 2, 0, r, 8, &n) == IMAPK_EBAD
            && imapk_seqset_parse("", 0, 0, r, 8, &n) == IMAPK_EBAD && imapk_seqset_parse("1,", 2, 0, r, 8, &n) == IMAPK_EBAD,
        "seq malformed");
    FK_CHECK(imapk_seqset_parse("4294967295", 10, 0, r, 8, &n) == IMAPK_OK && imapk_seqset_parse("4294967296", 10, 0, r, 8, &n) == IMAPK_EBAD, "seq 32-bit edge");
    FK_CHECK(imapk_seqset_parse("5:2", 3, 0, r, 8, &n) == IMAPK_OK && imapk_seqset_has(r, n, 3, 0), "seq reversed range");
    imapk_cmd_init(&c, NULL);
    FK_CHECK(imapk_cmd_seqset(&c, v1, 6) == IMAPK_OK && c.b.n == 9 && !memcmp(c.b.p, "1:3,5,7:8", 9), "seq build");
    imapk_cmd_reset(&c);
    FK_CHECK(imapk_cmd_seqset(&c, v2, 2) == IMAPK_EBAD, "seq build unsorted");
    imapk_cmd_reset(&c);
    FK_CHECK(imapk_cmd_seqset(&c, v3, 1) == IMAPK_EBAD, "seq build zero");
    imapk_cmd_reset(&c);
    FK_CHECK(imapk_cmd_seqset(&c, v4, 1) == IMAPK_OK && c.b.n == 10, "seq build max");
    imapk_cmd_free(&c);
}

static int built(unsigned flags, const char* want, int (*fn)(imapk_cmd_t*, const char*, size_t), const char* arg, size_t an, uint32_t nsync)
{
    imapk_cfg_t cfg;
    imapk_cmd_t c;
    int ok;
    imapk_cfg_default(&cfg);
    cfg.flags = flags;
    imapk_cmd_init(&c, &cfg);
    imapk_cmd_begin(&c, "A0001", "X");
    imapk_cmd_sp(&c);
    fn(&c, arg, an);
    imapk_cmd_end(&c);
    ok = want ? !c.err && c.b.n == strlen(want) && !memcmp(c.b.p, want, c.b.n) && c.nsync == nsync : c.err != 0;
    if (!ok)
        printf("  built: got err %d [%.*s]\n", c.err, (int)(c.b.n > 80 ? 80 : c.b.n), c.b.p ? c.b.p : "");
    imapk_cmd_free(&c);
    return ok;
}

static int lit_bin(imapk_cmd_t* c, const char* s, size_t n)
{
    return imapk_cmd_literal(c, s, n, 1);
}

static void test_build(void)
{
    imapk_cmd_t c;
    char big[4200], tag[16];
    int64_t u;
    int z;
    memset(big, 'x', sizeof big);
    FK_CHECK(built(0, "A0001 X INBOX\r\n", imapk_cmd_mailbox, "INBOX", 5, 0), "mailbox atom");
    FK_CHECK(built(0, "A0001 X &U,BTFw-\r\n", imapk_cmd_mailbox, "\xe5\x8f\xb0\xe5\x8c\x97", 6, 0), "mailbox mutf7");
    FK_CHECK(built(IMAPK_F_UTF8, "A0001 X \"\xe5\x8f\xb0\xe5\x8c\x97\"\r\n", imapk_cmd_mailbox, "\xe5\x8f\xb0\xe5\x8c\x97", 6, 0), "mailbox utf8");
    FK_CHECK(built(0, "A0001 X \"\"\r\n", imapk_cmd_astring, "", 0, 0), "empty astring");
    FK_CHECK(built(0, "A0001 X \"NIL\"\r\n", imapk_cmd_astring, "NIL", 3, 0), "NIL astring quoted");
    FK_CHECK(built(0, "A0001 X \"a b\"\r\n", imapk_cmd_astring, "a b", 3, 0), "astring quoted");
    FK_CHECK(built(0, "A0001 X \"a\\\"b\\\\\"\r\n", imapk_cmd_astring, "a\"b\\", 4, 0), "quoted escapes");
    FK_CHECK(built(0, "A0001 X \"x[1]\"\r\n", imapk_cmd_astring, "x[1]", 4, 0), "bracket astring quoted");
    FK_CHECK(built(0, "A0001 X a]b\r\n", imapk_cmd_astring, "a]b", 3, 0), "resp-special astring");
    FK_CHECK(built(0, "A0001 X {4}\r\na\r\nb\r\n", imapk_cmd_astring, "a\r\nb", 4, 1), "CRLF goes to a literal");
    FK_CHECK(built(IMAPK_F_LITPLUS, "A0001 X {4+}\r\na\r\nb\r\n", imapk_cmd_string, "a\r\nb", 4, 0), "LITERAL+");
    FK_CHECK(built(IMAPK_F_LITMINUS, NULL, imapk_cmd_string, "a\0b", 3, 0), "NUL refused");
    FK_CHECK(built(0, "A0001 X {2}\r\n\xc3\xa4\r\n", imapk_cmd_string, "\xc3\xa4", 2, 1), "8-bit without UTF8 is a literal");
    FK_CHECK(built(IMAPK_F_BINARY, "A0001 X ~{3}\r\na\001b\r\n", lit_bin, "a\001b", 3, 1), "literal8");
    FK_CHECK(built(0, NULL, lit_bin, "a\0b", 3, 0), "literal8 needs BINARY");
    FK_CHECK(built(0, NULL, imapk_cmd_raw, "a\rb", 3, 0) && built(0, NULL, imapk_cmd_atom, "a b", 3, 0) && built(0, NULL, imapk_cmd_flag, "\\", 1, 0),
        "raw/atom/flag refuse");
    FK_CHECK(built(0, "A0001 X \\Seen\r\n", imapk_cmd_flag, "\\Seen", 5, 0) && built(0, "A0001 X $Junk\r\n", imapk_cmd_flag, "$Junk", 5, 0), "flags");
    {
        imapk_cfg_t cfg;
        imapk_cfg_default(&cfg);
        cfg.flags = IMAPK_F_LITMINUS;
        imapk_cmd_init(&c, &cfg);
        imapk_cmd_literal(&c, big, 4096, 0);
        FK_CHECK(c.nsync == 0 && !memcmp(c.b.p, "{4096+}", 7), "LITERAL- 4096 non-sync");
        imapk_cmd_reset(&c);
        imapk_cmd_literal(&c, big, 4097, 0);
        FK_CHECK(c.nsync == 1 && !memcmp(c.b.p, "{4097}", 6) && c.sync[0] == 8, "LITERAL- 4097 sync");
        imapk_cmd_free(&c);
    }
    imapk_cmd_init(&c, NULL);
    FK_CHECK(imapk_cmd_begin(&c, "A+1", "X") == IMAPK_EBAD, "tag with +");
    imapk_cmd_reset(&c);
    FK_CHECK(imapk_cmd_begin(&c, "A1", "X\r\nY") == IMAPK_EBAD, "verb with CRLF");
    imapk_cmd_reset(&c);
    FK_CHECK(imapk_cmd_begin(&c, "A1", "UID FETCH") == IMAPK_OK, "two-word verb");
    imapk_cmd_reset(&c);
    FK_CHECK(imapk_cmd_date(&c, 2024, 2, 29) == IMAPK_OK && c.b.n == 11 && !memcmp(c.b.p, "29-Feb-2024", 11), "date");
    imapk_cmd_reset(&c);
    FK_CHECK(imapk_cmd_date(&c, 2023, 2, 29) == IMAPK_EBAD, "date 29-Feb-2023");
    imapk_cmd_reset(&c);
    FK_CHECK(imapk_datetime_parse("17-Jul-1996 02:44:25 -0700", 26, &u, &z) == IMAPK_OK && u == 837596665 && z == -420, "datetime parse");
    FK_CHECK(imapk_cmd_datetime(&c, u, z) == IMAPK_OK && c.b.n == 28 && !memcmp(c.b.p, "\"17-Jul-1996 02:44:25 -0700\"", 28), "datetime format");
    imapk_cmd_reset(&c);
    FK_CHECK(imapk_cmd_datetime(&c, 0, 0) == IMAPK_OK && !memcmp(c.b.p, "\"01-Jan-1970 00:00:00 +0000\"", 28), "datetime epoch");
    FK_CHECK(imapk_datetime_parse(" 1-Jan-1970 00:00:00 +0000", 26, &u, &z) == IMAPK_OK && u == 0, "datetime SP day");
    FK_CHECK(imapk_tag(tag, sizeof tag, 7) == 5 && !strcmp(tag, "A0007") && imapk_tag(tag, 3, 7) == IMAPK_EBAD, "tag");
    imapk_cmd_free(&c);
}

static void test_oom(void)
{
    imapk_cfg_t cfg;
    long f;
    int saw_nomem = 0, saw_ok = 0;
    imapk_buf_t all;
    size_t k;
    imapk_buf_init(&all, NULL);
    for (k = 0; k < 12; k++)
        imapk_buf_put(&all, vecs[57 + k % 8].w, strlen(vecs[57 + k % 8].w));
    imapk_cfg_default(&cfg);
    cfg.realloc_fn = t_realloc;
    for (f = 1; f < 400 && !saw_ok; f++) {
        imapk_parser_t p;
        imapk_cmd_t c;
        imapk_buf_t o;
        size_t at = 0, u;
        int rc = IMAPK_OK, rc2, rc3;
        live = 0;
        nalloc = 0;
        fail_at = f;
        imapk_parser_init(&p, &cfg);
        while (at < all.n) {
            size_t ch = all.n - at > 5 ? 5 : all.n - at;
            rc = imapk_feed(&p, (const uint8_t*)all.p + at, ch, &u);
            at += u;
            if (rc < 0)
                break;
        }
        imapk_parser_free(&p);
        imapk_cmd_init(&c, &cfg);
        imapk_cmd_begin(&c, "A1", "APPEND");
        imapk_cmd_sp(&c);
        imapk_cmd_mailbox(&c, "\xe5\x8f\xb0\xe5\x8c\x97", 6);
        imapk_cmd_sp(&c);
        rc2 = imapk_cmd_literal(&c, "a\r\nb", 4, 0);
        imapk_cmd_free(&c);
        imapk_buf_init(&o, &cfg);
        rc3 = imapk_mutf7_decode(&o, "~peter/mail/&U,BTFw-/&ZeVnLIqe-", 31);
        imapk_buf_free(&o);
        FK_CHECK((rc == IMAPK_ENOMEM || rc >= 0) && (rc2 == IMAPK_ENOMEM || rc2 == IMAPK_OK) && (rc3 == IMAPK_ENOMEM || rc3 == IMAPK_OK),
            "[oom] fail_at %ld rc %d %d %d", f, rc, rc2, rc3);
        FK_CHECK(live == 0, "[oom] fail_at %ld leaked %ld", f, live);
        saw_nomem |= rc == IMAPK_ENOMEM;
        saw_ok = nalloc < f;
    }
    fail_at = 0;
    FK_CHECK(saw_nomem && saw_ok, "[oom] sweep did not reach both outcomes (%ld steps)", f);
    imapk_buf_free(&all);
}

typedef struct {
    imapk_buf_t wire, model;
} gen_t;

static void gen_item(fk_rng_t* r, gen_t* g, int depth)
{
    char h[64];
    uint32_t pick = fk_below(r, depth < 4 ? 7 : 5), k, n;
    static const char atomc[] = "abcXYZ019.-_+:,=&!#$'/;<>?@^`|~[";
    switch (pick) {
    case 0:
        n = 1 + fk_below(r, 6);
        imapk_buf_put(&g->model, "A:", 2);
        for (k = 0; k < n; k++) {
            char c = atomc[fk_below(r, sizeof atomc - 1)];
            if (k == 0 && ((c >= '0' && c <= '9') || c == '~'))
                c = 'q';
            if (c == '[')
                c = 'r';
            imapk_buf_put(&g->wire, &c, 1);
            imapk_buf_put(&g->model, &c, 1);
        }
        break;
    case 1:
        snprintf(h, sizeof h, "%u", fk_below(r, 1000000) + 1);
        imapk_buf_put(&g->wire, h, strlen(h));
        imapk_buf_put(&g->model, "N:", 2);
        imapk_buf_put(&g->model, h, strlen(h));
        break;
    case 2:
        n = fk_below(r, 8);
        imapk_buf_put(&g->wire, "\"", 1);
        imapk_buf_put(&g->model, "Q:", 2);
        for (k = 0; k < n; k++) {
            uint32_t t = fk_below(r, 6);
            const char* s = t == 0 ? "\\\"" : t == 1 ? "\\\\" : t == 2 ? "\xc3\xa4" : t == 3 ? " " : "z";
            imapk_buf_put(&g->wire, s, strlen(s));
            imapk_buf_put(&g->model, s[0] == '\\' ? s + 1 : s, s[0] == '\\' ? 1 : strlen(s));
        }
        imapk_buf_put(&g->wire, "\"", 1);
        break;
    case 3: {
        uint8_t b[40];
        n = fk_below(r, 40);
        fk_bytes(r, b, n);
        for (k = 0; k < n; k++)
            if (!b[k])
                b[k] = 1;
        snprintf(h, sizeof h, "{%u}\r\n", n);
        imapk_buf_put(&g->wire, h, strlen(h));
        imapk_buf_put(&g->wire, b, n);
        imapk_buf_put(&g->model, "L:", 2);
        imapk_buf_put(&g->model, b, n);
        break;
    }
    case 4:
        imapk_buf_put(&g->wire, fk_chance(r, 50) ? "NIL" : "\\Seen", fk_chance(r, 50) ? 0 : 0);
        imapk_buf_put(&g->wire, "\\Seen", 5);
        imapk_buf_put(&g->model, "F:\\Seen", 7);
        break;
    default:
        n = fk_below(r, 4);
        imapk_buf_put(&g->wire, "(", 1);
        snprintf(h, sizeof h, "(%u", n);
        imapk_buf_put(&g->model, h, strlen(h));
        for (k = 0; k < n; k++) {
            if (k)
                imapk_buf_put(&g->wire, " ", 1);
            imapk_buf_put(&g->model, ",", 1);
            gen_item(r, g, depth + 1);
        }
        imapk_buf_put(&g->wire, ")", 1);
        imapk_buf_put(&g->model, ")", 1);
        break;
    }
}

static void model_of(const imapk_resp_t* r, uint32_t i, imapk_buf_t* o, imapk_buf_t* tmp)
{
    const imapk_node_t* d = &r->nodes[i];
    char h[32];
    uint32_t k, j;
    switch (d->type) {
    case IMAPK_T_LIST:
        snprintf(h, sizeof h, "(%u", d->nkids);
        imapk_buf_put(o, h, strlen(h));
        for (k = 0, j = i + 1; k < d->nkids; k++, j = r->nodes[j].end) {
            imapk_buf_put(o, ",", 1);
            model_of(r, j, o, tmp);
        }
        imapk_buf_put(o, ")", 1);
        return;
    case IMAPK_T_ATOM:
        imapk_buf_put(o, "A:", 2);
        break;
    case IMAPK_T_NUM:
        imapk_buf_put(o, "N:", 2);
        break;
    case IMAPK_T_QSTR:
        imapk_buf_put(o, "Q:", 2);
        break;
    case IMAPK_T_LIT:
        imapk_buf_put(o, "L:", 2);
        break;
    case IMAPK_T_FLAG:
        imapk_buf_put(o, "F:", 2);
        break;
    default:
        imapk_buf_put(o, "?:", 2);
        break;
    }
    tmp->n = 0;
    imapk_str(r, i, tmp);
    imapk_buf_put(o, tmp->p, tmp->n);
}

static void test_gen(void)
{
    fk_rng_t r = fk_stream("gen");
    unsigned long it, iters = fk_iters(3000);
    for (it = 0; it < iters; it++) {
        gen_t g;
        imapk_buf_t m, tmp;
        imapk_parser_t p;
        uint32_t k, j, n = 1 + fk_below(&r, 5);
        size_t at = 0, u;
        int rc = IMAPK_NEED;
        uint8_t* w;
        imapk_buf_init(&g.wire, NULL);
        imapk_buf_init(&g.model, NULL);
        imapk_buf_init(&m, NULL);
        imapk_buf_init(&tmp, NULL);
        imapk_buf_put(&g.wire, "* XGEN", 6);
        for (k = 0; k < n; k++) {
            imapk_buf_put(&g.wire, " ", 1);
            imapk_buf_put(&g.model, ",", 1);
            gen_item(&r, &g, 0);
        }
        imapk_buf_put(&g.wire, "\r\n", 2);
        w = dup_exact(g.wire.p, g.wire.n);
        imapk_parser_init(&p, NULL);
        while (at < g.wire.n) {
            rc = imapk_feed(&p, w + at, fk_split(&r, g.wire.n - at), &u);
            at += u;
            if (rc != IMAPK_NEED)
                break;
        }
        FK_CHECK(rc == IMAPK_OK && at == g.wire.n, "[gen] rc %d on %.*s", rc, (int)g.wire.n, g.wire.p);
        if (rc == IMAPK_OK) {
            for (k = 0, j = p.resp.first; k < p.resp.nitems; k++, j = p.resp.nodes[j].end) {
                imapk_buf_put(&m, ",", 1);
                model_of(&p.resp, j, &m, &tmp);
            }
            FK_CHECK(m.n == g.model.n && !memcmp(m.p, g.model.p, m.n), "[gen] tree differs from the model: %.*s", (int)g.wire.n, g.wire.p);
        }
        imapk_parser_free(&p);
        free(w);
        imapk_buf_free(&g.wire);
        imapk_buf_free(&g.model);
        imapk_buf_free(&m);
        imapk_buf_free(&tmp);
    }
}

static void test_fuzz_entry(void)
{
    fk_rng_t r = fk_stream("fuzz");
    unsigned long it, iters = fk_iters(6000);
#define SEED(x) { x, sizeof(x) - 1 }
    static const struct {
        const char* s;
        size_t n;
    } seeds[] = { SEED("\x00\x05* 1 FETCH (UID 4 BODY[1.TEXT]<5> {3}\r\nabc)\r\na OK [UIDNEXT 9] x\r\n+ go {3}\r\n"),
        SEED("\x01\x03* LIST () \"/\" {3}\r\nfoo\r\n* X ~{2}\r\n\x00\x01\r\n"), SEED("\x04\x00~peter/mail/&U,BTFw-/&ZeVnLIqe-&-"),
        SEED("\x05\x00" "1:3,5,7:*,9"), SEED("\x0d\x00" "2:*"), SEED("\x06\x00" "a b\r\nc\"\\"), SEED("\x0e\x00INBOX/\xc3\xa4"),
        SEED("\x07\x00" "17-Jul-1996 02:44:25 -0700"), SEED("\x02\x07* X (((a)))\r\n* X {9}\r\n"), SEED("\x26\x00\\Seen"),
        SEED("\x00\x00* 3 FETCH (BODYSTRUCTURE ((\"TEXT\" \"PLAIN\" NIL NIL NIL \"7BIT\" 10 1)(\"IMAGE\" \"PNG\" NIL NIL NIL \"BASE64\" 4) \"MIXED\" NIL NIL NIL NIL))\r\n") };
    uint8_t buf[600];
    for (it = 0; it < iters; it++) {
        size_t si = fk_below(&r, sizeof seeds / sizeof seeds[0]), n = seeds[si].n, m;
        m = n;
        memcpy(buf, seeds[si].s, n);
        if (fk_chance(&r, 70))
            fk_mutate(&r, buf, m, 1 + fk_below(&r, 4));
        if (fk_chance(&r, 20) && m + 20 < sizeof buf) {
            memmove(buf + m, buf + 2, m - 2 < 20 ? m - 2 : 20);
            m += m - 2 < 20 ? m - 2 : 20;
        }
        if (fk_chance(&r, 15))
            buf[0] = (uint8_t)fk_next(&r);
        {
            uint8_t* x = dup_exact((const char*)buf, m);
            LLVMFuzzerTestOneInput(x, m);
            free(x);
        }
    }
}

static void test_section(void)
{
    static const struct {
        const char* spec;
        int origin, count, bin, want;
    } v[] = {
        { "1", 0, 5, 0, 0 }, { "1", 0, 5, 0, 0 }, { "1", 5, 3, 0, 0 }, { "1", 0, 9, 0, 1 }, { "1", 0, 5, 1, 1 },
        { "header", -1, -1, 0, 0 }, { "HEADER", -1, -1, 0, 0 }, { "HeAdEr", 0, 1, 0, 0 }, { "HEADER", 0, 2, 0, 1 },
        { "", -1, -1, 0, 0 }, { "", -1, -1, 1, 1 }, { "1.", -1, -1, 0, 0 }, { "1", -1, -1, 0, 0 },
    };
    imapk_cfg_t cfg;
    imapk_buf_t seen;
    size_t i;
    long f;
    int saw_nomem = 0, saw_ok = 0;
    imapk_buf_init(&seen, NULL);
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        size_t keep = seen.n;
        int got = imapk_section_take(&seen, v[i].spec, strlen(v[i].spec), v[i].origin, v[i].count, v[i].bin);
        FK_CHECK(got == v[i].want, "[section] row %zu got %d want %d", i, got, v[i].want);
        if (got)
            seen.n = keep;
    }
    FK_CHECK(imapk_section_take(&seen, "a\0b", 3, -1, -1, 0) == IMAPK_EBAD, "[section] NUL");
    imapk_buf_free(&seen);
    imapk_cfg_default(&cfg);
    cfg.realloc_fn = t_realloc;
    for (f = 1; f < 40 && !saw_ok; f++) {
        int rc = 0;
        live = 0;
        nalloc = 0;
        fail_at = f;
        imapk_buf_init(&seen, &cfg);
        for (i = 0; i < 64 && rc >= 0; i++)
            rc = imapk_section_take(&seen, "HEADER.FIELDS (SUBJECT FROM)", 28, (int)i, 7, 0);
        imapk_buf_free(&seen);
        FK_CHECK(rc == 0 || rc == IMAPK_ENOMEM, "[section] fail_at %ld rc %d", f, rc);
        FK_CHECK(live == 0, "[section] fail_at %ld leaked %ld", f, live);
        saw_nomem |= rc == IMAPK_ENOMEM;
        saw_ok = nalloc < f;
    }
    fail_at = 0;
    FK_CHECK(saw_nomem && saw_ok, "[section] sweep did not reach both outcomes");
}

int main(void)
{
    fk_init("test_imapk");
    if (fk_only("section"))
        test_section();
    if (fk_only("vectors"))
        test_vectors();
    if (fk_only("details"))
        test_details();
    if (fk_only("bad"))
        test_bad();
    if (fk_only("limits"))
        test_limits();
    if (fk_only("utf7"))
        test_utf7();
    if (fk_only("seq"))
        test_seq();
    if (fk_only("build"))
        test_build();
    if (fk_only("oom"))
        test_oom();
    if (fk_only("gen"))
        test_gen();
    if (fk_only("fuzz"))
        test_fuzz_entry();
    return fk_done("test_imapk");
}
