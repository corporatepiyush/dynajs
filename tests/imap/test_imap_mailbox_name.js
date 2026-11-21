// covers: contract dyna:imap.encodeMailboxName dyna:imap.decodeMailboxName -- inverse codecs, checked together as a round trip
// test_imap_mailbox_name.js -- RFC 9051 5.1.3 modified UTF-7 (RFC 3501 5.1.3 example "~peter/mail/&U,BTFw-/&ZeVnLIqe-"),
// canonical-only decode (direct-encodable chars inside &..-, zero-length shifts, padding bits, unterminated shifts and
// a shift directly following another are rejected), UTF-8 mode, NUL and lone surrogates, and a round trip over
// random BMP + astral strings against a JS reference encoder.
import { suite } from "../lib/kit.js";
import { encodeMailboxName as enc, decodeMailboxName as dec } from "dyna:imap";

const t = suite("test_imap_mailbox_name");

function refEncode(s) {
    let out = "", i = 0;
    const B = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+,";
    while (i < s.length) {
        const c = s.charCodeAt(i);
        if (c >= 0x20 && c <= 0x7e) { out += c === 0x26 ? "&-" : s[i]; i++; continue; }
        const u = [];
        while (i < s.length && !(s.charCodeAt(i) >= 0x20 && s.charCodeAt(i) <= 0x7e)) { const x = s.charCodeAt(i++); u.push(x >> 8, x & 255); }
        let bits = 0, n = 0, b = "&";
        for (const by of u) { bits = (bits << 8) | by; n += 8; while (n >= 6) { n -= 6; b += B[(bits >> n) & 63]; } }
        if (n) b += B[(bits << (6 - n)) & 63];
        out += b + "-";
    }
    return out;
}

t.test("RFC examples and ampersand", (a) => {
    a.eq(enc("~peter/mail/台北/日本語"), "~peter/mail/&U,BTFw-/&ZeVnLIqe-");
    a.eq(dec("~peter/mail/&U,BTFw-/&ZeVnLIqe-"), "~peter/mail/台北/日本語");
    a.eq(enc("a&b"), "a&-b");
    a.eq(dec("a&-b"), "a&b");
    a.eq(enc(""), "");
    a.eq(dec(""), "");
    a.eq(enc("😀"), "&2D3eAA-", "astral as a surrogate pair");
    a.eq(dec("&2D3eAA-"), "😀");
});

t.test("canonical-only decode", (a) => {
    for (const bad of ["&AGE-", "&-&-x&", "&", "&ZeVnLIqe", "&U,BTFw-&ZeVnLIqe-", "&2D0-", "&3gA-", "&AAA-", "é", "a\x7f", "&ZeV!LIqe-", "&-a\0"])
        a.throws(() => dec(bad), TypeError, JSON.stringify(bad));
    a.eq(dec("&-&-"), "&&");
});

t.test("UTF-8 mode, NUL, lone surrogates, non-strings", (a) => {
    a.eq(enc("日本", true), "日本");
    a.eq(dec("日本", true), "日本");
    a.eq(dec("&ZeVnLIqe-", true), "&ZeVnLIqe-", "no mUTF-7 decoding in UTF-8 mode");
    a.throws(() => enc("a\0b"), TypeError);
    a.throws(() => enc("a\ud800"), TypeError);
    a.throws(() => dec("a\0b"), TypeError);
    a.throws(() => enc(5), TypeError);
    a.throws(() => dec({ toString() { return "x"; } }), TypeError);
});

t.test("round trip vs the reference encoder (2000 random names)", (a) => {
    let seed = 12345, bad = 0;
    const rnd = (n) => { seed = (seed * 1103515245 + 12345) >>> 0; return seed % n; };
    for (let k = 0; k < 2000; k++) {
        let s = "";
        const len = rnd(12);
        for (let i = 0; i < len; i++) {
            const r = rnd(4);
            if (r === 0) s += String.fromCharCode(0x20 + rnd(95));
            else if (r === 1) s += "&";
            else if (r === 2) { let c = 0x80 + rnd(0xd7ff - 0x80); s += String.fromCharCode(c); }
            else s += String.fromCodePoint(0x10000 + rnd(0xfffff));
        }
        const e = enc(s);
        if (e !== refEncode(s) || dec(e) !== s) { if (bad++ < 3) a.ok(false, JSON.stringify(s) + " -> " + e + " ref " + refEncode(s)); }
    }
    a.eq(bad, 0);
});

await t.run();
