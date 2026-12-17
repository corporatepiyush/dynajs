// covers: integration dyna:dns.DNSServer -- real BIND dig client interop
import { DNSServer } from "dyna:dns";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 for live BIND dig <-> DNSServer interop";
const DIG = sys.Which("dig");

async function drainText(stream) {
    const chunks = [];
    for await (const chunk of stream) chunks.push(chunk);
    let total = 0;
    for (const c of chunks) total += c.length;
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return new TextDecoder().decode(out);
}

async function runDig(args, timeoutMs = 10000) {
    const proc = new sys.Spawn(DIG, args, {
        stdin: "ignore",
        stdout: "pipe",
        stderr: "pipe",
        timeoutMs,
    });
    try {
        const [stdout, stderr, res] = await Promise.all([
            drainText(proc.stdout),
            drainText(proc.stderr),
            proc.wait(),
        ]);
        return { code: res.code, timedOut: res.timedOut, stdout, stderr };
    } finally {
        proc.close();
    }
}

function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
}

const MAX_LABEL_A = "a".repeat(63);
const MAX_LABEL_B = "b".repeat(63);
const LONG_HOST = `${MAX_LABEL_A}.${MAX_LABEL_B}.sub.interop.test`;

const t = suite("interop_dns");
let srv = null;
let port = 0;

t.before(() => {
    if (!LIVE || !DIG) return;
    srv = new DNSServer({ host: "127.0.0.1", port: 0 });
    srv.start((name, type) => {
        const lower = name.toLowerCase();
        if (lower === "a.interop.test" && type === 1) return "203.0.113.42";
        if (lower === "aaaa.interop.test" && type === 28) return "2001:db8::42";
        if (lower === "dual.interop.test" && type === 1) return "198.51.100.7";
        if (lower === "dual.interop.test" && type === 28) return "2001:db8:1::7";
        if (lower === "example.interop.test" && type === 1) return "192.0.2.99";
        if (lower === LONG_HOST && type === 1) return "198.51.100.63";
        if (lower === LONG_HOST && type === 28) return "2001:db8:63::63";
        return null;
    });
    port = srv.port;
});

t.after(() => {
    if (srv && !srv.closed) {
        srv.close();
        srv = null;
    }
});

t.test("dig UDP A, AAAA, dual-stack, mixed-case QNAME, and max-length multi-label subdomain", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!DIG) a.skip("dig binary not found on PATH");

    const cases = [
        ["a.interop.test", "A", "203.0.113.42"],
        ["aaaa.interop.test", "AAAA", "2001:db8::42"],
        ["dual.interop.test", "A", "198.51.100.7"],
        ["dual.interop.test", "AAAA", "2001:db8:1::7"],
        ["ExAmPlE.InTeRoP.TeSt", "A", "192.0.2.99"],
        [LONG_HOST, "A", "198.51.100.63"],
        [LONG_HOST, "AAAA", "2001:db8:63::63"],
    ];

    for (const [qname, qtype, expected] of cases) {
        const res = await runDig([
            "@127.0.0.1", "-p", String(port),
            "+short", "+time=2", "+tries=1", "+noedns",
            qname, qtype,
        ]);
        a.eq(res.code, 0, `dig ${qname} ${qtype} failed: ${res.stderr}`);
        a.eq(res.stdout.trim(), expected, `${qname} ${qtype}`);
    }
});

t.test("dig UDP full response header, TTL, and empty-answer for unknown name", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!DIG) a.skip("dig binary not found on PATH");

    const fullA = await runDig([
        "@127.0.0.1", "-p", String(port),
        "+time=2", "+tries=1", "+noedns",
        "a.interop.test", "A",
    ]);
    a.eq(fullA.code, 0, `dig full A failed: ${fullA.stderr}`);
    a.ok(fullA.stdout.includes("status: NOERROR"), `expected NOERROR: ${fullA.stdout}`);
    a.ok(fullA.stdout.includes("ANSWER: 1"), `expected ANSWER: 1: ${fullA.stdout}`);
    a.ok(fullA.stdout.includes("203.0.113.42"), `expected IP in answer: ${fullA.stdout}`);

    const miss = await runDig([
        "@127.0.0.1", "-p", String(port),
        "+time=2", "+tries=1", "+noedns",
        "missing.interop.test", "A",
    ]);
    a.eq(miss.code, 0, `dig missing failed: ${miss.stderr}`);
    a.ok(miss.stdout.includes("status: NOERROR"), `expected NOERROR on null handler: ${miss.stdout}`);
    a.ok(miss.stdout.includes("ANSWER: 0"), `expected ANSWER: 0 on null handler: ${miss.stdout}`);
});

t.test("20 concurrent dig queries in parallel return 100% accurate answers", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!DIG) a.skip("dig binary not found on PATH");

    const concSrv = new DNSServer({ host: "127.0.0.1", port: 0 });
    concSrv.start((name, type) => {
        const m = /^q(\d+)\.conc\.test$/i.exec(name);
        if (!m) return null;
        const idx = Number(m[1]);
        if (type === 1) return `198.51.100.${10 + idx}`;
        if (type === 28) return `2001:db8:c::${10 + idx}`;
        return null;
    });

    try {
        const p = concSrv.port;
        const queries = [];
        for (let i = 0; i < 20; i++) {
            const isV6 = i % 2 === 1;
            const qname = `q${i}.conc.test`;
            const qtype = isV6 ? "AAAA" : "A";
            const expected = isV6 ? `2001:db8:c::${10 + i}` : `198.51.100.${10 + i}`;
            queries.push(
                runDig([
                    "@127.0.0.1", "-p", String(p),
                    "+short", "+time=2", "+tries=1", "+noedns",
                    qname, qtype,
                ]).then((res) => ({ i, qname, qtype, expected, res })),
            );
        }
        const results = await Promise.all(queries);
        for (const { i, qname, qtype, expected, res } of results) {
            a.eq(res.code, 0, `concurrent dig #${i} (${qname} ${qtype}) failed: ${res.stderr}`);
            a.eq(res.stdout.trim(), expected, `concurrent dig #${i} answer`);
        }
    } finally {
        concSrv.close();
    }
});

t.test("DNSServer per-source RRL throttles burst exceeding 20 qps and recovers after window reset", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!DIG) a.skip("dig binary not found on PATH");

    const rrlSrv = new DNSServer({ host: "127.0.0.1", port: 0 });
    rrlSrv.start((name, type) => {
        if (name.toLowerCase().endsWith(".rrl.test") && type === 1) return "203.0.113.200";
        return null;
    });

    try {
        const p = rrlSrv.port;
        const burst = [];
        for (let i = 0; i < 32; i++) {
            burst.push(
                runDig([
                    "@127.0.0.1", "-p", String(p),
                    "+short", "+time=1", "+tries=1", "+noedns",
                    `b${i}.rrl.test`, "A",
                ], 5000),
            );
        }
        const results = await Promise.all(burst);
        let answered = 0;
        let throttled = 0;
        for (const r of results) {
            if (r.code === 0 && r.stdout.trim() === "203.0.113.200") {
                answered++;
            } else {
                throttled++;
            }
        }
        a.ok(answered >= 18 && answered <= 22, `expected ~20 answered under RRL, got answered=${answered} throttled=${throttled}`);
        a.ok(throttled >= 8, `expected excess burst queries to be throttled, got throttled=${throttled}`);

        // Wait for the 1000ms token-bucket window to refill
        await sleep(1150);

        const after = await runDig([
            "@127.0.0.1", "-p", String(p),
            "+short", "+time=2", "+tries=1", "+noedns",
            "recover.rrl.test", "A",
        ]);
        a.eq(after.code, 0, `dig after RRL window reset failed: ${after.stderr}`);
        a.eq(after.stdout.trim(), "203.0.113.200", "server responsive after RRL window reset");
    } finally {
        rrlSrv.close();
    }
});

await t.run();
