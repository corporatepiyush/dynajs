// covers: contract dyna:email.* -- async pool execution, malformed UTF-8 filenames, date range, maxEncodedWords, envelopeFrom
import {
    EmailError,
    compose,
    composeEnvelope,
    parse,
    parseHeaders,
    quotedPrintableDecode,
    quotedPrintableDecodeInto,
    quotedPrintableEncode,
    quotedPrintableEncodeInto,
} from "dyna:email";
import { describeModule } from "dyna:test";

const PENDING = Symbol("pending");
const m = describeModule("dyna:email-security");

async function expectAsyncOffThread(a, label, p) {
    const first = await Promise.race([p, Promise.resolve(PENDING)]);
    a.eq(first, PENDING, `${label}: must leave the JS thread before settling`);
    return await p;
}

m.fn("asyncOffload", (t) => {
    t.it("runs parse, parseHeaders, compose, composeEnvelope, and quotedPrintable* off the JS thread directly", async (a) => {
        const bigBin = new Uint8Array(1024 * 1024);
        for (let i = 0; i < bigBin.length; i++) bigBin[i] = (i * 73 + 19) & 0xff;
        const msgObj = {
            from: "sender@example.com",
            to: "recv@example.com",
            subject: "Offload test",
            text: "Hello world\r\n".repeat(4000),
            attachments: [{ filename: "blob.bin", content: bigBin, contentType: "application/octet-stream" }],
        };
        const raw = await expectAsyncOffThread(a, "compose(1MiB)", compose(msgObj));
        a.ok(raw instanceof Uint8Array && raw.byteLength > bigBin.byteLength);

        const envMsg = { ...msgObj, bcc: "secret@example.com" };
        const env = await expectAsyncOffThread(a, "composeEnvelope(1MiB)", composeEnvelope(envMsg));
        a.eq(env.from, "sender@example.com");
        a.eq(env.to.length, 2);
        const envText = new TextDecoder().decode(env.data.subarray(0, 1024));
        a.ok(!envText.includes("secret@example.com"));

        const parsed = await expectAsyncOffThread(a, "parse(1MiB)", parse(raw));
        a.eq(parsed.attachments.length, 1);
        a.eq(parsed.attachments[0].content.byteLength, bigBin.byteLength);
        a.eq(parsed.attachments[0].content[12345], bigBin[12345]);

        const bigHdr = "From: a@b.com\r\n" + "X-Pad: " + "x".repeat(200) + "\r\n".repeat(2000) + "\r\nbody";
        const hdrs = await expectAsyncOffThread(a, "parseHeaders", parseHeaders(bigHdr));
        a.ok(hdrs.length >= 2);

        const qpText = "Caf\u00e9 = 42 \u2014 line with UTF-8\r\n".repeat(12000);
        const encoded = await expectAsyncOffThread(a, "quotedPrintableEncode", quotedPrintableEncode(qpText));
        const decoded = await expectAsyncOffThread(a, "quotedPrintableDecode", quotedPrintableDecode(encoded));
        a.eq(new TextDecoder().decode(decoded), qpText);

        const encBuf = new Uint8Array(encoded.byteLength + 1024);
        const encN = await expectAsyncOffThread(a, "quotedPrintableEncodeInto", quotedPrintableEncodeInto(qpText, encBuf));
        a.eq(encN, encoded.byteLength);
        const decBuf = new Uint8Array(decoded.byteLength + 1024);
        const decN = await expectAsyncOffThread(a, "quotedPrintableDecodeInto", quotedPrintableDecodeInto(encBuf.subarray(0, encN), decBuf));
        a.eq(decN, decoded.byteLength);
    });
});

m.fn("security", (t) => {
    t.it("rejects out-of-range numeric dates cleanly without UB", async (a) => {
        for (const bad of [1e30, -1e30, 8.64e15 + 1, -8.64e15 - 1]) {
            await a.rejects(compose({ from: "a@example.com", to: "b@example.com", date: bad }), RangeError);
        }
        const okMin = await compose({ from: "a@example.com", to: "b@example.com", date: -8.64e15 });
        const okMax = await compose({ from: "a@example.com", to: "b@example.com", date: 8.64e15 });
        a.ok(okMin.byteLength > 0 && okMax.byteLength > 0);
    });

    t.it("does not allow malformed UTF-8 lead bytes to swallow separators or control characters in safeFilename", async (a) => {
        const raw = new Uint8Array([
            ...new TextEncoder().encode("MIME-Version: 1.0\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=\"evil"),
            0xc2, 0x2f, 0x01, 0x2e, 0x2e, 0x61, 0x2e, 0x74, 0x78, 0x74,
            ...new TextEncoder().encode("\"\r\n\r\nhi"),
        ]);
        const p = await parse(raw);
        a.eq(p.attachments.length, 1);
        a.eq(p.attachments[0].safeFilename, "a.txt");
        a.ok(p.anomalies.some((x) => x.code === "UNSAFE_FILENAME"));

        const raw2 = new Uint8Array([
            ...new TextEncoder().encode("MIME-Version: 1.0\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=\""),
            0x61, 0xe0, 0x80, 0xaf, 0x62, 0x2e, 0x74, 0x78, 0x74,
            ...new TextEncoder().encode("\"\r\n\r\nhi"),
        ]);
        const p2 = await parse(raw2);
        a.ok(!p2.attachments[0].safeFilename.includes("/"));
        a.ok(p2.attachments[0].safeFilename.startsWith("a") && p2.attachments[0].safeFilename.endsWith("b.txt"));
    });

    t.it("enforces maxEncodedWords globally across part parameters as well as headers", async (a) => {
        const words = "=?UTF-8?Q?a?= ".repeat(20).trim();
        const raw = [
            "MIME-Version: 1.0",
            "Content-Type: application/octet-stream",
            `Content-Disposition: attachment; filename="${words}"`,
            "",
            "body",
        ].join("\r\n");
        const p = await parse(raw, { dyna: { maxEncodedWords: 3 } });
        a.ok(p.attachments[0].rawFilename.startsWith("aaa"));
        a.ok(p.attachments[0].rawFilename.includes("=?UTF-8?Q?a?="));
    });

    t.it("validates envelopeFrom and empty from before composing in composeEnvelope", async (a) => {
        await a.rejects(composeEnvelope({ from: [], to: "b@example.com" }), EmailError);
        await a.rejects(composeEnvelope({ from: "a@example.com", to: "b@example.com", envelopeFrom: "not valid\r\nRCPT TO: <evil@x.com>" }), TypeError);
    });

    t.it("rejects sparse arrays with lengths above 2^31 cleanly without signed int32 wrap", async (a) => {
        const huge = [];
        huge.length = 0x80000001;
        await a.rejects(compose({ from: "a@example.com", to: huge }), RangeError);
        await a.rejects(compose({ from: "a@example.com", attachments: huge }), RangeError);
        await a.rejects(compose({ from: "a@example.com", references: huge }), RangeError);
        await a.rejects(compose({ from: "a@example.com", headers: huge }), RangeError);
    });

    t.it("handles SharedArrayBuffer inputs safely without racing", async (a) => {
        const sab = new SharedArrayBuffer(64);
        const u8 = new Uint8Array(sab);
        const s = new TextEncoder().encode("From: a@example.com\r\nSubject: sab\r\n\r\nhi");
        u8.set(s);
        const p = await parse(u8.subarray(0, s.length));
        a.eq(p.subject, "sab");
        a.eq(p.text, "hi");
    });
});

await m.run();
