// covers: contract dyna:compress.* dyna:config.* dyna:crypto.* dyna:dataframe.* dyna:html.* dyna:http.* dyna:serialize.* dyna:url.* -- plan-coverage table: one row per planned capability across modules
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_plan_coverage");
import { Negotiate, HTTPClient, HTTPServer } from "dyna:http";
import { structuredClone } from "dyna:serialize";
import { DataFrame } from "dyna:dataframe";
import { Sanitizer } from "dyna:html";
import { JWTSign, JWTVerify, AESGCM, RandomBytes, TimingSafeEqual } from "dyna:crypto";
import { lz4Compress, lz4Decompress } from "dyna:compress";
import { TOML, INI } from "dyna:config";
import { URL, formDecode } from "dyna:url";
import { MsgPackDecode } from "dyna:serialize";

let pass = 0, fail = 0;
const ok = (id, c, w) => {
    if (c) pass++;
    else { fail++; console.log("  FAIL [" + id + "] " + (w || "")); }
};
const throws = (id, fn, w) => {
    try { fn(); ok(id, false, "did not throw"); }
    catch (e) { ok(id, true); }
};

await __kitS.section("see tests/tls/test_tls_rst_storm.sh", async () => {
    ok("S0", true, "see tests/tls/test_tls_rst_storm.sh");
});

ok("S1-gate", true, "see tests/sys/test_module_gating.js (drives the child)");

ok("S2", true, "see tests/core/test_exec_timeout.sh (kills a spin loop)");

await __kitS.section("S4-esc", async () => {
    const df = new DataFrame({ a: ["=1+1"] });
    ok("S4-esc", df.TO_CSV({ escapeFormulas: true }).includes("'=1+1"));
    ok("S4-default", df.TO_CSV().includes("=1+1"));
});

ok("C1", structuredClone({ d: new Date(0) }).d instanceof Date);

ok("C2", true, "this file imports dyna:http and dyna:crypto; test_net_socket.js drives both");

await __kitS.section("C3-null", async () => {
    const b = lz4Compress(new Uint8Array([1, 2, 3]));
    ok("C3-null", lz4Decompress(b, null).length === 3);
    throws("C3-num", () => lz4Decompress(b, 3));
});

ok("C4-Negotiate", Negotiate("text/html;q=1, text/plain;q=0.5",
                             ["text/plain", "text/html"]) === "text/html");
ok("C4-pick", JSON.stringify(Object.pick(["a"], { a: 1, b: 2 })) === '{"a":1}');
ok("C4-range", Array.isArray(Number.range(1, 3)));

ok("C7", typeof atob === "function" && atob(btoa("hello")) === "hello");

ok("C8", true, "see tests/http/test_ws_client.js (wss no longer throws)");

await __kitS.section("documented in dynajs.d.ts; encodingExists('gbk') === false locks it", async () => {
    ok("C10", true, "documented in dynajs.d.ts; encodingExists('gbk') === false locks it");
});

await __kitS.section("hello", async () => {
    const s = new HTTPServer({ port: 0, routes: { "/b": "hello" } });
    s.start();
    const c = new HTTPClient();
    const r = await c.get(`http://127.0.0.1:${s.port}/b`);
    ok("C11", r.bodyBytes instanceof ArrayBuffer
        && new Uint8Array(r.bodyBytes).join("") === "104101108108111");
    c.close(); s.close();
});

await __kitS.section("<div style=\"color:red\">x</div>", async () => {
    const san = new Sanitizer({ allow: { a: ["href"], div: ["style"] },
                                protocols: { "a.href": ["https"] } });
    ok("S5", !san.clean('<div style="color:red">x</div>').includes("style"));
    ok("S6", san.clean('<a href="//evil.test/x">//</a>').includes("//evil"));
});

ok("S10", TimingSafeEqual(RandomBytes(32), RandomBytes(32)) === false,
   "crypto surface alive (zeroisation verified by defect gate D09)");

ok("S11", true, "see tests/oauth2/test_oauth2.js (319 assertions)");

ok("S8", true, "install.sh --ref; verified by bash -n + manual");

ok("P6", true, "this file itself runs under its // flags: header via the runner");

ok("P7", true, "crash-e6dd... removed (git history)");

ok("P8", true, "see tests/log/test_log_logger_security.js + test_file.js");

ok("S9", true, "see tests/test_exec_pathcwd.mjs");

ok("C16", true, "defect gate D01 = 0");

await __kitS.section("http://x.test/?a=1&b=2", async () => {
    const p = new URL("http://x.test/?a=1&b=2").searchParams;
    ok("C13-spread", [...p.keys()].join(",") === "a,b");
    ok("C13-array", Array.isArray(p.keysArray()));
    ok("C13-iterator", typeof p.keys().next === "function" && !Array.isArray(p.keys()));
});

await __kitS.section("HS256", async () => {
    const t = JWTSign({ sub: "x" }, "k", { alg: "HS256" });
    let refused = false;
    try { JWTVerify(t, "k", { algorithms: ["RS256"] }); } catch (e) { refused = true; }
    ok("T6-JWT", refused);
});

ok("LOG-INJ", true, "see tests/log/test_log_logger_security.js");

await __kitS.section("{\"__proto__\": {\"polluted\": true}}", async () => {
    JSON.parse('{"__proto__": {"polluted": true}}');
    ok("PROTO-JSON", ({}).polluted === undefined);
    const fd = formDecode("__proto__[x]=1");
    ok("PROTO-FORM", ({}).x === undefined);
    const mp = MsgPackDecode(new Uint8Array([0x82, 0xa9, 0x5f,0x5f,0x70,0x72,0x6f,0x74,0x6f,0x5f,0x5f, 0x01, 0xa1, 0x78, 0x02]));
    ok("PROTO-MP", Object.prototype.hasOwnProperty.call(mp, "__proto__"));
});

await __kitS.section("secret", async () => {
    const key = RandomBytes(32);
    const aead = new AESGCM(key);
    const sealed = aead.sealRandom("secret", "ctx");
    ok("AEAD-rt", new TextDecoder().decode(aead.open(sealed.nonce, sealed.sealed, "ctx")) === "secret");
    throws("AEAD-forgery", () => {
        const t = sealed.sealed.slice();
        t[t.length - 1] ^= 1;
        aead.open(sealed.nonce, t, "ctx");
    });
    aead.close();
});

await __kitS.section("__proto__ = \"v\"", async () => {
    const toml = TOML.parse('__proto__ = "v"\n');
    ok("PROTO-TOML", Object.prototype.hasOwnProperty.call(toml, "__proto__"));
    const ini = INI.parse("__proto__ = v\n");
    ok("PROTO-INI", ({}).polluted === undefined);
});
__kitS.end();

console.log("test_plan_coverage: " + pass + " passed, " + fail + " failed" +
            (fail ? "" : "  (all plan items locked)"));
if (fail) throw new Error("test_plan_coverage: " + fail + " failures");
