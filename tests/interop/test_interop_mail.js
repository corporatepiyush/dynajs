// covers: integration dyna:smtp.SmtpClient dyna:imap.ImapClient dyna:pop3.Pop3Client -- real GreenMail SMTP/IMAP/POP3 wire interop
import { SmtpClient } from "dyna:smtp";
import { ImapClient } from "dyna:imap";
import { Pop3Client } from "dyna:pop3";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live GreenMail SMTP/IMAP/POP3 interop";

const MAIL_HOST = sys.getEnv("DYNA_INTEROP_MAIL_HOST") || "127.0.0.1";
const SMTP_PORT = Number(sys.getEnv("DYNA_INTEROP_SMTP_PORT") || "13025");
const IMAP_PORT = Number(sys.getEnv("DYNA_INTEROP_IMAP_PORT") || "13143");
const POP3_PORT = Number(sys.getEnv("DYNA_INTEROP_POP3_PORT") || "13110");

const t = suite("interop_mail");
const dec = new TextDecoder();
const enc = new TextEncoder();

const runTag = `${sys.pid()}-${Math.floor(Math.random() * 1e6)}`;
const userPass = "dyna";

function toBase64(bytes) {
    const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let out = "";
    for (let i = 0; i < bytes.length; i += 3) {
        const b0 = bytes[i];
        const b1 = i + 1 < bytes.length ? bytes[i + 1] : 0;
        const b2 = i + 2 < bytes.length ? bytes[i + 2] : 0;
        const triple = (b0 << 16) | (b1 << 8) | b2;
        out += alphabet[(triple >> 18) & 0x3f];
        out += alphabet[(triple >> 12) & 0x3f];
        out += i + 1 < bytes.length ? alphabet[(triple >> 6) & 0x3f] : "=";
        out += i + 2 < bytes.length ? alphabet[triple & 0x3f] : "=";
    }
    return out;
}

function fromBase64(str) {
    const clean = str.replace(/[^A-Za-z0-9+/=]/g, "");
    const lookup = new Uint8Array(128).fill(255);
    const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (let i = 0; i < alphabet.length; i++) lookup[alphabet.charCodeAt(i)] = i;
    const pad = clean.endsWith("==") ? 2 : clean.endsWith("=") ? 1 : 0;
    const out = new Uint8Array((clean.length * 3) / 4 - pad);
    let o = 0;
    for (let i = 0; i < clean.length; i += 4) {
        const c0 = lookup[clean.charCodeAt(i)];
        const c1 = lookup[clean.charCodeAt(i + 1)];
        const c2 = clean[i + 2] === "=" ? 0 : lookup[clean.charCodeAt(i + 2)];
        const c3 = clean[i + 3] === "=" ? 0 : lookup[clean.charCodeAt(i + 3)];
        const triple = (c0 << 18) | (c1 << 12) | (c2 << 6) | c3;
        if (o < out.length) out[o++] = (triple >> 16) & 0xff;
        if (o < out.length) out[o++] = (triple >> 8) & 0xff;
        if (o < out.length) out[o++] = triple & 0xff;
    }
    return out;
}

function wrapBase64(b64, lineLen = 76) {
    const lines = [];
    for (let i = 0; i < b64.length; i += lineLen) {
        lines.push(b64.slice(i, i + lineLen));
    }
    return lines.join("\r\n");
}

function makeLargeBody(targetBytes, tag) {
    // Keep lines <= 76 octets (well under RFC 5321 998-octet line limit).
    const lines = [];
    let total = 0;
    let idx = 0;
    while (total < targetBytes) {
        const line = `LINE-${String(idx).padStart(5, "0")}-${tag}-ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789`;
        lines.push(line);
        total += line.length + 2;
        idx++;
    }
    return lines.join("\r\n");
}

function newSmtp(extra = {}) {
    return new SmtpClient({
        host: MAIL_HOST,
        port: SMTP_PORT,
        tls: "none",
        connectTimeoutMs: 5000,
        commandTimeoutMs: 15000,
        ...extra,
    });
}

function newImap(user, pass = userPass, extra = {}) {
    return new ImapClient({
        host: MAIL_HOST,
        port: IMAP_PORT,
        tls: "none",
        user,
        pass,
        insecureAuth: true,
        connectTimeoutMs: 5000,
        commandTimeoutMs: 15000,
        ...extra,
    });
}

function newPop3(user, pass = userPass, extra = {}) {
    return new Pop3Client({
        host: MAIL_HOST,
        port: POP3_PORT,
        tls: "none",
        user,
        pass,
        insecureAuth: true,
        connectTimeoutMs: 5000,
        commandTimeoutMs: 15000,
        ...extra,
    });
}

t.test("SMTP: multi-recipient (to+cc), UTF-8, binary MIME attachment, 128 KiB body, and error handling", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);

    const userTo = `smtp-to-${runTag}@localhost`;
    const userCc = `smtp-cc-${runTag}@localhost`;
    const userUtf8 = `smtp-utf8-${runTag}@localhost`;
    const userAttach = `smtp-attach-${runTag}@localhost`;
    const userLarge = `smtp-large-${runTag}@localhost`;

    const smtp = newSmtp();
    try {
        // 1. Multiple recipients (To + Cc)
        const multiSubj = `Multi-Recipient ${runTag}`;
        const multiBody = `Delivered to both To and Cc (${runTag}).`;
        const multiRaw = [
            `From: sender@localhost`,
            `To: ${userTo}`,
            `Cc: ${userCc}`,
            `Subject: ${multiSubj}`,
            `Date: Thu, 17 Dec 2026 12:00:00 +0000`,
            `Message-ID: <multi-${runTag}@dyna.local>`,
            `MIME-Version: 1.0`,
            `Content-Type: text/plain; charset=utf-8`,
            ``,
            multiBody,
            ``,
        ].join("\r\n");

        const multiRes = await smtp.send({
            from: "sender@localhost",
            to: [userTo, userCc],
            data: multiRaw,
        });
        a.eq(multiRes.code, 250, "multi-recipient SMTP DATA 250");
        a.eq(multiRes.accepted.length, 2, "both To and Cc accepted");
        a.eq(multiRes.rejected.length, 0, "zero recipients rejected");

        // 2. UTF-8 subject (RFC 2047) & UTF-8 body (Base64 CTE for 7-bit-safe transport)
        const utf8SubjText = `Café 日本語 🚀 ${runTag}`;
        const utf8SubjHeader = `=?UTF-8?B?${toBase64(enc.encode(utf8SubjText))}?=`;
        const utf8BodyText = `Héllo wörld! こんにちは世界 🌍🚀 — DynaJS SMTP UTF-8 test (${runTag}).`;
        const utf8Raw = [
            `From: sender@localhost`,
            `To: ${userUtf8}`,
            `Subject: ${utf8SubjHeader}`,
            `Date: Thu, 17 Dec 2026 12:01:00 +0000`,
            `Message-ID: <utf8-${runTag}@dyna.local>`,
            `MIME-Version: 1.0`,
            `Content-Type: text/plain; charset=utf-8`,
            `Content-Transfer-Encoding: base64`,
            ``,
            wrapBase64(toBase64(enc.encode(utf8BodyText))),
            ``,
        ].join("\r\n");

        const utf8Res = await smtp.send({ from: "sender@localhost", to: userUtf8, data: utf8Raw });
        a.eq(utf8Res.code, 250, "UTF-8 message accepted with 250");

        // 3. Binary attachment (multipart/mixed with Base64 payload covering all 256 byte values)
        const binaryPayload = new Uint8Array(1024);
        for (let i = 0; i < binaryPayload.length; i++) binaryPayload[i] = i & 0xff;
        const boundary = `----DynaBoundary${runTag}`;
        const attachRaw = [
            `From: sender@localhost`,
            `To: ${userAttach}`,
            `Subject: Binary Attachment ${runTag}`,
            `Date: Thu, 17 Dec 2026 12:02:00 +0000`,
            `Message-ID: <attach-${runTag}@dyna.local>`,
            `MIME-Version: 1.0`,
            `Content-Type: multipart/mixed; boundary="${boundary}"`,
            ``,
            `--${boundary}`,
            `Content-Type: text/plain; charset=utf-8`,
            ``,
            `See attached binary payload (${runTag}).`,
            `--${boundary}`,
            `Content-Type: application/octet-stream; name="payload.bin"`,
            `Content-Disposition: attachment; filename="payload.bin"`,
            `Content-Transfer-Encoding: base64`,
            ``,
            wrapBase64(toBase64(binaryPayload)),
            `--${boundary}--`,
            ``,
        ].join("\r\n");

        const attachRes = await smtp.send({ from: "sender@localhost", to: userAttach, data: attachRaw });
        a.eq(attachRes.code, 250, "binary attachment message accepted with 250");

        // 4. Large 128 KiB message body
        const largeBody = makeLargeBody(128 * 1024, runTag);
        a.ok(largeBody.length >= 128 * 1024, `large body >= 128 KiB (got ${largeBody.length})`);
        const largeRaw = [
            `From: sender@localhost`,
            `To: ${userLarge}`,
            `Subject: Large 128KiB ${runTag}`,
            `Date: Thu, 17 Dec 2026 12:03:00 +0000`,
            `Message-ID: <large-${runTag}@dyna.local>`,
            `MIME-Version: 1.0`,
            `Content-Type: text/plain; charset=utf-8`,
            ``,
            largeBody,
            ``,
        ].join("\r\n");

        const largeRes = await smtp.send({ from: "sender@localhost", to: userLarge, data: largeRaw });
        a.eq(largeRes.code, 250, "128 KiB message accepted with 250");

        await smtp.quit();
    } finally {
        if (!smtp.closed) smtp.close();
    }

    // Verify both To and Cc recipients received the multi-recipient email
    for (const recip of [userTo, userCc]) {
        const imap = newImap(recip);
        try {
            await imap.connect();
            const sel = await imap.select("INBOX");
            a.eq(sel.exists, 1, `${recip} received 1 message`);
            const msgs = [];
            for await (const m of imap.fetch("1", { uid: true, envelope: true, sections: ["TEXT"] })) {
                msgs.push(m);
            }
            a.eq(msgs.length, 1);
            a.eq(msgs[0].envelope.subject, `Multi-Recipient ${runTag}`);
            a.ok(dec.decode(msgs[0].sections["TEXT"]).includes(`Delivered to both To and Cc (${runTag}).`));
            await imap.close();
        } finally {
            if (!imap.closed) imap.dispose();
        }
    }

    // Verify UTF-8 body round-trip via IMAP
    {
        const imap = newImap(userUtf8);
        try {
            await imap.connect();
            await imap.select("INBOX");
            const msgs = [];
            for await (const m of imap.fetch("1", { uid: true, envelope: true, sections: ["TEXT"] })) {
                msgs.push(m);
            }
            a.eq(msgs.length, 1);
            const decodedBody = dec.decode(fromBase64(dec.decode(msgs[0].sections["TEXT"])));
            a.eq(decodedBody, `Héllo wörld! こんにちは世界 🌍🚀 — DynaJS SMTP UTF-8 test (${runTag}).`);
            await imap.close();
        } finally {
            if (!imap.closed) imap.dispose();
        }
    }

    // Verify binary attachment round-trip via IMAP (bodyStructure + part 2 fetch)
    {
        const imap = newImap(userAttach);
        try {
            await imap.connect();
            await imap.select("INBOX");
            const msgs = [];
            for await (const m of imap.fetch("1", { uid: true, bodyStructure: true, sections: ["1", "2"] })) {
                msgs.push(m);
            }
            a.eq(msgs.length, 1);
            a.ok(msgs[0].bodyStructure !== undefined, "bodyStructure present");
            a.eq(msgs[0].bodyStructure.type, "multipart", "multipart top-level type");
            a.eq(msgs[0].bodyStructure.subtype, "mixed", "multipart/mixed subtype");
            const part2Bytes = fromBase64(dec.decode(msgs[0].sections["2"]));
            a.eq(part2Bytes.length, 1024, "decoded attachment length is 1024 bytes");
            for (let i = 0; i < 1024; i++) {
                if (part2Bytes[i] !== (i & 0xff)) {
                    a.eq(part2Bytes[i], i & 0xff, `attachment byte mismatch at offset ${i}`);
                    break;
                }
            }
            await imap.close();
        } finally {
            if (!imap.closed) imap.dispose();
        }
    }

    // Verify 128 KiB body round-trip via IMAP
    {
        const imap = newImap(userLarge);
        try {
            await imap.connect();
            await imap.select("INBOX");
            const msgs = [];
            for await (const m of imap.fetch("1", { uid: true, size: true, sections: ["TEXT"] })) {
                msgs.push(m);
            }
            a.eq(msgs.length, 1);
            a.ok(msgs[0].size >= 128 * 1024, `IMAP RFC822.SIZE >= 128 KiB (got ${msgs[0].size})`);
            const text = dec.decode(msgs[0].sections["TEXT"]);
            a.ok(text.includes(`LINE-00000-${runTag}-`), "first line of 128 KiB body intact");
            a.ok(text.length >= 128 * 1024, `fetched 128 KiB body length intact (got ${text.length})`);
            await imap.close();
        } finally {
            if (!imap.closed) imap.dispose();
        }
    }

    // 5. Bad auth / rejected command error handling
    // Note: greenmail/standalone runs with -Dgreenmail.auth.disabled by default (any password accepted),
    // so we verify client-enforced cleartext auth refusal, unsupported SASL mechanism failure,
    // TLS verification failure, and rejected local/wire commands.
    {
        // Cleartext AUTH without insecureAuth must fail with SMTP_AUTH
        const cleartextAuthSmtp = newSmtp({ user: userTo, pass: userPass, insecureAuth: false });
        let authErr = null;
        try {
            await cleartextAuthSmtp.send({
                from: "sender@localhost",
                to: userTo,
                data: `From: sender@localhost\r\nTo: ${userTo}\r\nSubject: bad auth\r\n\r\nhi\r\n`,
            });
        } catch (e) {
            authErr = e;
        } finally {
            if (!cleartextAuthSmtp.closed) cleartextAuthSmtp.close();
        }
        a.ok(authErr !== null, "SMTP cleartext auth without insecureAuth rejected");
        a.eq(authErr.code, "SMTP_AUTH", `SMTP cleartext auth error code (got ${authErr.code}: ${authErr.message})`);
    }

    {
        // Unsupported SASL mechanism (SCRAM-SHA-256 not offered by GreenMail) must fail with SMTP_AUTH
        const badMechSmtp = newSmtp({
            user: userTo,
            pass: userPass,
            insecureAuth: true,
            mechanisms: ["SCRAM-SHA-256"],
        });
        let mechErr = null;
        try {
            await badMechSmtp.send({
                from: "sender@localhost",
                to: userTo,
                data: `From: sender@localhost\r\nTo: ${userTo}\r\nSubject: bad mech\r\n\r\nhi\r\n`,
            });
        } catch (e) {
            mechErr = e;
        } finally {
            if (!badMechSmtp.closed) badMechSmtp.close();
        }
        a.ok(mechErr !== null, "SMTP unsupported SASL mechanism rejected");
        a.eq(mechErr.code, "SMTP_AUTH", `SMTP unsupported mechanism code (got ${mechErr.code}: ${mechErr.message})`);
    }

    // Bad recipient address rejected before wire send
    {
        const badAddrSmtp = newSmtp();
        let addrErr = null;
        try {
            await badAddrSmtp.send({
                from: "sender@localhost",
                to: "not a valid\r\naddress",
                data: "Subject: bad\r\n\r\nhi\r\n",
            });
        } catch (e) {
            addrErr = e;
        } finally {
            if (!badAddrSmtp.closed) badAddrSmtp.close();
        }
        a.ok(addrErr !== null, "invalid SMTP recipient address rejected");
    }

    // Required STARTTLS against plaintext/self-signed GreenMail fails with SMTP_TLS
    {
        const tlsSmtp = newSmtp({ tls: "starttls" });
        let tlsErr = null;
        try {
            await tlsSmtp.send({
                from: "sender@localhost",
                to: userTo,
                data: `From: sender@localhost\r\nTo: ${userTo}\r\nSubject: tls fail\r\n\r\nhi\r\n`,
            });
        } catch (e) {
            tlsErr = e;
        } finally {
            if (!tlsSmtp.closed) tlsSmtp.close();
        }
        a.ok(tlsErr !== null, "SMTP required STARTTLS against untrusted/non-TLS peer rejected");
        a.eq(tlsErr.code, "SMTP_TLS", `SMTP STARTTLS error code is SMTP_TLS (got ${tlsErr.code}: ${tlsErr.message})`);
    }

    // IMAP cleartext auth refused without insecureAuth & unsupported SASL mechanism
    {
        const badImap = newImap(userTo, userPass, { insecureAuth: false });
        let imapAuthErr = null;
        try {
            await badImap.connect();
        } catch (e) {
            imapAuthErr = e;
        } finally {
            if (!badImap.closed) badImap.dispose();
        }
        a.ok(imapAuthErr !== null, "IMAP cleartext auth without insecureAuth rejected");
        a.eq(imapAuthErr.code, "IMAP_AUTH", `IMAP bad auth code is IMAP_AUTH (got ${imapAuthErr.code})`);
    }
});

t.test("IMAP: LIST, CREATE, APPEND, STATUS, SELECT, SEARCH, STORE, UID FETCH, COPY, DELETE, EXPUNGE", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);

    const imapUser = `imap-deep-${runTag}@localhost`;
    const customFolder = `DynaCustom-${runTag}`;
    const archiveFolder = `DynaArchive-${runTag}`;

    const imap = newImap(imapUser);
    try {
        await imap.connect();

        // LIST initial mailboxes
        const initialBoxes = await imap.list("", "*");
        a.ok(initialBoxes.some((b) => b.name === "INBOX"), "LIST contains INBOX");

        // CREATE custom folders
        await imap.create(customFolder);
        await imap.create(archiveFolder);
        const afterCreate = await imap.list("", "*");
        a.ok(afterCreate.some((b) => b.name === customFolder), "LIST contains created custom folder");
        a.ok(afterCreate.some((b) => b.name === archiveFolder), "LIST contains created archive folder");

        // APPEND two messages directly into customFolder
        const subj1 = `AppendAlpha ${runTag}`;
        const body1 = `Alpha body for IMAP deep test (${runTag}).`;
        const msg1Raw = [
            `From: alice@localhost`,
            `To: ${imapUser}`,
            `Subject: ${subj1}`,
            `Date: Thu, 17 Dec 2026 10:00:00 +0000`,
            `Message-ID: <alpha-${runTag}@dyna.local>`,
            `X-Dyna-Tag: alpha`,
            ``,
            body1,
            ``,
        ].join("\r\n");

        const subj2 = `AppendBeta ${runTag}`;
        const body2 = `Beta body for IMAP deep test (${runTag}).`;
        const msg2Raw = [
            `From: bob@localhost`,
            `To: ${imapUser}`,
            `Subject: ${subj2}`,
            `Date: Thu, 17 Dec 2026 10:05:00 +0000`,
            `Message-ID: <beta-${runTag}@dyna.local>`,
            `X-Dyna-Tag: beta`,
            ``,
            body2,
            ``,
        ].join("\r\n");

        await imap.append(customFolder, msg1Raw, { date: new Date("2026-12-17T10:00:00Z") });
        await imap.append(customFolder, msg2Raw, { flags: ["\\Seen"], date: new Date("2026-12-17T10:05:00Z") });

        // STATUS
        const st = await imap.status(customFolder, ["messages", "unseen", "uidNext", "uidValidity"]);
        a.eq(st.messages, 2, "STATUS reports 2 messages");
        a.eq(st.unseen, 1, "STATUS reports 1 unseen message");
        a.ok(st.uidValidity > 0, "STATUS reports positive uidValidity");
        a.ok(st.uidNext > 0, "STATUS reports positive uidNext");

        // SELECT
        const sel = await imap.select(customFolder);
        a.eq(sel.name, customFolder);
        a.eq(sel.exists, 2, "SELECT reports 2 messages");
        a.eq(sel.readOnly, false);

        // SEARCH by subject and by unseen
        const searchSubj = await imap.search({ subject: subj1 }, { uid: true });
        a.eq(searchSubj.count, 1, "UID SEARCH by subject found 1 message");
        const uid1 = searchSubj.all[0];
        a.ok(uid1 > 0, `uid1 positive (got ${uid1})`);

        const searchUnseen = await imap.search({ flag: "\\Seen", not: true }, { uid: true });
        a.eq(searchUnseen.count, 1, "UID SEARCH unseen found 1 message");
        a.eq(searchUnseen.all[0], uid1, "unseen UID matches msg1");

        const searchAll = await imap.search({ all: true }, { uid: true });
        a.eq(searchAll.count, 2, "UID SEARCH ALL found 2 messages");
        const uid2 = searchAll.all[0] === uid1 ? searchAll.all[1] : searchAll.all[0];

        // STORE flags: add \Seen and \Flagged to uid1
        await imap.store(uid1, "add", ["\\Seen", "\\Flagged"], { uid: true });

        // Verify flags via UID FETCH (headers + body + flags)
        const fetched = [];
        for await (const m of imap.fetch(uid1, {
            uid: true,
            flags: true,
            envelope: true,
            size: true,
            sections: ["HEADER", "TEXT"],
        })) {
            fetched.push(m);
        }
        a.eq(fetched.length, 1, "UID FETCH returned 1 message");
        a.eq(fetched[0].uid, uid1, "UID matches");
        a.ok(fetched[0].flags.includes("\\Seen"), "flags include \\Seen");
        a.ok(fetched[0].flags.includes("\\Flagged"), "flags include \\Flagged");
        const hdrText = dec.decode(fetched[0].sections["HEADER"]);
        const txtText = dec.decode(fetched[0].sections["TEXT"]);
        a.ok(hdrText.includes(`X-Dyna-Tag: alpha`), "HEADER section contains custom header");
        a.ok(txtText.includes(body1), "TEXT section contains expected body");

        // Unseen search should now be 0
        const searchUnseenAfter = await imap.search({ flag: "\\Seen", not: true }, { uid: true });
        a.eq(searchUnseenAfter.count, 0, "zero unseen after STORE +FLAGS \\Seen");

        // Remove \Flagged and verify
        await imap.store(uid1, "remove", ["\\Flagged"], { uid: true });
        const afterRemove = [];
        for await (const m of imap.fetch(uid1, { uid: true, flags: true })) afterRemove.push(m);
        a.eq(afterRemove.length, 1);
        a.ok(!afterRemove[0].flags.includes("\\Flagged"), "\\Flagged removed");
        a.ok(afterRemove[0].flags.includes("\\Seen"), "\\Seen still present");

        // COPY uid1 to archiveFolder
        await imap.copy(uid1, archiveFolder, { uid: true });

        // DELETE (\Deleted) + EXPUNGE uid1 from customFolder
        await imap.store(uid1, "add", ["\\Deleted"], { uid: true });
        await imap.expunge();

        // Verify uid1 removed from customFolder and only uid2 remains
        const remain = await imap.search({ all: true }, { uid: true });
        a.eq(remain.count, 1, "1 message remains in customFolder after EXPUNGE");
        a.eq(remain.all[0], uid2, "remaining message is uid2");

        // Verify copied message exists in archiveFolder
        const archSel = await imap.select(archiveFolder);
        a.eq(archSel.exists, 1, "archiveFolder has 1 copied message");
        const archMsgs = [];
        for await (const m of imap.fetch("1", { uid: true, envelope: true, sections: ["TEXT"] })) {
            archMsgs.push(m);
        }
        a.eq(archMsgs.length, 1);
        a.eq(archMsgs[0].envelope.subject, subj1, "copied message subject matches");
        a.ok(dec.decode(archMsgs[0].sections["TEXT"]).includes(body1), "copied message body matches");

        // Select non-existent folder -> IMAP_NO
        let noErr = null;
        try {
            await imap.select(`NoSuchFolder-${runTag}`);
        } catch (e) {
            noErr = e;
        }
        a.ok(noErr !== null, "SELECT non-existent folder rejected");
        a.eq(noErr.code, "IMAP_NO", `SELECT non-existent folder code is IMAP_NO (got ${noErr.code})`);

        // Cleanup custom folders (select INBOX first so we aren't deleting selected folder)
        await imap.select("INBOX");
        await imap.delete(customFolder);
        await imap.delete(archiveFolder);

        await imap.close();
    } finally {
        if (!imap.closed) imap.dispose();
    }
});

t.test("POP3: STAT, LIST, UIDL, TOP, RETR (UTF-8 & 128 KiB), DELE + RSET, DELE + QUIT", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);

    const pop3User = `pop3-deep-${runTag}@localhost`;
    const bodyLines = [];
    for (let i = 1; i <= 12; i++) bodyLines.push(`Body line number ${i} (${runTag})`);
    const msg1Raw = [
        `From: sender@localhost`,
        `To: ${pop3User}`,
        `Subject: POP3 Top Test ${runTag}`,
        `Date: Thu, 17 Dec 2026 11:00:00 +0000`,
        `Message-ID: <pop3-1-${runTag}@dyna.local>`,
        `X-Pop3-Check: top-header`,
        ``,
        ...bodyLines,
        ``,
    ].join("\r\n");

    const utf8Body = `POP3 UTF-8 café naïve 日本語 🚀 (${runTag})`;
    const msg2Raw = [
        `From: sender@localhost`,
        `To: ${pop3User}`,
        `Subject: =?UTF-8?B?${toBase64(enc.encode(`POP3 UTF-8 🚀 ${runTag}`))}?=`,
        `Date: Thu, 17 Dec 2026 11:01:00 +0000`,
        `Message-ID: <pop3-2-${runTag}@dyna.local>`,
        `MIME-Version: 1.0`,
        `Content-Type: text/plain; charset=utf-8`,
        `Content-Transfer-Encoding: base64`,
        ``,
        wrapBase64(toBase64(enc.encode(utf8Body))),
        ``,
    ].join("\r\n");

    const largeBody = makeLargeBody(128 * 1024, `pop3-${runTag}`);
    const msg3Raw = [
        `From: sender@localhost`,
        `To: ${pop3User}`,
        `Subject: POP3 Large 128KiB ${runTag}`,
        `Date: Thu, 17 Dec 2026 11:02:00 +0000`,
        `Message-ID: <pop3-3-${runTag}@dyna.local>`,
        `MIME-Version: 1.0`,
        `Content-Type: text/plain; charset=utf-8`,
        ``,
        largeBody,
        ``,
    ].join("\r\n");

    // Seed 3 messages via SMTP
    const smtp = newSmtp();
    try {
        for (const raw of [msg1Raw, msg2Raw, msg3Raw]) {
            const r = await smtp.send({ from: "sender@localhost", to: pop3User, data: raw });
            a.eq(r.code, 250);
        }
        await smtp.quit();
    } finally {
        if (!smtp.closed) smtp.close();
    }

    let deletedUid = null;

    // Session 1: STAT, LIST, UIDL, TOP, RETR, DELE+RSET, then DELE+QUIT
    {
        const pop3 = newPop3(pop3User);
        try {
            await pop3.connect();

            const st = await pop3.stat();
            a.eq(st.count, 3, "POP3 STAT reports 3 messages");
            a.ok(st.size > 128 * 1024, `POP3 STAT size > 128 KiB (got ${st.size})`);

            const listAll = await pop3.list();
            a.eq(listAll.length, 3, "POP3 LIST reports 3 messages");
            const listOne = await pop3.list(1);
            a.eq(listOne.msg, 1);
            a.eq(listOne.size, listAll[0].size);

            const uidlAll = await pop3.uidl();
            a.eq(uidlAll.length, 3, "POP3 UIDL reports 3 entries");
            const uidSet = new Set(uidlAll.map((u) => u.uid));
            a.eq(uidSet.size, 3, "all 3 POP3 UIDs are unique");
            const uidlOne = await pop3.uidl(1);
            a.eq(uidlOne.uid, uidlAll[0].uid);

            // Identify each message by Subject via TOP(msg, 0)
            let msgTopNum = -1;
            let msgUtf8Num = -1;
            let msgLargeNum = -1;
            for (const entry of listAll) {
                const hdr = dec.decode(await pop3.top(entry.msg, 0));
                if (hdr.includes(`POP3 Top Test ${runTag}`)) msgTopNum = entry.msg;
                else if (hdr.includes(`pop3-2-${runTag}@dyna.local`)) msgUtf8Num = entry.msg;
                else if (hdr.includes(`POP3 Large 128KiB ${runTag}`)) msgLargeNum = entry.msg;
            }
            a.ok(msgTopNum > 0, "found TOP test message");
            a.ok(msgUtf8Num > 0, "found UTF-8 message");
            a.ok(msgLargeNum > 0, "found 128 KiB message");

            // TOP(msg, 3): headers + first 3 body lines, NOT line 10
            const top3 = dec.decode(await pop3.top(msgTopNum, 3));
            a.ok(top3.includes("X-Pop3-Check: top-header"), "TOP includes custom header");
            a.ok(top3.includes(`Body line number 1 (${runTag})`), "TOP includes line 1");
            a.ok(top3.includes(`Body line number 3 (${runTag})`), "TOP includes line 3");
            a.ok(!top3.includes(`Body line number 10 (${runTag})`), "TOP excludes line 10");

            // RETR UTF-8 message
            const retrUtf8 = dec.decode(await pop3.retr(msgUtf8Num));
            const splitIdx = retrUtf8.indexOf("\r\n\r\n");
            a.ok(splitIdx > 0, "UTF-8 RETR has header/body separator");
            const decodedUtf8 = dec.decode(fromBase64(retrUtf8.slice(splitIdx + 4)));
            a.eq(decodedUtf8, utf8Body, "POP3 RETR UTF-8 body matches");

            // RETR 128 KiB message
            const retrLarge = dec.decode(await pop3.retr(msgLargeNum));
            a.ok(retrLarge.includes(`Subject: POP3 Large 128KiB ${runTag}`), "POP3 RETR 128 KiB subject matches");
            a.ok(retrLarge.includes(largeBody), "POP3 RETR full 128 KiB body matches exactly");

            // Bad RETR (non-existent message number) -> POP3_ERR
            let badRetrErr = null;
            try {
                await pop3.retr(9999);
            } catch (e) {
                badRetrErr = e;
            }
            a.ok(badRetrErr !== null, "POP3 RETR 9999 rejected");
            a.eq(badRetrErr.code, "POP3_ERR", `POP3 RETR 9999 code is POP3_ERR (got ${badRetrErr.code})`);

            // DELE + RSET -> verify message restored
            await pop3.dele(msgTopNum);
            await pop3.rset();
            const retrRestored = dec.decode(await pop3.retr(msgTopNum));
            a.ok(retrRestored.includes(`Body line number 12 (${runTag})`), "RSET restored DELE-marked message");

            // Now DELE + QUIT (close) to permanently delete msgTopNum
            deletedUid = (await pop3.uidl(msgTopNum)).uid;
            await pop3.dele(msgTopNum);
            await pop3.close();
        } finally {
            if (!pop3.closed) pop3.dispose();
        }
    }

    // Session 2: reconnect and verify deletion persisted
    {
        const pop3 = newPop3(pop3User);
        try {
            await pop3.connect();
            const st2 = await pop3.stat();
            a.eq(st2.count, 2, "POP3 STAT reports 2 messages after DELE + QUIT");
            const uidl2 = await pop3.uidl();
            a.eq(uidl2.length, 2, "POP3 UIDL reports 2 entries after DELE + QUIT");
            a.ok(!uidl2.some((u) => u.uid === deletedUid), "deleted message UID is gone");
            await pop3.close();
        } finally {
            if (!pop3.closed) pop3.dispose();
        }
    }

    // POP3 cleartext auth without insecureAuth & unsupported SASL mechanism
    {
        const badPop3 = newPop3(pop3User, userPass, { insecureAuth: false });
        let authErr = null;
        try {
            await badPop3.connect();
        } catch (e) {
            authErr = e;
        } finally {
            if (!badPop3.closed) badPop3.dispose();
        }
        a.ok(authErr !== null, "POP3 cleartext auth without insecureAuth rejected");
        a.eq(authErr.code, "POP3_AUTH", `POP3 bad auth code is POP3_AUTH (got ${authErr.code})`);
    }
    {
        const badMechPop3 = newPop3(pop3User, userPass, { insecureAuth: true, mechanisms: ["SCRAM-SHA-256"] });
        let mechErr = null;
        try {
            await badMechPop3.connect();
        } catch (e) {
            mechErr = e;
        } finally {
            if (!badMechPop3.closed) badMechPop3.dispose();
        }
        a.ok(mechErr !== null, "POP3 unsupported SASL mechanism rejected");
        a.eq(mechErr.code, "POP3_AUTH", `POP3 unsupported mechanism code is POP3_AUTH (got ${mechErr.code})`);
    }
});

await t.run();
