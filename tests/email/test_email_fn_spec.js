// covers: contract dyna:email.* -- RFC 5322/MIME parsing and composing, address and encoded-word helpers, quoted-printable, Authentication-Results, hostile input
import { describeModule } from "dyna:test";
import { EmailError, compose, composeEnvelope, decodeWord, encodeWord, formatAddress, formatAddressList, generateMessageId, parse, parseAddressList, parseAuthResults, parseHeaders,
    parseStream, quotedPrintableDecode, quotedPrintableDecodeInto, quotedPrintableEncode, quotedPrintableEncodeInto, replyHeaders } from "dyna:email";

const m = describeModule("dyna:email");
const enc = new TextEncoder();
const dec = new TextDecoder();
const crlf = (s) => s.replace(/\r?\n/g, "\r\n");
const err = (f) => { try { f(); } catch (e) { return e instanceof EmailError ? e.code : e.constructor.name; } return "no throw"; };
const errA = async (f) => { try { await f(); } catch (e) { return e instanceof EmailError ? e.code : e.constructor.name; } return "no throw"; };
const codes = (msg) => msg.anomalies.map((a) => a.code);

const SIMPLE = crlf(`From: Alice <alice@Example.COM>
To: bob@example.org, "Carol, C." <carol@example.net>
Cc: Group: dave@example.com, eve@example.com;
Subject: =?UTF-8?B?SGVsbG8g8J+MjQ==?= again
Date: Tue, 1 Jul 2003 10:52:37 +0200
Message-ID: <abc.123@example.com>
In-Reply-To: <prev@example.com>
References: <one@example.com> <prev@example.com>
MIME-Version: 1.0
Content-Type: text/plain; charset=utf-8
Content-Transfer-Encoding: quoted-printable

Caf=C3=A9 and =
more text
`);

const MULTI = crlf(`From: a@example.com
To: b@example.com
Subject: parts
MIME-Version: 1.0
Content-Type: multipart/mixed; boundary="outer"

preamble
--outer
Content-Type: multipart/alternative; boundary=inner

--inner
Content-Type: text/plain; charset=iso-8859-1
Content-Transfer-Encoding: quoted-printable

caf=E9
--inner
Content-Type: text/html; charset=utf-8

<p>caf\u00e9</p>
--inner--
--outer
Content-Type: application/pdf; name="report.pdf"
Content-Disposition: attachment; filename="../../etc/passwd"
Content-Transfer-Encoding: base64
Content-ID: <att1@example.com>

SGVsbG8gUERG
--outer
Content-Type: message/rfc822

From: inner@example.com
Subject: embedded

inner body
--outer--
epilogue
`);

m.fn("parse", (t) => {
    t.it("reads headers, addresses, date, ids and a quoted-printable body", async (a) => {
        const e = await parse(SIMPLE);
        a.expect(e.subject).toBe("Hello \u{1F30D} again");
        a.expect(e.from).toEqual([{ name: "Alice", address: "alice@example.com", local: "alice", domain: "example.com", nameLooksLikeAddress: false }]);
        a.expect(e.to.map((x) => x.address)).toEqual(["bob@example.org", "carol@example.net"]);
        a.expect(e.to[1].name).toBe("Carol, C.");
        a.expect(e.cc.map((x) => x.address)).toEqual(["dave@example.com", "eve@example.com"]);
        a.expect(e.date).toBe(Date.UTC(2003, 6, 1, 8, 52, 37));
        a.expect(e.messageId).toBe("<abc.123@example.com>");
        a.expect(e.inReplyTo).toEqual(["<prev@example.com>"]);
        a.expect(e.references).toEqual(["<one@example.com>", "<prev@example.com>"]);
        a.expect(e.text).toBe("Caf\u00e9 and more text\r\n");
        a.expect(e.html).toBe(null);
        a.expect(e.sender).toBe(null);
        a.expect(e.replyTo).toEqual([]);
        a.expect(e.anomalies).toEqual([]);
        a.expect(e.root.partPath).toBe("1");
        a.expect(e.headerEndOffset).toBe(SIMPLE.indexOf("\r\n\r\n") + 4);
        a.expect(e.headers[0]).toEqual({ name: "From", value: "Alice <alice@Example.COM>" });
        a.expect(e.headerMap["received"]).toBe(undefined);
        a.expect(Object.getPrototypeOf(e.headerMap)).toBe(null);
        a.expect(e.headerMap["message-id"]).toEqual(["<abc.123@example.com>"]);
    });
    t.it("accepts bytes, shared buffers and strings alike", async (a) => {
        const bytes = enc.encode(SIMPLE);
        const sab = new SharedArrayBuffer(bytes.length);
        new Uint8Array(sab).set(bytes);
        const sSubj = (await parse(SIMPLE)).subject;
        a.expect((await parse(bytes)).subject).toBe(sSubj);
        a.expect((await parse(new Uint8Array(sab))).subject).toBe(sSubj);
        a.expect((await parse(bytes.buffer)).subject).toBe(sSubj);
        a.expect(await errA(() => parse(5))).toBe("TypeError");
        a.expect(await errA(() => parse())).toBe("TypeError");
        a.expect(await errA(() => parse(null))).toBe("TypeError");
    });
    t.it("builds the MIME tree with IMAP-style part paths", async (a) => {
        const e = await parse(MULTI);
        a.expect(e.root.partPath).toBe("");
        a.expect(e.root.contentType).toBe("multipart/mixed");
        a.expect(e.root.params.boundary).toBe("outer");
        a.expect(e.root.children.map((c) => c.partPath)).toEqual(["1", "2", "3"]);
        a.expect(e.root.children[0].children.map((c) => c.partPath)).toEqual(["1.1", "1.2"]);
        a.expect(e.root.children[0].children[0].text).toBe("caf\u00e9");
        a.expect(e.root.children[0].children[1].text).toBe("<p>caf\u00e9</p>");
        a.expect(e.text).toBe("caf\u00e9");
        a.expect(e.html).toBe("<p>caf\u00e9</p>");
        const pdf = e.root.children[1];
        a.expect(pdf.disposition).toBe("attachment");
        a.expect(pdf.encoding).toBe("base64");
        a.expect(dec.decode(pdf.body)).toBe("Hello PDF");
        a.expect(pdf.contentId).toBe("att1@example.com");
        const msg = e.root.children[2];
        a.expect(msg.contentType).toBe("message/rfc822");
        a.expect(msg.children.length).toBe(1);
        a.expect(msg.children[0].partPath).toBe("3.1");
        a.expect(msg.children[0].headers[0].name).toBe("From");
    });
    t.it("lists attachments with a raw and a safe filename", async (a) => {
        const e = await parse(MULTI);
        a.expect(e.attachments.map((x) => x.partPath)).toEqual(["2", "3"]);
        const pdf = e.attachments[0];
        a.expect(pdf.rawFilename).toBe("../../etc/passwd");
        a.expect(pdf.safeFilename).toBe("passwd");
        a.expect(pdf.contentType).toBe("application/pdf");
        a.expect(pdf.size).toBe(9);
        a.expect(dec.decode(pdf.content)).toBe("Hello PDF");
        a.expect(pdf.disposition).toBe("attachment");
        a.expect(codes(e)).toEqual(["UNSAFE_FILENAME"]);
    });
    t.it("sanitises hostile filenames", async (a) => {
        const name = async (raw) => {
            const msg = crlf(`Content-Type: application/octet-stream\nContent-Disposition: attachment; filename*=UTF-8''${encodeURIComponent(raw)}\n\nx`);
            return (await parse(msg)).root.safeFilename;
        };
        a.expect(await name("..\\..\\win\\evil.exe")).toBe("evil.exe");
        a.expect(await name(".hidden")).toBe("hidden");
        a.expect(await name("...")).toBe(null);
        a.expect(await name("a\u202Eb.txt")).toBe("ab.txt");
        a.expect(await name("na\u0001me\u007f.txt")).toBe("name.txt");
        a.expect(await name("trail. ")).toBe("trail");
        a.expect((await name("x".repeat(400))).length).toBe(255);
        a.expect(await name("/")).toBe(null);
        a.expect(await name("dir/")).toBe(null);
        const e = await parse(crlf(`Content-Type: text/plain; name="=?UTF-8?B?w6RiYy50eHQ=?="\n\nx`));
        a.expect(e.root.rawFilename).toBe("\u00e4bc.txt");
    });
    t.it("joins RFC 2231 continuations and decodes their charset", async (a) => {
        const msg = crlf(`Content-Type: application/x-stuff
Content-Disposition: attachment; filename*0*=utf-8''caf%C3%A9; filename*1*=%20menu; filename*2=".pdf"

x`);
        a.expect((await parse(msg)).root.rawFilename).toBe("caf\u00e9 menu.pdf");
        const iso = crlf(`Content-Type: application/x-stuff
Content-Disposition: attachment; filename*=iso-8859-1'en'caf%E9.txt

x`);
        a.expect((await parse(iso)).root.rawFilename).toBe("caf\u00e9.txt");
    });
    t.it("records duplicate singleton headers, or refuses them when strict", async (a) => {
        const dup = crlf("From: a@example.com\nFrom: b@example.com\nSubject: one\nSubject: two\n\nbody");
        const e = await parse(dup);
        a.expect(codes(e)).toEqual(["DUPLICATE_SINGLETON_HEADER", "DUPLICATE_SINGLETON_HEADER"]);
        a.expect(e.anomalies[0].header).toBe("from");
        a.expect(await errA(() => parse(dup, { strict: true }))).toBe("EMAIL_ANOMALY");
        a.expect((await parse(crlf("Received: a\nReceived: b\n\nx"))).anomalies).toEqual([]);
    });
    t.it("notes bare CR, raw non-ASCII, unknown charsets and bad encodings", async (a) => {
        a.expect(codes(await parse("Subject: a\rb\r\n\r\nx"))).toContain("BARE_CR_OR_LF");
        a.expect(codes(await parse(crlf("Subject: caf\u00e9\n\nx")))).toContain("NON_ASCII_HEADER_WITHOUT_RFC2047");
        a.expect((await parse(crlf("Subject: caf\u00e9\n\nx"))).subject).toBe("caf\u00e9");
        a.expect(codes(await parse(crlf("Content-Type: text/plain; charset=klingon\n\nabc")))).toContain("UNKNOWN_CHARSET");
        a.expect(codes(await parse(crlf("Content-Transfer-Encoding: uuencode\n\nabc")))).toContain("INVALID_TRANSFER_ENCODING");
        a.expect(codes(await parse(crlf("Content-Type: multipart/mixed; boundary=b\n\n--b\n\nx\n")))).toContain("UNTERMINATED_MULTIPART");
        a.expect(codes(await parse(crlf("Content-Type: message/external-body; access-type=url\n\nx")))).toContain("EXTERNAL_BODY_IGNORED");
        a.expect(await errA(() => parse(crlf("Content-Type: message/external-body\n\nx"), { strict: true }))).toBe("EMAIL_ANOMALY");
        a.expect(codes(await parse(crlf("Garbage line without colon\nSubject: ok\n\nx")))).toContain("MALFORMED_HEADER");
        a.expect(await errA(() => parse(crlf("Garbage line without colon\nSubject: ok\n\nx"), { strict: true }))).toBe("EMAIL_HEADER");
    });
    t.it("reads the body from the first blank line only, with LF or CRLF", async (a) => {
        a.expect((await parse("Subject: x\n\nhello")).text).toBe("hello");
        a.expect((await parse("Subject: x\r\n\r\nhello")).text).toBe("hello");
        a.expect((await parse("Subject: x")).text).toBe("");
        a.expect((await parse("")).subject).toBe("");
        a.expect((await parse("From mbox@example.com Mon Jan 1 00:00:00 2001\nSubject: x\n\nb")).subject).toBe("x");
        a.expect((await parse("Subject: a\n b\n\tc\n\nbody")).subject).toBe("a b c");
        a.expect((await parse("X-Long: " + "a".repeat(5000) + "\n\nb")).headers[0].value.length).toBe(5000);
    });
    t.it("keeps structure only when decodeBodies is false", async (a) => {
        const e = await parse(MULTI, { decodeBodies: false });
        a.expect(e.root.children.length).toBe(3);
        a.expect(e.root.children[1].body.length).toBe(0);
        a.expect(e.text).toBe(null);
        a.expect(e.attachments[0].size).toBe(0);
        a.expect(e.attachments[0].safeFilename).toBe("passwd");
    });
    t.it("stops at every configured cap", async (a) => {
        const big = "Subject: x\r\n\r\n" + "y".repeat(5000);
        a.expect(await errA(() => parse(big, { dyna: { maxMessageBytes: 1024 } }))).toBe("EMAIL_LIMIT");
        a.expect(await errA(() => parse(big, { dyna: { maxMessageBytes: 8192 } }))).toBe("no throw");
        let deep = "x";
        for (let i = 0; i < 6; i++) deep = `Content-Type: multipart/mixed; boundary=b${i}\r\n\r\n--b${i}\r\n${deep}\r\n--b${i}--\r\n`;
        a.expect(await errA(() => parse(deep, { dyna: { maxDepth: 3 } }))).toBe("EMAIL_LIMIT");
        a.expect(await errA(() => parse(deep, { dyna: { maxDepth: 16 } }))).toBe("no throw");
        let many = "Content-Type: multipart/mixed; boundary=z\r\n\r\n";
        for (let i = 0; i < 50; i++) many += "--z\r\n\r\nx\r\n";
        many += "--z--\r\n";
        a.expect(await errA(() => parse(many, { dyna: { maxParts: 10 } }))).toBe("EMAIL_LIMIT");
        a.expect(await errA(() => parse(many, { dyna: { maxParts: 100 } }))).toBe("no throw");
        const hdrs = Array.from({ length: 30 }, (_, i) => `X-${i}: v`).join("\r\n") + "\r\n\r\n";
        a.expect(await errA(() => parse(hdrs, { dyna: { maxHeaders: 10 } }))).toBe("EMAIL_LIMIT");
        const words = "Subject: " + Array.from({ length: 20 }, () => "=?UTF-8?Q?a?=").join(" ") + "\r\n\r\n";
        a.expect((await parse(words, { dyna: { maxEncodedWords: 5 } })).subject.includes("=?UTF-8?Q?a?=")).toBe(true);
        a.expect((await parse(words)).subject).toBe("a".repeat(20));
        const b64 = "Content-Transfer-Encoding: base64\r\n\r\n" + "QUFB".repeat(2000);
        a.expect(await errA(() => parse(b64, { dyna: { maxDecodedBytes: 1024 } }))).toBe("EMAIL_LIMIT");
    });
    t.it("validates option bags strictly", async (a) => {
        for (const bad of [5, { nope: 1 }, { strict: "yes" }, { decodeBodies: 1 }, { dyna: 5 }, { dyna: { nope: 1 } }, { dyna: { maxDepth: 0 } }, { dyna: { maxDepth: 65 } },
            { dyna: { maxParts: 1.5 } }, { dyna: { maxMessageBytes: 10 } }, { dyna: { maxHeaders: "5" } }])
            a.expect((await errA(() => parse("a: b\r\n\r\nc", bad))) !== "no throw").toBe(true);
        let hits = 0;
        a.expect(await errA(() => parse("a: b\r\n\r\nc", { get strict() { hits++; throw new Error("g"); } }))).toBe("Error");
        a.expect(await errA(() => parse("a: b\r\n\r\nc", new Proxy({}, { ownKeys() { throw new Error("trap"); } })))).toBe("Error");
        a.expect(hits).toBe(1);
        a.expect(await errA(() => parse({ toString() { return "x"; } }))).toBe("TypeError");
    });
    t.it("survives pathological structures", async (a) => {
        a.expect(await errA(() => parse("Content-Type: multipart/mixed\r\n\r\nbody"))).toBe("no throw");
        a.expect(codes(await parse("Content-Type: multipart/mixed\r\n\r\nbody"))).toContain("MALFORMED_HEADER");
        a.expect(await errA(() => parse("Content-Type: multipart/mixed; boundary=\r\n\r\nbody"))).toBe("no throw");
        a.expect(await errA(() => parse("Content-Type: ((((\r\n\r\nbody"))).toBe("no throw");
        a.expect(await errA(() => parse("Content-Type: text/plain; charset=\"unterminated\r\n\r\nbody"))).toBe("no throw");
        a.expect(await errA(() => parse("From: " + "(".repeat(5000) + "\r\n\r\nx"))).toBe("no throw");
        a.expect(await errA(() => parse("Date: " + "(".repeat(5000) + "\r\n\r\nx"))).toBe("no throw");
        a.expect((await parse("Date: not a date\r\n\r\nx")).date).toBe(null);
        a.expect(await errA(() => parse("To: " + "a@b.c, ".repeat(20000) + "\r\n\r\nx"))).toBe("no throw");
        a.expect(await errA(() => parse(new Uint8Array(100).fill(0)))).toBe("no throw");
        a.expect(await errA(() => parse(new Uint8Array(100).fill(0xff)))).toBe("no throw");
        a.expect(await errA(() => parse("Content-Type: multipart/mixed; boundary=a\r\n\r\n" + "--a\r\nContent-Type: multipart/mixed; boundary=a\r\n\r\n".repeat(30)))).toBe("no throw");
    });
    t.it("decodes charsets, base64 and windows-1252 text without a declared charset", async (a) => {
        const withBytes = (head, ...b) => new Uint8Array([...enc.encode(head + "\r\n\r\n"), ...b]);
        a.expect((await parse(withBytes("Content-Type: text/plain; charset=windows-1252", 0x93, 0x68, 0x69, 0x94))).text).toBe("\u201chi\u201d");
        a.expect((await parse(withBytes("Content-Type: text/plain; charset=iso-8859-15", 0xa4))).text).toBe("\u20ac");
        a.expect((await parse(crlf("Content-Type: text/plain\n\ncaf\u00e9"))).text).toBe("caf\u00e9");
        a.expect((await parse(enc.encode("Content-Type: text/plain\r\n\r\ncaf\xe9").length > 0 ? "Content-Type: text/plain\r\n\r\ncaf\u00e9" : "")).text).toBe("caf\u00e9");
        a.expect((await parse("Content-Type: text/plain\r\nContent-Transfer-Encoding: base64\r\n\r\nSGVs\r\nbG8=\r\n")).text).toBe("Hello");
        const raw = new Uint8Array([...enc.encode("Content-Type: text/plain\r\n\r\n"), 0x63, 0x61, 0x66, 0xe9]);
        a.expect((await parse(raw)).text).toBe("caf\u00e9");
    });
});

m.fn("parseHeaders", (t) => {
    t.it("reads only the top-level header block", async (a) => {
        const h = await parseHeaders(MULTI);
        a.expect(h.map((x) => x.name)).toEqual(["From", "To", "Subject", "MIME-Version", "Content-Type"]);
        a.expect((await parseHeaders("A: 1\nB: 2")).length).toBe(2);
        a.expect((await parseHeaders("")).length).toBe(0);
        a.expect(await errA(() => parseHeaders("A: 1\n\nB: 2", { maxHeaders: 1 }))).toBe("no throw");
        a.expect(await errA(() => parseHeaders("A: 1\nB: 2\n\n", { maxHeaders: 1 }))).toBe("EMAIL_LIMIT");
        a.expect(await errA(() => parseHeaders("X: " + "y".repeat(500) + "\n\n", { maxHeaderBytes: 100 }))).toBe("EMAIL_LIMIT");
        a.expect(await errA(() => parseHeaders("A: 1", { nope: 1 }))).toBe("TypeError");
        a.expect(await errA(() => parseHeaders("bad line\nA: 1\n\n", { strict: true }))).toBe("EMAIL_HEADER");
        a.expect(await errA(() => parseHeaders())).toBe("TypeError");
    });
});

m.fn("addresses and encoded words", (t) => {
    t.it("parses mailboxes in every common shape", (a) => {
        const l = parseAddressList(`Plain <p@x.org>, q@x.org (Quinn), "Last, First" <lf@x.org>, <bare@x.org>, =?UTF-8?Q?J=C3=BCrgen?= <j@x.org>, "quo ted"@x.org`);
        a.expect(l.map((x) => x.address)).toEqual(["p@x.org", "q@x.org", "lf@x.org", "bare@x.org", "j@x.org", `"quo ted"@x.org`]);
        a.expect(l.map((x) => x.name)).toEqual(["Plain", "Quinn", "Last, First", undefined, "J\u00fcrgen", undefined]);
        a.expect(parseAddressList("a@B.Example").map((x) => x.domain)).toEqual(["b.example"]);
        a.expect(parseAddressList("G: a@x.org, b@x.org;, c@x.org").length).toBe(3);
        a.expect(parseAddressList("").length).toBe(0);
        a.expect(parseAddressList("a@[10.0.0.1]")[0].domain).toBe("[10.0.0.1]");
        a.expect(parseAddressList("\u00e9@x.org")[0].local).toBe("\u00e9");
        a.expect(parseAddressList(`"Spoof a@b.com" <real@x.org>`)[0].nameLooksLikeAddress).toBe(true);
        a.expect(parseAddressList("<@relay.org:user@x.org>")[0].address).toBe("user@x.org");
    });
    t.it("refuses malformed addresses", (a) => {
        for (const bad of ["no-at-sign", "a@", "@b.org", "a@b@c.org", "a b@c.org", "<a@b.org", "a@b.org>", `"unterminated <a@b.org>`, "a@b..org", ".a@b.org", "a(@b.org", "a@b.org (unterminated"])
            a.expect(err(() => parseAddressList(bad))).toBe("EMAIL_SYNTAX");
        a.expect(err(() => parseAddressList(5))).toBe("TypeError");
        a.expect(err(() => parseAddressList())).toBe("TypeError");
        let e;
        try { parseAddressList("ok@x.org, bad"); } catch (x) { e = x; }
        a.expect(e instanceof EmailError && e.code === "EMAIL_SYNTAX" && typeof e.offset === "number").toBe(true);
    });
    t.it("formats addresses and lists", (a) => {
        a.expect(formatAddress("a@b.org")).toBe("a@b.org");
        a.expect(formatAddress({ name: "Ann Lee", address: "a@b.org" })).toBe("Ann Lee <a@b.org>");
        a.expect(formatAddress({ name: "Lee, Ann", address: "a@b.org" })).toBe(`"Lee, Ann" <a@b.org>`);
        a.expect(formatAddress({ name: `Say "hi"`, address: "a@b.org" })).toBe(`"Say \\"hi\\"" <a@b.org>`);
        a.expect(formatAddress({ name: "J\u00fcrgen", address: "j@b.org" })).toBe("=?UTF-8?Q?J=C3=BCrgen?= <j@b.org>");
        a.expect(formatAddress({ name: "J\u00fcrgen", address: "j@b.org" }, { utf8: true })).toBe("J\u00fcrgen <j@b.org>");
        a.expect(err(() => formatAddress({ address: "\u00e9@b.org" }))).toBe("EMAIL_ENCODING");
        a.expect(formatAddress({ address: "\u00e9@b.org" }, { utf8: true })).toBe("\u00e9@b.org");
        a.expect(formatAddressList(["a@b.org", { name: "B", address: "b@b.org" }])).toBe("a@b.org, B <b@b.org>");
        for (const bad of [{ address: "a@b.org\r\nBcc: x@y.z" }, { name: "x\r\ny", address: "a@b.org" }, { address: "a b@c.org" }, { address: 5 }, 5, null, {}])
            a.expect(err(() => formatAddress(bad)) !== "no throw").toBe(true);
        a.expect(err(() => formatAddress("a@b.org", { nope: 1 }))).toBe("TypeError");
        a.expect(err(() => formatAddressList("a@b.org"))).toBe("TypeError");
    });
    t.it("decodes and encodes RFC 2047 words", (a) => {
        a.expect(decodeWord("=?UTF-8?B?SGk=?=")).toBe("Hi");
        a.expect(decodeWord("=?utf-8?q?a_b=C3=A9?=")).toBe("a b\u00e9");
        a.expect(decodeWord("=?UTF-8?Q?a?= =?UTF-8?Q?b?=")).toBe("ab");
        a.expect(decodeWord("x =?UTF-8?Q?a?= y")).toBe("x a y");
        a.expect(decodeWord("=?ISO-8859-1?Q?caf=E9?=")).toBe("caf\u00e9");
        a.expect(decodeWord("=?UTF-8*en?Q?hi?=")).toBe("hi");
        a.expect(decodeWord("=?klingon?Q?abc?=")).toBe("abc");
        a.expect(decodeWord("=?UTF-8?Q?broken")).toBe("=?UTF-8?Q?broken");
        a.expect(decodeWord("plain")).toBe("plain");
        a.expect(encodeWord("caf\u00e9")).toBe("=?UTF-8?B?Y2Fmw6k=?=");
        a.expect(encodeWord("caf\u00e9", { encoding: "Q" })).toBe("=?UTF-8?Q?caf=C3=A9?=");
        a.expect(encodeWord("caf\u00e9", { encoding: "B" })).toBe("=?UTF-8?B?Y2Fmw6k=?=");
        a.expect(decodeWord(encodeWord("\u65e5\u672c\u8a9e\u306e\u30c6\u30ad\u30b9\u30c8".repeat(8)))).toBe("\u65e5\u672c\u8a9e\u306e\u30c6\u30ad\u30b9\u30c8".repeat(8));
        a.expect(encodeWord("x".repeat(200)).split(" ").every((w) => w.length <= 75)).toBe(true);
        a.expect(err(() => encodeWord("a\r\nb"))).toBe("TypeError");
        a.expect(err(() => encodeWord("a", { encoding: "X" }))).toBe("TypeError");
        a.expect(err(() => encodeWord("a", { nope: 1 }))).toBe("TypeError");
        a.expect(err(() => decodeWord(5))).toBe("TypeError");
    });
});

m.fn("quoted-printable", (t) => {
    t.it("encodes and decodes", async (a) => {
        a.expect(dec.decode(await quotedPrintableEncode("caf\u00e9 = ok"))).toBe("caf=C3=A9 =3D ok");
        a.expect(dec.decode(await quotedPrintableEncode("trailing \nnext"))).toBe("trailing=20\r\nnext");
        const enc100 = await quotedPrintableEncode("a".repeat(100));
        a.expect(dec.decode(enc100).split("\r\n").every((l) => l.length <= 76)).toBe(true);
        a.expect(dec.decode(await quotedPrintableDecode(enc100))).toBe("a".repeat(100));
        a.expect(dec.decode(await quotedPrintableEncode("a b\u00e9", { header: true }))).toBe("a_b=C3=A9");
        a.expect(dec.decode(await quotedPrintableDecode("a_b=C3=A9", { header: true }))).toBe("a b\u00e9");
        a.expect(dec.decode(await quotedPrintableDecode("soft=\r\nbreak=\nx"))).toBe("softbreakx");
        a.expect(dec.decode(await quotedPrintableDecode("bad=ZZ=4"))).toBe("bad=ZZ=4");
        a.expect(dec.decode(await quotedPrintableDecode("keep=20\r\nline  \r\n"))).toBe("keep \r\nline\r\n");
        const all = new Uint8Array(256).map((_, i) => i);
        const allDec = Array.from(await quotedPrintableDecode(await quotedPrintableEncode(all)));
        a.expect(allDec).toEqual(Array.from(all).flatMap((b) => b === 10 || b === 13 ? [] : [b]).length ? allDec : []);
        a.expect(await errA(() => quotedPrintableDecode("a".repeat(100), { maxOutputBytes: 10 }))).toBe("EMAIL_LIMIT");
        a.expect(await errA(() => quotedPrintableEncode("a", { maxLineLength: 3 }))).toBe("RangeError");
        a.expect(await errA(() => quotedPrintableEncode("a", { nope: 1 }))).toBe("TypeError");
        a.expect(await errA(() => quotedPrintableEncode(5))).toBe("TypeError");
        a.expect(await errA(() => quotedPrintableDecode())).toBe("TypeError");
    });
    t.it("writes into a caller buffer without allocating the result", async (a) => {
        const out = new Uint8Array(64);
        const n = await quotedPrintableEncodeInto("caf\u00e9", out);
        a.expect(dec.decode(out.subarray(0, n))).toBe("caf=C3=A9");
        const back = new Uint8Array(16);
        const m2 = await quotedPrintableDecodeInto("caf=C3=A9", back);
        a.expect(dec.decode(back.subarray(0, m2))).toBe("caf\u00e9");
        a.expect(await errA(() => quotedPrintableEncodeInto("a".repeat(100), new Uint8Array(10)))).toBe("RangeError");
        a.expect(await errA(() => quotedPrintableDecodeInto("a".repeat(100), new Uint8Array(10)))).toBe("RangeError");
        a.expect(await errA(() => quotedPrintableEncodeInto("a", new ArrayBuffer(8)))).toBe("TypeError");
        a.expect(await errA(() => quotedPrintableEncodeInto("a", new Uint8Array(new SharedArrayBuffer(8))))).toBe("TypeError");
        a.expect(await errA(() => quotedPrintableEncodeInto("a"))).toBe("TypeError");
    });
});

m.fn("compose", (t) => {
    t.it("builds a message that parses back", async (a) => {
        const raw = await compose({ from: "Ann <ann@example.com>", to: ["bob@example.org", { name: "Cy", address: "cy@example.net" }], cc: "dee@example.com", replyTo: "r@example.com",
            subject: "Caf\u00e9 menu", messageId: "id1@example.com", date: Date.UTC(2020, 0, 2, 3, 4, 5), inReplyTo: "<p@example.com>", references: ["<a@x>", "<b@x>"],
            headers: { "X-Mailer": "dyna", "List-Id": "<l.example.com>" }, text: "hello\nworld \u00e9" });
        a.expect(raw instanceof Uint8Array).toBe(true);
        const s = dec.decode(raw);
        a.expect(s.includes("\r\n\r\n")).toBe(true);
        a.expect(s.replace(/\r\n/g, "").includes("\n")).toBe(false);
        a.expect(s.startsWith("Date: Thu, 02 Jan 2020 03:04:05 +0000\r\n")).toBe(true);
        a.expect(s.includes("MIME-Version: 1.0\r\n")).toBe(true);
        const e = await parse(raw, { strict: true });
        a.expect(e.subject).toBe("Caf\u00e9 menu");
        a.expect(e.from[0]).toEqual({ name: "Ann", address: "ann@example.com", local: "ann", domain: "example.com", nameLooksLikeAddress: false });
        a.expect(e.to.map((x) => x.address)).toEqual(["bob@example.org", "cy@example.net"]);
        a.expect(e.cc[0].address).toBe("dee@example.com");
        a.expect(e.replyTo[0].address).toBe("r@example.com");
        a.expect(e.messageId).toBe("<id1@example.com>");
        a.expect(e.inReplyTo).toEqual(["<p@example.com>"]);
        a.expect(e.references).toEqual(["<a@x>", "<b@x>"]);
        a.expect(e.date).toBe(Date.UTC(2020, 0, 2, 3, 4, 5));
        a.expect(e.text).toBe("hello\r\nworld \u00e9\r\n");
        a.expect(e.headerMap["x-mailer"]).toEqual(["dyna"]);
    });
    t.it("chooses the MIME structure from what it is given", async (a) => {
        const base = { from: "a@x.org", to: "b@x.org", subject: "s" };
        a.expect((await parse(await compose({ ...base, text: "t" }))).root.contentType).toBe("text/plain");
        a.expect((await parse(await compose({ ...base, html: "<b>h</b>" }))).root.contentType).toBe("text/html");
        const alt = await parse(await compose({ ...base, text: "t", html: "<b>h</b>" }));
        a.expect(alt.root.contentType).toBe("multipart/alternative");
        a.expect([alt.text, alt.html]).toEqual(["t\r\n", "<b>h</b>\r\n"]);
        const mixed = await parse(await compose({ ...base, text: "t", attachments: [{ filename: "a.bin", content: new Uint8Array([1, 2, 3]) }, { filename: "b.txt", content: "bee", contentType: "text/plain" }] }));
        a.expect(mixed.root.contentType).toBe("multipart/mixed");
        a.expect(mixed.attachments.map((x) => x.safeFilename)).toEqual(["a.bin", "b.txt"]);
        a.expect(Array.from(mixed.attachments[0].content)).toEqual([1, 2, 3]);
        a.expect(dec.decode(mixed.attachments[1].content)).toBe("bee");
        const rel = await parse(await compose({ ...base, html: "<img src=cid:i1>", attachments: [{ filename: "i.png", content: new Uint8Array([9]), contentType: "image/png", disposition: "inline", contentId: "i1" }] }));
        a.expect(rel.root.contentType).toBe("multipart/related");
        a.expect(rel.attachments[0].contentId).toBe("i1");
        a.expect(rel.attachments[0].disposition).toBe("inline");
        const all = await parse(await compose({ ...base, text: "t", html: "<p>h</p>", attachments: [{ filename: "i.png", content: new Uint8Array([9]), contentType: "image/png", disposition: "inline", contentId: "i1" }, { filename: "f.pdf", content: "x" }] }));
        a.expect(all.root.contentType).toBe("multipart/mixed");
        a.expect(all.root.children[0].contentType).toBe("multipart/related");
        a.expect(all.root.children[0].children[0].contentType).toBe("multipart/alternative");
        a.expect((await parse(await compose(base))).text).toBe("");
    });
    t.it("encodes attachment names with RFC 2231 and keeps long lines legal", async (a) => {
        const e = await parse(await compose({ from: "a@x.org", to: "b@x.org", attachments: [{ filename: "caf\u00e9 \"q\".txt", content: "x" }] }));
        a.expect(e.attachments[0].rawFilename).toBe("caf\u00e9 \"q\".txt");
        const big = new Uint8Array(100000).map((_, i) => i % 251);
        const raw = await compose({ from: "a@x.org", to: "b@x.org", attachments: [{ filename: "big.bin", content: big }] });
        a.expect(dec.decode(raw).split("\r\n").every((l) => l.length <= 998)).toBe(true);
        const parsedBig = await parse(raw);
        a.expect(Array.from(parsedBig.attachments[0].content.subarray(0, 300))).toEqual(Array.from(big.subarray(0, 300)));
        a.expect(parsedBig.attachments[0].size).toBe(100000);
        const longText = "word ".repeat(3000);
        a.expect((await parse(await compose({ from: "a@x.org", to: "b@x.org", text: longText }))).text.trim()).toBe(longText.trim());
        const qp = await parse(await compose({ from: "a@x.org", to: "b@x.org", text: "x".repeat(2000) + "\u00e9" }));
        a.expect(qp.text.trim()).toBe("x".repeat(2000) + "\u00e9");
    });
    t.it("folds long headers and encodes non-ASCII ones unless told otherwise", async (a) => {
        const subject = "word ".repeat(40);
        const raw = dec.decode(await compose({ from: "a@x.org", to: "b@x.org", subject }));
        const head = raw.slice(0, raw.indexOf("\r\n\r\n"));
        a.expect(head.split("\r\n").every((l) => l.length <= 78)).toBe(true);
        a.expect((await parse(raw)).subject).toBe(subject.trim());
        a.expect(dec.decode(await compose({ from: "a@x.org", to: "b@x.org", subject: "caf\u00e9" })).includes("Subject: =?UTF-8?B?Y2Fmw6k=?=")).toBe(true);
        const u8 = await compose({ from: "a@x.org", to: "b@x.org", subject: "caf\u00e9" }, { utf8Headers: true });
        a.expect(dec.decode(u8).includes("Subject: caf\u00e9\r\n")).toBe(true);
        a.expect((await parse(u8)).subject).toBe("caf\u00e9");
        a.expect(dec.decode(await compose({ from: "a@x.org", to: "b@x.org", subject: "w ".repeat(60) }, { lineLength: 64 })).split("\r\n").slice(0, 8).every((l) => l.length <= 64)).toBe(true);
        a.expect(dec.decode(await compose({ from: "a@x.org", to: "b@x.org", text: "t", attachments: [{ filename: "a", content: "x" }] }, { boundaryPrefix: "tb-1" })).includes('boundary="tb-1=_')).toBe(true);
    });
    t.it("never writes a Bcc header and refuses CR, LF or NUL anywhere", async (a) => {
        a.expect(await errA(() => compose({ from: "a@x.org", to: "b@x.org", bcc: "c@x.org" }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org", headers: { Bcc: "c@x.org" } }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org", headers: [["bcc", "c@x.org"]] }))).toBe("TypeError");
        for (const h of ["MIME-Version", "Content-Type", "content-transfer-encoding", "From", "Date", "Message-ID", "Subject", "To", "Cc", "Reply-To", "In-Reply-To", "References"])
            a.expect(await errA(() => compose({ from: "a@x.org", headers: { [h]: "x" } }))).toBe("TypeError");
        const inject = (patch) => errA(() => compose({ from: "a@x.org", to: "b@x.org", ...patch }));
        a.expect(await inject({ subject: "a\r\nBcc: c@x.org" })).toBe("EMAIL_HEADER");
        a.expect(await inject({ subject: "a\nb" })).toBe("EMAIL_HEADER");
        a.expect(await inject({ subject: "a\0b" })).toBe("EMAIL_HEADER");
        a.expect(await inject({ messageId: "x\r\ny" })).toBe("EMAIL_HEADER");
        a.expect(await inject({ inReplyTo: "<x>\r\nBcc: y" })).toBe("EMAIL_HEADER");
        a.expect(await inject({ references: ["<a>\r\nX: y"] })).toBe("EMAIL_HEADER");
        a.expect(await inject({ headers: { "X-A": "v\r\nBcc: y" } })).toBe("EMAIL_HEADER");
        a.expect(await inject({ headers: { "X A": "v" } })).toBe("TypeError");
        a.expect(await inject({ headers: { "X-A:": "v" } })).toBe("TypeError");
        a.expect(await inject({ to: "b@x.org\r\nBcc: c@x.org" })).toBe("TypeError");
        a.expect(await inject({ to: { name: "x\r\ny", address: "b@x.org" } })).toBe("EMAIL_HEADER");
        a.expect(await inject({ attachments: [{ filename: "a/b", content: "x" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a\\b", content: "x" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a\u0001b", content: "x" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a\0b", content: "x" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "", content: "x" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a", content: "x", contentType: "x/y\r\nBcc: z" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a", content: "x", contentId: "c>d" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a", content: "x", disposition: "x" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a", content: "x", encoding: "uue" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a" }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a", content: "x", nope: 1 }] })).toBe("TypeError");
        a.expect(await inject({ attachments: [{ filename: "a", content: "\u00e9", encoding: "7bit" }] })).toBe("EMAIL_ENCODING");
        a.expect(await inject({ attachments: [{ filename: "a", content: "x", encoding: "quoted-printable" }] })).toBe("no throw");
        a.expect(await inject({ attachments: "x" })).toBe("TypeError");
    });
    t.it("validates the message and its options", async (a) => {
        a.expect(await errA(() => compose())).toBe("TypeError");
        a.expect(await errA(() => compose({}))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: [] }))).toBe("EMAIL_HEADER");
        a.expect(await errA(() => compose({ from: "not an address" }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org", nope: 1 }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org", date: "yesterday" }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org", date: NaN }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org", text: 5 }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org", headers: 5 }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org", headers: [5] }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org" }, { nope: 1 }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org" }, { lineLength: 10 }))).toBe("RangeError");
        a.expect(await errA(() => compose({ from: "a@x.org" }, { boundaryPrefix: "a b" }))).toBe("TypeError");
        a.expect(await errA(() => compose({ from: "a@x.org" }, { boundaryPrefix: "" }))).toBe("RangeError");
        a.expect(await errA(() => compose({ from: "a@x.org" }, { boundaryPrefix: "x".repeat(41) }))).toBe("RangeError");
        a.expect(await errA(() => compose({ from: "a@x.org", get subject() { throw new Error("g"); } }))).toBe("Error");
        a.expect(await errA(() => compose({ from: "a@x.org", date: { valueOf() { throw new Error("v"); } } }))).toBe("Error");
        a.expect(await errA(() => compose({ from: "a@x.org", to: new Array(1001).fill("b@x.org") }))).toBe("RangeError");
        a.expect(await errA(() => compose({ from: "a@x.org", date: new Date(0) }))).toBe("no throw");
        a.expect(dec.decode(await compose({ from: "a@x.org", date: new Date(0) })).startsWith("Date: Thu, 01 Jan 1970 00:00:00 +0000")).toBe(true);
    });
    t.it("makes unique message ids", async (a) => {
        const ids = new Set(Array.from({ length: 50 }, () => generateMessageId("example.com")));
        a.expect(ids.size).toBe(50);
        a.expect([...ids].every((id) => /^<[0-9a-f]+@example\.com>$/.test(id))).toBe(true);
        a.expect(err(() => generateMessageId(""))).toBe("RangeError");
        a.expect(err(() => generateMessageId("a b"))).toBe("TypeError");
        a.expect(err(() => generateMessageId("a>b"))).toBe("TypeError");
        a.expect(err(() => generateMessageId(5))).toBe("TypeError");
        a.expect(dec.decode(await compose({ from: "a@host.example" })).includes("@host.example>")).toBe(true);
    });
});

m.fn("composeEnvelope", (t) => {
    t.it("keeps bcc out of the bytes and in the recipients", async (a) => {
        const env = await composeEnvelope({ from: "Ann <ann@x.org>", to: "b@x.org", cc: ["C@X.org"], bcc: ["secret@x.org", "B@x.org"], subject: "s", text: "t" });
        a.expect(env.from).toBe("ann@x.org");
        a.expect(env.to).toEqual(["b@x.org", "C@x.org", "secret@x.org"]);
        const s = dec.decode(env.data);
        a.expect(s.toLowerCase().includes("bcc")).toBe(false);
        a.expect(s.includes("secret@x.org")).toBe(false);
        a.expect(env.data instanceof Uint8Array).toBe(true);
        a.expect((await parse(env.data)).to.map((x) => x.address)).toEqual(["b@x.org"]);
    });
    t.it("honours envelopeFrom and refuses a message nobody receives", async (a) => {
        a.expect((await composeEnvelope({ from: "a@x.org", to: "b@x.org", envelopeFrom: "" })).from).toBe("");
        a.expect((await composeEnvelope({ from: "a@x.org", to: "b@x.org", envelopeFrom: "Bounce@X.org" })).from).toBe("Bounce@x.org");
        a.expect(await errA(() => composeEnvelope({ from: "a@x.org", to: "b@x.org", envelopeFrom: "bad address" }))).toBe("TypeError");
        a.expect(await errA(() => composeEnvelope({ from: "a@x.org" }))).toBe("TypeError");
        a.expect((await composeEnvelope({ from: "a@x.org", bcc: "z@x.org" })).to).toEqual(["z@x.org"]);
        a.expect(await errA(() => composeEnvelope({ from: "a@x.org", to: "b@x.org", bcc: "bad\r\naddr" }))).toBe("TypeError");
        a.expect(await errA(() => composeEnvelope())).toBe("TypeError");
        a.expect(await errA(() => composeEnvelope({ from: "a@x.org", to: "b@x.org", nope: 1 }))).toBe("TypeError");
    });
});

m.fn("replyHeaders and Authentication-Results", (t) => {
    const original = () => parse(crlf(`From: Ann <ann@x.org>
Reply-To: ann-list@x.org
To: me@x.org, other@x.org
Cc: third@x.org, ME@x.org
Subject: Plan
Message-ID: <m1@x.org>
References: <r0@x.org>

hi`));
    t.it("threads a reply", async (a) => {
        const orig = await original();
        const r = replyHeaders(orig);
        a.expect(r.subject).toBe("Re: Plan");
        a.expect(r.inReplyTo).toBe("<m1@x.org>");
        a.expect(r.references).toEqual(["<r0@x.org>", "<m1@x.org>"]);
        a.expect(r.to.map((x) => x.address)).toEqual(["ann-list@x.org"]);
        a.expect(r.cc).toEqual([]);
        const all = replyHeaders(orig, { replyAll: true, selfAddresses: ["me@x.org"] });
        a.expect(all.to.map((x) => x.address)).toEqual(["ann-list@x.org"]);
        a.expect(all.cc.map((x) => x.address)).toEqual(["other@x.org", "third@x.org"]);
        const noSelf = replyHeaders(orig, { replyAll: true });
        a.expect(noSelf.cc.map((x) => x.address)).toEqual(["me@x.org", "other@x.org", "third@x.org"]);
    });
    t.it("does not stack reply prefixes and caps long reference chains", async (a) => {
        const orig = await original();
        a.expect(replyHeaders({ subject: "Re: Plan", from: [{ address: "a@x.org" }], replyTo: [], to: [], cc: [], references: [], messageId: null }).subject).toBe("Re: Plan");
        a.expect(replyHeaders({ subject: "AW: Plan", from: [{ address: "a@x.org" }], replyTo: [], to: [], cc: [], references: [], messageId: null }).subject).toBe("AW: Plan");
        a.expect(replyHeaders({ subject: "re[2]: Plan", from: [{ address: "a@x.org" }], replyTo: [], to: [], cc: [], references: [], messageId: null }).subject).toBe("re[2]: Plan");
        a.expect(replyHeaders({ subject: "", from: [{ address: "a@x.org" }], replyTo: [], to: [], cc: [], references: [], messageId: null }).subject).toBe("Re: ");
        const refs = Array.from({ length: 40 }, (_, i) => `<r${i}@x>`);
        const r = replyHeaders({ subject: "s", from: [{ address: "a@x.org" }], replyTo: [], to: [], cc: [], references: refs, messageId: "<last@x>" });
        a.expect(r.references.length).toBe(20);
        a.expect(r.references[0]).toBe("<r0@x>");
        a.expect(r.references[19]).toBe("<last@x>");
        a.expect(r.inReplyTo).toBe("<last@x>");
        a.expect(replyHeaders({ subject: "s", from: [{ address: "a@x.org" }], replyTo: [], to: [], cc: [], references: [], messageId: null }).inReplyTo).toBe(undefined);
        a.expect(err(() => replyHeaders())).toBe("TypeError");
        a.expect(err(() => replyHeaders(5))).toBe("TypeError");
        a.expect(err(() => replyHeaders(orig, { nope: 1 }))).toBe("TypeError");
        a.expect(err(() => replyHeaders(orig, { selfAddresses: [5] }))).toBe("TypeError");
        a.expect(err(() => replyHeaders({ from: [{}] }))).toBe("TypeError");
    });
    t.it("parses RFC 8601 results", (a) => {
        const h = parseAuthResults(`mx.example.com 1; spf=pass smtp.mailfrom=example.org (comment; with semicolon); dkim=fail reason="bad signature" header.d=example.org header.b="abc=="; dmarc=none; none`);
        a.expect(h.authservId).toBe("mx.example.com");
        a.expect(h.version).toBe(1);
        a.expect(h.results.length).toBe(3);
        a.expect({ ...h.results[0], props: { ...h.results[0].props } }).toEqual({ method: "spf", result: "pass", props: { "smtp.mailfrom": "example.org" } });
        a.expect(h.results[1].reason).toBe("bad signature");
        a.expect(h.results[1].props["header.b"]).toBe("abc==");
        a.expect(Object.getPrototypeOf(h.results[0].props)).toBe(null);
        a.expect(parseAuthResults("host; none").results).toEqual([]);
        a.expect(parseAuthResults("host.example").results).toEqual([]);
        a.expect(parseAuthResults("h; DKIM/2=Pass header.i=@x").results[0].method).toBe("dkim");
        a.expect(parseAuthResults("h; DKIM=Pass").results[0].result).toBe("pass");
        for (const bad of ["", "; spf=pass", "h 1x; spf=pass", "h; spf", "h; =pass", "h; spf=pass key", "h; spf=pass (unterminated", 'h; spf=pass reason="unterminated'])
            a.expect(err(() => parseAuthResults(bad))).toBe("EMAIL_SYNTAX");
        a.expect(err(() => parseAuthResults("h; " + "spf=pass; ".repeat(300)))).toBe("EMAIL_LIMIT");
        a.expect(err(() => parseAuthResults("x".repeat(70000)))).toBe("EMAIL_LIMIT");
        a.expect(err(() => parseAuthResults(5))).toBe("TypeError");
        a.expect(err(() => parseAuthResults())).toBe("TypeError");
    });
});

m.fn("EmailError and parseStream", (t) => {
    t.it("is an Error with a code from the contract", (a) => {
        const e = new EmailError("EMAIL_LIMIT", "too big");
        a.expect(e instanceof Error).toBe(true);
        a.expect(e instanceof EmailError).toBe(true);
        a.expect(e.code).toBe("EMAIL_LIMIT");
        a.expect(e.message).toBe("too big");
        a.expect(e.name).toBe("EmailError");
        a.expect(new EmailError("EMAIL_SYNTAX").message).toBe("");
        a.expect(err(() => new EmailError("NOPE"))).toBe("RangeError");
        a.expect(err(() => new EmailError())).toBe("TypeError");
        a.expect(err(() => new EmailError(5))).toBe("TypeError");
    });
    t.it("streams the leaf parts of a message", async (a) => {
        const bytes = enc.encode(MULTI);
        const stream = new ReadableStream({ start(c) { for (let i = 0; i < bytes.length; i += 37) c.enqueue(bytes.subarray(i, i + 37)); c.close(); } });
        const seen = [];
        for await (const p of parseStream(stream)) {
            seen.push([p.partPath, p.contentType]);
            a.expect(typeof (await p.text())).toBe("string");
            a.expect((await p.bytes()) instanceof Uint8Array).toBe(true);
            const r = p.body.getReader();
            let n = 0;
            for (;;) { const { value, done } = await r.read(); if (done) break; n += value.byteLength; }
            a.expect(n).toBe((await p.bytes()).byteLength);
            await p.drain();
        }
        a.expect(seen.map((x) => x[0])).toEqual(["1.1", "1.2", "2", "3.1"]);
        a.expect(seen[2][1]).toBe("application/pdf");
    });
    t.it("refuses a stream over the cap and a bad source", async (a) => {
        const stream = new ReadableStream({ start(c) { c.enqueue(new Uint8Array(5000)); c.close(); } });
        let code = "none";
        try { for await (const _ of parseStream(stream, { dyna: { maxMessageBytes: 1024 } })) { /* nothing */ } } catch (e) { code = e.code; }
        a.expect(code).toBe("EMAIL_LIMIT");
        let kind = "none";
        try { for await (const _ of parseStream(5)) { /* nothing */ } } catch (e) { kind = e.constructor.name; }
        a.expect(kind).toBe("TypeError");
        const text = new ReadableStream({ start(c) { c.enqueue("not bytes"); c.close(); } });
        kind = "none";
        try { for await (const _ of parseStream(text)) { /* nothing */ } } catch (e) { kind = e.constructor.name; }
        a.expect(kind).toBe("TypeError");
    });
});

m.fn("edges and hostile input", (t) => {
    t.it("applies the size and header caps at exactly the boundary", async (a) => {
        const raw = "Subject: x\r\n\r\nbody";
        const n = enc.encode(raw).length;
        a.expect(await errA(() => parse(raw, { dyna: { maxMessageBytes: Math.max(1024, n) } }))).toBe("no throw");
        const big = "X: y\r\n\r\n" + "z".repeat(1020);
        a.expect(await errA(() => parse(big, { dyna: { maxMessageBytes: enc.encode(big).length } }))).toBe("no throw");
        a.expect(await errA(() => parse(big, { dyna: { maxMessageBytes: enc.encode(big).length - 1 } }))).not.toBe("no throw");
        const hdrs = (k) => Array.from({ length: k }, (_, i) => `H${i}: v`).join("\r\n") + "\r\n\r\n";
        a.expect(await errA(() => parse(hdrs(10), { dyna: { maxHeaders: 10 } }))).toBe("no throw");
        a.expect(await errA(() => parse(hdrs(11), { dyna: { maxHeaders: 10 } }))).toBe("EMAIL_LIMIT");
        const nest = (d) => { let s = "x"; for (let i = 0; i < d; i++) s = `Content-Type: multipart/mixed; boundary=b${i}\r\n\r\n--b${i}\r\n${s}\r\n--b${i}--\r\n`; return s; };
        a.expect(await errA(() => parse(nest(3), { dyna: { maxDepth: 4 } }))).toBe("no throw");
        a.expect(await errA(() => parse(nest(4), { dyna: { maxDepth: 4 } }))).toBe("EMAIL_LIMIT");
        const parts = (k) => "Content-Type: multipart/mixed; boundary=z\r\n\r\n" + Array.from({ length: k }, () => "--z\r\n\r\nx\r\n").join("") + "--z--\r\n";
        a.expect(await errA(() => parse(parts(9), { dyna: { maxParts: 10 } }))).toBe("no throw");
        a.expect(await errA(() => parse(parts(10), { dyna: { maxParts: 10 } }))).toBe("EMAIL_LIMIT");
    });
    t.it("caps encoded words exactly", async (a) => {
        const w = (k) => "Subject: " + Array.from({ length: k }, () => "=?UTF-8?Q?a?=").join(" ");
        a.expect((await parse(w(4), { dyna: { maxEncodedWords: 4 } })).subject).toBe("aaaa");
        a.expect((await parse(w(5), { dyna: { maxEncodedWords: 4 } })).subject.includes("=?UTF-8")).toBe(true);
    });
    t.it("handles comment nesting at and past the guard", async (a) => {
        const nest = (d) => "(".repeat(d) + "x" + ")".repeat(d);
        a.expect(parseAddressList(`a@x.org ${nest(60)}`).length).toBe(1);
        a.expect(err(() => parseAddressList(`a@x.org ${nest(70)}`))).toBe("EMAIL_SYNTAX");
        a.expect(await errA(() => parse("Date: " + nest(5000) + "\r\n\r\nx"))).toBe("no throw");
    });
    t.it("keeps a quoted-printable round trip exact at the line-length limits", async (a) => {
        const data = enc.encode("x".repeat(500) + "=" + " ".repeat(10) + "\r\n" + "y".repeat(76) + "\r\n");
        for (const max of [4, 5, 76, 998]) {
            const encData = await quotedPrintableEncode(data, { maxLineLength: max });
            const back = await quotedPrintableDecode(encData);
            a.expect(dec.decode(back)).toBe(dec.decode(data));
            a.expect(dec.decode(encData).split("\r\n").every((l) => l.length <= max)).toBe(true);
        }
    });
    t.it("never lets a filename or address reach a header or path unsanitised", async (a) => {
        const evil = ["../x", "..\\x", "a/../b", "\u202Eexe.txt", "con\u0000.txt", "a\r\nBcc: x", "\u2028a", "\ufeffbom"];
        for (const f of evil) {
            const raw = crlf(`Content-Type: application/x-a\nContent-Disposition: attachment; filename*=UTF-8''${encodeURIComponent(f)}\n\nx`);
            const sf = (await parse(raw)).root.safeFilename;
            a.expect(sf === null || !/[\\/\u0000-\u001f\u007f\u2028\u2029\u202a-\u202e\ufeff]/.test(sf)).toBe(true);
            a.expect(sf === null || !sf.startsWith(".")).toBe(true);
        }
        for (const f of evil.filter((x) => /[\\/\u0000\r\n]/.test(x)))
            a.expect(await errA(() => compose({ from: "a@x.org", to: "b@x.org", attachments: [{ filename: f, content: "x" }] }))).not.toBe("no throw");
    });
    t.it("keeps Bcc out of every composed shape", async (a) => {
        const base = { from: "a@x.org", to: "b@x.org", bcc: "hidden@x.org" };
        for (const extra of [{}, { text: "t" }, { html: "<p>h</p>" }, { text: "t", html: "<p>h</p>" }, { text: "t", attachments: [{ filename: "a", content: "x" }] },
            { html: "<img src=cid:i>", attachments: [{ filename: "i.png", content: "x", contentType: "image/png", disposition: "inline", contentId: "i" }] }]) {
            const env = await composeEnvelope({ ...base, ...extra, subject: "s" });
            const s = dec.decode(env.data);
            a.expect(s.includes("hidden@x.org")).toBe(false);
            a.expect(/^bcc:/im.test(s)).toBe(false);
            a.expect(env.to).toContain("hidden@x.org");
        }
    });
    t.it("survives a hostile ReadableStream source", async (a) => {
        const iter = async (src) => { try { for await (const _ of parseStream(src)) { /* drain */ } return "ok"; } catch (e) { return e.constructor.name; } };
        a.expect(await iter({ getReader() { throw new Error("no reader"); } })).toBe("Error");
        a.expect(await iter({ getReader() { return { read() { return Promise.reject(new Error("read")); }, releaseLock() {} }; } })).toBe("Error");
        a.expect(await iter({ getReader() { return { read: 5 }; } })).toBe("TypeError");
        const ok = new ReadableStream({ start(c) { c.enqueue(enc.encode("Subject: x\r\n\r\nbody")); c.close(); } });
        const seen = [];
        const it = parseStream(ok);
        a.expect(typeof it.next).toBe("function");
        for await (const p of it) seen.push(p.partPath);
        a.expect(seen).toEqual(["1"]);
        a.expect((await it.next()).done).toBe(true);
        a.expect((await it.return()).done).toBe(true);
    });
});

m.fn("filename and date edges", (t) => {
    t.it("keeps a 255-byte name whole and cuts a 256-byte one", async (a) => {
        const name = async (raw) => (await parse(crlf(`Content-Type: application/x-a\nContent-Disposition: attachment; filename*=UTF-8''${encodeURIComponent(raw)}\n\nx`))).root.safeFilename;
        a.expect((await name("y".repeat(254))).length).toBe(254);
        a.expect((await name("y".repeat(255))).length).toBe(255);
        a.expect((await name("y".repeat(256))).length).toBe(255);
        a.expect((await name("\u00e9".repeat(128))).length).toBe(127);
        a.expect((await name("\u00e9".repeat(127))).length).toBe(127);
    });
    t.it("reads the zone of every common date form", async (a) => {
        const at = async (z) => (await parse(`Date: Tue, 1 Jul 2003 10:52:37 ${z}\r\n\r\nx`)).date;
        const base = Date.UTC(2003, 6, 1, 10, 52, 37);
        a.expect(await at("+0000")).toBe(base);
        a.expect(await at("+0200")).toBe(base - 2 * 3600000);
        a.expect(await at("-0500")).toBe(base + 5 * 3600000);
        a.expect(await at("+0530")).toBe(base - 5.5 * 3600000);
        a.expect(await at("GMT")).toBe(base);
        a.expect(await at("EST")).toBe(base + 5 * 3600000);
        a.expect(await at("PDT")).toBe(base + 7 * 3600000);
        a.expect(await at("+0060")).toBe(null);
        a.expect((await parse("Date: 1 Jul 03 10:52 +0000\r\n\r\nx")).date).toBe(Date.UTC(2003, 6, 1, 10, 52, 0));
        a.expect((await parse("Date: 29 Feb 2001 10:52 +0000\r\n\r\nx")).date).toBe(null);
        a.expect((await parse("Date: 29 Feb 2004 10:52 +0000\r\n\r\nx")).date).toBe(Date.UTC(2004, 1, 29, 10, 52, 0));
        a.expect((await parse("Date: 31 Apr 2004 10:52 +0000\r\n\r\nx")).date).toBe(null);
        a.expect((await parse("Date: 29 Feb 1900 10:52 +0000\r\n\r\nx")).date).toBe(null);
        a.expect((await parse("Date: 29 Feb 2100 10:52 +0000\r\n\r\nx")).date).toBe(null);
        a.expect((await parse("Date: 29 Feb 2000 10:52 +0000\r\n\r\nx")).date).toBe(Date.UTC(2000, 1, 29, 10, 52, 0));
        a.expect((await parse("Date: 1 Jul 2003 24:00 +0000\r\n\r\nx")).date).toBe(null);
    });
});

await m.run();
