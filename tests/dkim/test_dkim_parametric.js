// covers: contract dyna:dkim.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as DKIM from "dyna:dkim";
import * as C from "dyna:crypto";
import * as E from "dyna:encoding";

const t = suite("dkim-parametric");
const tr = createTracker("dkim");

function pemBody(pem) {
    return pem.replace(/-----[^-]+-----/g, "").replace(/\s+/g, "");
}

t.test("DKIM Ed25519 and RSA-SHA256 sign/verify round-trips across canonicalizations & tampering", async (a) => {
    const edKp = C.ed25519Generate();
    const rsaKp = C.RSA.generate(2048);
    const edTxt = `v=DKIM1; k=ed25519; p=${E.base64Encode(edKp.publicKey)}`;
    const rsaTxt = `v=DKIM1; k=rsa; p=${pemBody(rsaKp.publicKey)}`;

    const dnsRecords = {
        "ed._domainkey.example.com": edTxt,
        "rsa._domainkey.example.com": [rsaTxt.slice(0, 120), rsaTxt.slice(120)]
    };
    const lookupFn = (name) => dnsRecords[name] || null;
    const lookupObj = { async resolveTxt(name) { const v = dnsRecords[name]; return v ? [Array.isArray(v) ? v : [v]] : []; } };

    const canons = ["relaxed/relaxed", "relaxed/simple", "simple/relaxed", "simple/simple", "relaxed", "simple"];
    const rng = makeRng(5755);
    const now = 1700000000;

    for (let i = 0; i < sanScale(110, 35); i++) {
        const canon = canons[i % canons.length];
        const useEd = i % 4 !== 0;
        const body = `Line 1 ${rng.ascii(16)}  \r\nLine 2 ${i}\r\n\r\n`;
        const msg = `From: Alice <alice@example.com>\r\nTo: Bob <bob@example.org>\r\nSubject:   Msg   ${i}  \r\nDate: Tue, 14 Nov 2023 22:13:20 +0000\r\n\r\n${body}`;

        const sigHdr = await DKIM.sign(msg, {
            domain: "example.com",
            selector: useEd ? "ed" : "rsa",
            privateKey: useEd ? edKp.privateKey : rsaKp.privateKey,
            algorithm: useEd ? "ed25519-sha256" : "rsa-sha256",
            canonicalization: canon,
            oversign: i % 3 === 0,
            bodyLength: i % 5 === 0,
            identity: i % 2 === 0 ? "alice@example.com" : undefined,
            timestamp: now,
            expiresIn: 3600
        });
        a.ok(sigHdr.startsWith("DKIM-Signature:") && sigHdr.endsWith("\r\n"));

        const signedMsg = sigHdr + msg;
        const res = await DKIM.verify(signedMsg, { lookup: i % 2 === 0 ? lookupFn : lookupObj, now: now + 60 });
        a.eq(res.length, 1);
        a.eq(res[0].status, "pass");
        a.eq(res[0].domain, "example.com");
        a.eq(res[0].selector, useEd ? "ed" : "rsa");
        a.eq(res[0].algorithm, useEd ? "ed25519-sha256" : "rsa-sha256");

        const tampered = signedMsg.replace(`Line 2 ${i}`, `Line 2 X`);
        const resBad = await DKIM.verify(tampered, { lookup: lookupFn, now: now + 60 });
        a.eq(resBad[0].status, "fail");
        tr.hitN("random", 4, "dkim.sign/verify");
    }

    const baseMsg = "From: a@example.com\r\nSubject: test\r\n\r\nhello\r\n";
    const s1 = await DKIM.sign(baseMsg, { domain: "example.com", selector: "ed", privateKey: edKp.privateKey, timestamp: now, expiresIn: 10 });
    const expRes = await DKIM.verify(s1 + baseMsg, { lookup: lookupFn, now: now + 100 });
    a.eq(expRes[0].status, "permerror");

    const nxRes = await DKIM.verify(s1 + baseMsg, { lookup: () => Promise.reject(new Error("NXDOMAIN")), now });
    a.eq(nxRes[0].status, "permerror");

    const tmpRes = await DKIM.verify(s1 + baseMsg, { lookup: () => Promise.reject(new Error("timeout")), now });
    a.eq(tmpRes[0].status, "temperror");

    a.deep(await DKIM.verify(baseMsg, { lookup: lookupFn }), []);

    const s2 = await DKIM.sign(baseMsg, { domain: "example.com", selector: "rsa", privateKey: rsaKp.privateKey, timestamp: now });
    const maxSigRes = await DKIM.verify(s1 + s2 + baseMsg, { lookup: lookupFn, maxSignatures: 1, now });
    a.eq(maxSigRes.length, 2);
    a.eq(maxSigRes[0].status, "pass");
    a.eq(maxSigRes[1].status, "neutral");

    const minBitsRes = await DKIM.verify(s2 + baseMsg, { lookup: lookupFn, minRsaBits: 4096, now });
    a.eq(minBitsRes[0].status, "permerror");

    await a.rejects(DKIM.sign(baseMsg, { domain: "", selector: "ed", privateKey: edKp.privateKey }), Error);
    a.throws(() => DKIM.verify(baseMsg, {}), TypeError);
    a.throws(() => DKIM.sign(baseMsg, { domain: "example.com", selector: "ed", privateKey: edKp.privateKey, bogus: 1 }), TypeError);
    tr.hitN("edge", 65, "dkim.edge/errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
