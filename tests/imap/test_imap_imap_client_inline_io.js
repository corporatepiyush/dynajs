// flags: --io-threads 0
// covers: dyna:imap.ImapClient -- with --io-threads 0 the parse/build/SASL jobs run inline (the parked-job path)
// SCRAM-SHA-256 login, a pipelined burst, a literal FETCH split mid-literal and APPEND with a synchronizing literal
// must behave exactly as on the pool.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { fakeImap } from "./imap_fake.js";

const t = suite("test_imap_imap_client_inline_io");
const dec = new TextDecoder();

t.test("inline jobs: SCRAM, pipelining, split literal, sync literal", async (a) => {
    const f = fakeImap({
        caps: "IMAP4rev1 AUTH=SCRAM-SHA-256 SASL-IR ESEARCH",
        splitAt: 30,
        on(cmd) { if (cmd.verb === "FETCH") return "* 1 FETCH (BODY[] {11}\r\nhello world)\r\n$T OK done"; },
    });
    const c = new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil" });
    await c.connect();
    a.eq(f.st.mech, "SCRAM-SHA-256");
    await Promise.all([c.noop(), c.noop(), c.status("INBOX")]);
    const out = [];
    for await (const m of c.fetch(1, { sections: [""] })) out.push(dec.decode(m.sections[""]));
    a.deep(out, ["hello world"]);
    await c.append("Sent", "Subject: x\r\n\r\nbody\r\n");
    a.ok(f.st.cmds.some((x) => /APPEND Sent \{\d+\}\r\n/.test(x)), "synchronizing literal");
    await c.close();
    f.close();
});

t.test("inline jobs: IDLE events and DONE, a chunked download, VANISHED expansion", async (a) => {
    const body = "0123456789".repeat(25);
    const f = fakeImap({
        caps: "IMAP4rev2 AUTH=PLAIN ENABLE CONDSTORE QRESYNC",
        splitAt: 7,
        onIdle(x) { x.send("* 4 EXISTS\r\n* VANISHED 2:3\r\n"); },
        on(cmd) {
            if (cmd.verb === "SELECT") return "* 5 EXISTS\r\n* OK [UIDVALIDITY 1] v\r\n$T OK [READ-WRITE] ok";
            const m = /<(\d+)\.(\d+)>/.exec(cmd.args);
            if (m && /FETCH/.test(cmd.verb)) { const p = body.slice(+m[1], +m[1] + +m[2]); return `* 1 FETCH (UID 9 BODY[]<${m[1]}> {${p.length}}\r\n${p})\r\n$T OK done`; }
        },
    });
    const c = new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", enable: ["QRESYNC"] });
    const ev = [];
    c.onEvent = (e) => ev.push(e.type);
    await c.connect();
    await c.select("INBOX");
    const h = await c.idle();
    for (let i = 0; i < 400 && ev.length < 2; i++) await new Promise((r) => setTimeout(r, 5));
    a.deep(ev, ["exists", "vanished"]);
    a.eq(c.selected.exists, 2, "5 -> 4 -> VANISHED 2");
    await h.done();
    const r = c.download(1, "", { chunkBytes: 64 }).getReader();
    let s = "";
    for (;;) { const x = await r.read(); if (x.done) break; s += dec.decode(x.value); }
    a.eq(s, body);
    await c.close();
    f.close();
});

await t.run();
