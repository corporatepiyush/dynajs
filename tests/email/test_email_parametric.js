// covers: contract dyna:email.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as EM from "dyna:email";

const t = suite("email-parametric");
const tr = createTracker("email");

t.test("compose, parse, parseHeaders, parseStream, composeEnvelope, replyHeaders, parseAuthResults", async (a) => {
    const rng = makeRng(22414);
    for (let i = 0; i < sanScale(60, 20); i++) {
        const attachData = rng.bytes(1 + rng.int(48));
        const subj = i % 2 === 0 ? `Subject ${i}` : `Caf\u00e9 report #${i}`;
        const raw = await EM.compose({
            from: { name: "Alice Smith", address: "alice@example.com" },
            to: [{ name: "Bob", address: "bob@example.org" }, "carol@example.net"],
            cc: "dave@example.com",
            replyTo: "reply@example.com",
            subject: subj,
            messageId: EM.generateMessageId("example.com"),
            date: new Date("2026-01-15T12:00:00Z"),
            headers: { "X-Custom": "v" + i },
            text: `Plain body ${i}`,
            html: `<p>HTML body ${i}</p>`,
            attachments: [{ filename: `doc_${i}.bin`, content: attachData, contentType: "application/octet-stream", disposition: "attachment" }]
        }, { boundaryPrefix: "param-bnd", lineLength: 78 });

        const parsed = await EM.parse(raw, { decodeBodies: true, strict: false });
        a.eq(parsed.subject, subj);
        a.eq(parsed.from[0].address, "alice@example.com");
        a.eq(parsed.to.length, 2);
        a.eq(parsed.cc[0].address, "dave@example.com");
        a.eq(parsed.text.trim(), `Plain body ${i}`);
        a.ok(parsed.html.includes(`HTML body ${i}`));
        a.eq(parsed.attachments.length, 1);
        a.eq(parsed.attachments[0].safeFilename, `doc_${i}.bin`);
        a.deep(parsed.attachments[0].content, attachData);
        a.eq(parsed.headerMap["x-custom"][0], "v" + i);
        a.ok(parsed.headerEndOffset > 0);

        const hdrs = await EM.parseHeaders(raw);
        a.ok(hdrs.some((h) => h.name.toLowerCase() === "from"));

        if (i < 10) {
            const stream = new ReadableStream({
                start(ctrl) {
                    ctrl.enqueue(raw.subarray(0, Math.floor(raw.length / 2)));
                    ctrl.enqueue(raw.subarray(Math.floor(raw.length / 2)));
                    ctrl.close();
                }
            });
            const parts = [];
            for await (const part of EM.parseStream(stream)) {
                const bytes = await part.bytes();
                parts.push({ ct: part.contentType, len: bytes.length });
            }
            a.eq(parts.length, 3);

            const reply = EM.replyHeaders(parsed, { replyAll: true, selfAddresses: ["bob@example.org"] });
            a.ok(reply.subject.startsWith("Re:"));
            a.eq(reply.inReplyTo, parsed.messageId);
        }
        tr.hitN("random", 4, "compose/parse");
    }

    const env = await EM.composeEnvelope({
        from: "sender@example.com",
        to: ["to1@example.com"],
        cc: ["cc1@example.com"],
        bcc: ["secret@example.com", "to1@example.com"],
        envelopeFrom: "bounce@example.com",
        subject: "Env test",
        text: "secret bcc test"
    });
    a.eq(env.from, "bounce@example.com");
    a.deep(env.to.slice().sort(), ["cc1@example.com", "secret@example.com", "to1@example.com"]);
    a.eq(new TextDecoder().decode(env.data).includes("secret@example.com"), false);

    const ar = EM.parseAuthResults("mx.example.com; dkim=pass header.d=example.com header.s=sel; spf=pass smtp.mailfrom=a@example.com");
    a.eq(ar.authservId, "mx.example.com");
    a.eq(ar.results.length, 2);
    a.eq(ar.results[0].method, "dkim");
    a.eq(ar.results[0].result, "pass");
    tr.hitN("roundtrip", 30, "envelope/authResults");
});

t.test("addresses, RFC 2047 encodeWord/decodeWord, quoted-printable, generateMessageId, errors", async (a) => {
    const rng = makeRng(22415);
    for (let i = 0; i < sanScale(100, 35); i++) {
        const raw = rng.bytes(1 + rng.int(40)).map((b) => (b === 10 || b === 13 ? 65 : b));
        const enc = await EM.quotedPrintableEncode(raw, { maxLineLength: 76 });
        const dec = await EM.quotedPrintableDecode(enc);
        a.deep(dec, raw);

        const outEnc = new Uint8Array(enc.length + 16);
        const nEnc = await EM.quotedPrintableEncodeInto(raw, outEnc);
        a.eq(nEnc, enc.length);
        const outDec = new Uint8Array(raw.length + 16);
        const nDec = await EM.quotedPrintableDecodeInto(enc, outDec);
        a.eq(nDec, raw.length);
        a.deep(outDec.subarray(0, nDec), raw);

        const wText = `Caf\u00e9_${i}_\u03b1`;
        const wEnc = EM.encodeWord(wText, { encoding: i % 2 === 0 ? "Q" : "B" });
        a.eq(EM.decodeWord(wEnc), wText);
        tr.hitN("random", 3, "qp/rfc2047");
    }

    const addrs = EM.parseAddressList('"Alice" <alice@example.com>, bob@example.org');
    a.eq(addrs.length, 2);
    a.eq(addrs[0].name, "Alice");
    a.eq(addrs[0].address, "alice@example.com");
    const fmt1 = EM.formatAddress({ name: "Alice", address: "alice@example.com" });
    a.ok(fmt1.includes("alice@example.com"));
    const fmtList = EM.formatAddressList(addrs);
    a.eq(EM.parseAddressList(fmtList).length, 2);

    const mid = EM.generateMessageId("example.com");
    a.ok(mid.startsWith("<") && mid.endsWith("@example.com>"));

    await a.rejects(EM.compose({ from: "a@b.com", headers: { Bcc: "x@y.com" }, text: "hi" }), TypeError);
    await a.rejects(EM.parse("From: a@b\r\nFrom: c@d\r\nSubject: dup\r\n\r\nbody", { strict: true }), EM.EmailError);
    tr.hitN("error", 20, "email.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
