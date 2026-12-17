// covers: contract dyna:ml.* dyna:serialize.* dyna:webrtc.* dyna:nn.* dyna:docdb.* dyna:structures.* dyna:graph.* dyna:posix.* dyna:uuid.* dyna:semver.* dyna:unicode.* dyna:otp.* dyna:validate.* dyna:url.* dyna:schema.* dyna:scrape.* dyna:sqlite.* dyna:xml.* dyna:log.* dyna:dataframe.* dyna:html.* dyna:mathx.* dyna:args.* dyna:term.* dyna:config.* dyna:csv.* dyna:asn1.* dyna:imap.* dyna:smtp.* dyna:postgres.* dyna:redis.* dyna:http.* -- the runtime half of tests/types/**: every @ts-expect-error negative of the d.ts contract tests throws here, every tightened positive is accepted, so a declaration cannot drift from the runtime unseen
// Each check pairs with a line of tests/types/<m>/<m>_types.ts (tsc --strict, run by tools/dts-tsc.js); a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_runtime_probe");
import * as ml from "dyna:ml";
import * as ser from "dyna:serialize";
import * as wr from "dyna:webrtc";
import * as nn from "dyna:nn";
import * as db from "dyna:docdb";
import * as st from "dyna:structures";
import * as gr from "dyna:graph";
import * as px from "dyna:posix";
import * as uuid from "dyna:uuid";
import * as sv from "dyna:semver";
import * as uni from "dyna:unicode";
import * as otp from "dyna:otp";
import * as vd from "dyna:validate";
import * as url from "dyna:url";
import * as sch from "dyna:schema";
import * as sc from "dyna:scrape";
import * as sq from "dyna:sqlite";
import * as xml from "dyna:xml";
import * as log from "dyna:log";
import * as dfm from "dyna:dataframe";
import * as html from "dyna:html";
import * as mx from "dyna:mathx";
import * as args from "dyna:args";
import * as term from "dyna:term";
import * as cfg from "dyna:config";
import * as csv from "dyna:csv";
import * as asn1 from "dyna:asn1";
import * as imap from "dyna:imap";
import * as smtp from "dyna:smtp";
import * as pgm from "dyna:postgres";
import * as rds from "dyna:redis";
import * as net from "dyna:net";
import * as http from "dyna:http";
import * as file from "dyna:file";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
// ml
const lr = new ml.LinearRegression(); await lr.fit(X, y); const blob = lr.serialize();
await throws("deserialize DataView", () => ml.LinearRegression.deserialize(new DataView(blob.buffer.slice(blob.byteOffset, blob.byteOffset + blob.length))), TypeError);
await throws("deserialize string", () => ml.LinearRegression.deserialize("abc"), TypeError);
await throws("deserialize number[]", () => ml.LinearRegression.deserialize([1, 2]), TypeError);
await throws("deserialize null", () => ml.LinearRegression.deserialize(null), TypeError);
ok(ml.LinearRegression.deserialize(blob) instanceof ml.LinearRegression, "deserialize Uint8Array");
ok(ml.LinearRegression.deserialize(blob.buffer.slice(blob.byteOffset, blob.byteOffset + blob.length)) instanceof ml.LinearRegression, "deserialize ArrayBuffer");
const lru = new st.LRU(4); lru.set("a", 1);
await throws("LRU.deserialize DataView", () => st.LRU.deserialize(new DataView(new ArrayBuffer(48))), TypeError);
await throws("LRU.deserialize string", () => st.LRU.deserialize("x"), TypeError);
await throws("Graph.deserialize string", () => gr.Graph.deserialize("x"), TypeError);
const grid = { a: [1, 2], b: ["x"] };
const r = await ml.gridSearch((p) => { ok(typeof p.a === "number" && p.b === "x", "grid point shape"); return new ml.LinearRegression(); }, X, y, grid, { k: 2 });
ok([1, 2].includes(r.best.a) && r.best.b === "x" && Array.isArray(r.results) && r.results.length === 2 && typeof r.bestScore === "number", "SearchResult shape");
ok(r.results.every((e) => [1, 2].includes(e.params.a) && Array.isArray(e.scores) && typeof e.mean === "number"), "result entry shape");
const rr = await ml.randomSearch(() => new ml.LinearRegression(), X, y, { a: [1, 2] }, { nIter: 2, k: 2 }); ok(rr.results.length === 2, "randomSearch nIter 2");
await throws("grid empty list", () => ml.gridSearch(() => new ml.LinearRegression(), X, y, { a: [] }, { k: 2 }), TypeError);
await throws("grid non-array", () => ml.gridSearch(() => new ml.LinearRegression(), X, y, { a: 1 }, { k: 2 }), TypeError);
await throws("grid empty", () => ml.gridSearch(() => new ml.LinearRegression(), X, y, {}, { k: 2 }), TypeError);
await throws("factory undefined", () => ml.gridSearch(() => undefined, X, y, { a: [1] }, { k: 2 }), TypeError);
await throws("factory no fit", () => ml.crossValScore(() => ({ predict() { return [0]; } }), X, y, { k: 2 }), TypeError);
await throws("factory no predict", () => ml.crossValScore(() => ({ fit() {} }), X, y, { k: 2 }), TypeError);
await throws("predict Float64Array", () => ml.crossValScore(() => ({ fit() {}, predict(a) { return new Float64Array(a.length); } }), X, y, { k: 2 }), TypeError);
await throws("gridSearch unknown key zz", () => ml.gridSearch(() => new ml.LinearRegression(), X, y, { a: [1] }, { k: 2, zz: 1 }), TypeError);
await throws("crossValScore unknown key", () => ml.crossValScore(() => new ml.LinearRegression(), X, y, { k: 2, zz: 1 }), TypeError);
ok((await ml.crossValScore(() => new ml.LinearRegression(), X, y, { folds: 3, shuffle: true, seed: 1 })).length === 3, "folds+shuffle");
await throws("k 1", () => ml.crossValScore(() => new ml.LinearRegression(), X, y, { k: 1 }), RangeError);
let closes = 0; await ml.crossValScore(() => ({ fit() {}, predict(a) { return a.map(() => 0); }, close() { closes++; } }), X, y, { k: 2 }); ok(closes === 2, "close called per fold " + closes);
ok((await ml.crossValScore(() => ({ fit() {}, predict(a) { return a.map(() => 0); } }), X, y, { k: 2 })).length === 2, "no close ok");
ok((await ml.crossValScore(() => new ml.LinearRegression(), X, y, { k: 2 })).length === 2, "class estimator ok");
ok((await ml.crossValScore(() => new ml.LinearRegression(), X, y, { k: 2, scoring: async () => 1 })).length === 2, "async scoring ok");
// serialize
await throws("transfer view", () => ser.structuredClone({}, { transfer: [new Uint8Array(1)] }), Error);
await throws("transfer plain obj", () => ser.structuredClone({}, { transfer: [{}] }), Error);
await throws("transfer string", () => ser.structuredClone({}, { transfer: ["x"] }), TypeError);
{ const ab = new ArrayBuffer(4); ser.structuredClone({ ab }, { transfer: [ab] }); ok(ab.byteLength === 0, "AB transfer detaches"); }
{ const v = ser.BSONDecode(ser.BSONEncode({ n: 1, big: 5n, d: new Date(0), o: new ser.ObjectId(), arr: [1, "x"] })); ok(typeof v.n === "number" && typeof v.big === "bigint" && v.d instanceof Date && v.o instanceof ser.ObjectId && Array.isArray(v.arr), "BSONDecode value kinds"); }
await throws("BSONEncode array", () => ser.BSONEncode([1]), TypeError);
await throws("BSONEncode null", () => ser.BSONEncode(null), TypeError);
// webrtc
const pc = new wr.RTCPeerConnection(); const trk = pc.addTransceiver("audio").receiver.track;
ok(Object.keys(trk.getCapabilities()).length === 0 && Object.keys(trk.getConstraints()).length === 0, "empty caps/constraints");
ok(Object.keys(trk.getSettings()).join() === "deviceId" && typeof trk.getSettings().deviceId === "string", "settings deviceId only");
await throws("applyConstraints string", () => trk.applyConstraints("x"), TypeError);
await throws("applyConstraints number", () => trk.applyConstraints(5), TypeError);
await trk.applyConstraints(null); await trk.applyConstraints({ width: 1 }); await trk.applyConstraints();
ok((await pc.getStats()) instanceof Map && (await pc.getStats()).get("P").type === "peer-connection", "stats Map with P entry");
for (const [k, v] of await pc.getStats()) ok(k === v.id && typeof v.timestamp === "number" && ["string", "number", "boolean"].includes(typeof v.type === "string" ? "string" : "x") && Object.values(v).every((x) => ["string", "number", "boolean", "undefined"].includes(typeof x)), "stats entry " + k);
await throws("gen string", () => wr.RTCPeerConnection.generateCertificate("ECDSA"), Error);
await throws("gen ECDSA no curve", () => wr.RTCPeerConnection.generateCertificate({ name: "ECDSA" }), Error);
await throws("gen ECDSA P-384", () => wr.RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-384" }), Error);
await throws("gen empty obj", () => wr.RTCPeerConnection.generateCertificate({}), Error);
ok((await wr.RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256", expires: 1000 })) instanceof wr.RTCCertificate, "gen ECDSA ok");
ok((await wr.RTCPeerConnection.generateCertificate({ name: "ecdsa", namedCurve: "P-256" })) instanceof wr.RTCCertificate, "gen lowercase ok");
ok((await wr.RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: "SHA-256" })) instanceof wr.RTCCertificate, "gen RSA u8 ok");
ok((await wr.RTCPeerConnection.generateCertificate({ name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: 65537, hash: "SHA-256" })) instanceof wr.RTCCertificate, "gen RSA 65537 ok");
for (const [l, a] of [["RSA name only", { name: "RSASSA-PKCS1-v1_5" }], ["RSA lowercase + ignored fields", { name: "rsassa-pkcs1-v1_5", modulusLength: 2048, publicExponent: 3, hash: "SHA-1" }]]) ok((await wr.RTCPeerConnection.generateCertificate(a)) instanceof wr.RTCCertificate, "gen " + l);
pc.close();
// nn DynResource
for (const n of ["Tensor", "SafeTensors", "BertEncoder", "CrossEncoder"]) { const p = nn[n].prototype; ok(["close", "dispose", "closed"].every((k) => k in p) && Symbol.dispose in p, "nn." + n + " has the four DynResource members"); }
ok(!("dispose" in db.ChangeStream.prototype) && "close" in db.ChangeStream.prototype, "ChangeStream has no dispose (stays out of DynResource)");
// docdb
const d = new db.Database("p"); const c = d.collection("c"); c.insertOne({ tags: [1, 2], k: 10 });
await throws("$literal function", () => c.aggregate([{ $project: { l: { $literal: () => 1 } } }]), TypeError);
await throws("$literal symbol", () => c.aggregate([{ $project: { l: { $literal: Symbol("s") } } }]), TypeError);
ok((await c.aggregate([{ $project: { _id: 0, l: { $literal: { a: [1, "x", null, new Date(0), 5n] } } } }])).length === 1, "$literal object ok");
ok(JSON.stringify((await c.aggregate([{ $project: { _id: 0, m: { $map: { input: "$tags", as: "t", in: { $add: ["$$t", "$k"] } } } } }]))[0].m) === "[11,12]", "$map in sees root field");
// posix BufferSourceLike
await throws("posix.read string buffer", () => px.read(0, "x"), TypeError);

// ---- slice 3 ----
const te = new TextEncoder();
const kinds = (r) => r.map((x) => x === null ? "null" : x && x.constructor ? x.constructor.name : typeof x).join();
const sab4 = () => { const s = new SharedArrayBuffer(4); new Uint8Array(s).set([0x30, 0x03, 0x02, 0x01]); return s; };
// uuid
ok(typeof uuid.v4() === "string" && uuid.v4({ as: "bytes" }) instanceof Uint8Array && uuid.v4({ as: "bytes" }).length === 16 && uuid.v7({ as: "bytes" }).length === 16, "uuid as string|bytes");
await throws("uuid v4 as hex", () => uuid.v4({ as: "hex" }), TypeError);
await throws("uuid v4 unknown key", () => uuid.v4({ x: 1 }), TypeError);
await throws("uuid v8 no fill", () => uuid.v8({}), TypeError);
await throws("uuid v8 string fill", () => uuid.v8({ fill: "x" }), TypeError);
for (const [l, f] of [["u8", new Uint8Array(16)], ["ArrayBuffer", new ArrayBuffer(16)], ["DataView", new DataView(new ArrayBuffer(16))]]) ok(typeof uuid.v8({ fill: f }) === "string", "uuid v8 fill " + l);
await throws("uuid compare numbers", () => uuid.compare(1, 2), TypeError);
ok(uuid.compare(uuid.NIL, uuid.MAX) === -1, "uuid compare result");
await throws("uuid v5 numeric name", () => uuid.v5(uuid.NAMESPACE_DNS, 5), TypeError);
ok(uuid.v5(uuid.NAMESPACE_DNS, new Uint8Array(2)).length === 36 && uuid.v5(uuid.bytes(uuid.NAMESPACE_DNS), "a") === uuid.v5(uuid.NAMESPACE_DNS, "a"), "uuid v5 bytes name and bytes namespace");
await throws("uuid fromBytes string", () => uuid.fromBytes("x"), TypeError);
await throws("uuid ULID unknown opt", () => uuid.ULID(undefined, { z: 1 }), TypeError);
ok(uuid.ULID(1700000000000n).length === 26 && uuid.ULID(undefined, { monotonic: true }).length === 26, "uuid ULID bigint and monotonic");
ok(uuid.validate(5) === false, "uuid validate accepts any value");
// semver
await throws("semver parse number", () => sv.parse(1), TypeError);
await throws("semver compare numbers", () => sv.compare(1, 2), TypeError);
await throws("semver sort string", () => sv.sort("1.0.0"), TypeError);
await throws("semver maxSatisfying string", () => sv.maxSatisfying("1.0.0", "^1"), TypeError);
await throws("semver intersects number", () => sv.intersects(1, "1"), TypeError);
await throws("semver Range number", () => new sv.Range(5), TypeError);
for (const r of ["major", "minor", "patch", "premajor", "preminor", "prepatch", "prerelease", "release"]) ok(typeof sv.inc("1.2.3-a.1", r) === "string", "semver inc " + r);
await throws("unicode width number", () => uni.width(5), TypeError);
await throws("unicode width ambiguous 3", () => uni.width("a", { ambiguous: 3 }), RangeError);
await throws("unicode charWidth string", () => uni.charWidth("a"), RangeError);
await throws("unicode graphemes bytes", () => uni.graphemes(new Uint8Array(1)), TypeError);
await throws("unicode slice start text", () => uni.slice("abc", "x"), RangeError);
await throws("unicode truncate position", () => uni.truncate("abc", 2, { position: "left" }), RangeError);
await throws("unicode truncate without columns", () => uni.truncate("abc"), TypeError);
await throws("unicode pad align", () => uni.pad("a", 3, { align: "middle" }), RangeError);
await throws("unicode wrap bytes", () => uni.wrap(new Uint8Array(1), 3), TypeError);
ok(uni.width(new Uint8Array([97, 98])) === 2 && uni.width(new SharedArrayBuffer(2)) === 0 && uni.charWidth(0x41, { ambiguous: 2 }) === 1, "unicode byte views and options");
for (const r of ["pre", "Major", "", "build"]) await throws("semver inc " + JSON.stringify(r), () => sv.inc("1.2.3", r), TypeError);
ok(sv.inc("1.2.3", "prerelease", "beta") === "1.2.4-beta.0" && sv.diff("1.0.0", "2.0.0") === "major" && sv.diff("1.0.0", "1.0.0") === null, "semver inc identifier and diff");
ok(sv.intersects(new sv.Range("^1"), "1.x") === true && new sv.Range("^1 || ^2").setCount === 2, "semver Range forms");
// otp
const okey = new Uint8Array(20);
await throws("otp secret number", () => otp.HOTPGenerate(5, 0), TypeError);
await throws("otp secret array", () => otp.HOTPGenerate([1], 0), TypeError);
await throws("otp algo md5", () => otp.HOTPGenerate(okey, 0, { algo: "md5" }), TypeError);
await throws("otp unknown option", () => otp.HOTPGenerate(okey, 0, { x: 1 }), TypeError);
await throws("otp KeyURIBuild no account", () => otp.KeyURIBuild({ secret: okey }), TypeError);
ok(otp.HOTPGenerate("secret", 0) === otp.HOTPGenerate(te.encode("secret"), 0) && otp.HOTPGenerate(new ArrayBuffer(20), 0) === otp.HOTPGenerate(new DataView(new ArrayBuffer(20)), 0), "otp secret forms agree");
ok(otp.KeyURIParse(otp.KeyURIBuild({ secret: okey, account: "a@b", issuer: "I" })).secret instanceof Uint8Array, "otp KeyURIParse secret is Uint8Array");
// validate
await throws("validate IsEmail number", () => vd.IsEmail(5), TypeError);
await throws("validate IsURL null", () => vd.IsURL(null), TypeError);
await throws("validate IsJWT unknown option", () => vd.IsJWT("a", { x: 1 }), TypeError);
await throws("validate IsStrongPassword string minLength", () => vd.IsStrongPassword("x", { minLength: "8" }), TypeError);
await throws("validate IsStrongPassword unknown option", () => vd.IsStrongPassword("x", { z: 1 }), TypeError);
ok(vd.IsStrongPassword("Aa1!aaaa", { minLength: 8, minLower: 1, minUpper: 1, minDigits: 1, minSymbols: 1 }) === true, "validate IsStrongPassword options");
// url
await throws("url formEncode string", () => url.formEncode("x"), TypeError);
await throws("url formEncode null", () => url.formEncode(null), TypeError);
await throws("url formEncode symbol", () => url.formEncode({ a: Symbol("s") }), TypeError);
ok(url.formEncode({ a: 1, b: "x y", c: true, d: null, e: undefined, f: 2n }) === "a=1&b=x+y&c=true&d=null&f=2", "url formEncode scalars (undefined skipped)");
ok(JSON.stringify(url.formDecode("a=1&a=2&b=%20")) === '{"a":"2","b":" "}', "url formDecode last wins");
// schema
for (const [l, v] of [["number", 5], ["null", null], ["undefined", undefined], ["array", []]]) await throws("schema compile " + l, () => sch.Schema.compile(v), TypeError);
await throws("schema compile bad JSON text", () => sch.Schema.compile("x"), SyntaxError);
ok(sch.Schema.compile(true).validate(1).valid && !sch.Schema.compile(false).validate(1).valid && !sch.Schema.compile('{"type":"number"}').validate("x").valid && sch.Schema.compile({ type: "string" }).validate("x").valid, "schema compile object|boolean|JSON text");
for (const [l, v] of [["string", "x"], ["null", null], ["array", []]]) await throws("schema resources " + l, () => sch.Schema.compile({}, { resources: v }), TypeError);
await throws("schema resource number", () => sch.Schema.compile({ $ref: "http://x/a" }, { resources: { "http://x/a": 5 } }), TypeError);
await throws("schema resource JSON text", () => sch.Schema.compile({ $ref: "http://x/a" }, { resources: { "http://x/a": '{"type":"number"}' } }), TypeError);
ok(sch.Schema.compile({ $ref: "http://x/a" }, { resources: { "http://x/a": { type: "number" } } }).validate(1).valid && sch.Schema.compile({ $ref: "http://x/a" }, { resources: { "http://x/a": true } }).validate(1).valid, "schema resources object|boolean");
await throws("schema formats strict", () => sch.Schema.compile({}, { formats: "strict" }), Error);
ok(sch.Schema.validate(sch.Schema.compile({ type: "number" }), 1).valid && sch.Schema.validate({ type: "number" }, 1).valid, "schema validate compiled|source");
ok(sch.Schema.compile(sch.Schema.compile({ type: "number" })).validate(1).valid, "schema compile accepts a compiled schema");
ok(sch.Schema.validate(true, 1).valid && !sch.Schema.validate(false, 1).valid && sch.Schema.validate('{"type":"number"}', 1).valid && !sch.Schema.validate('{"type":"number"}', "x").valid, "schema validate boolean|JSON text");
for (const [l, v] of [["number", 5], ["null", null], ["undefined", undefined], ["array", []]]) await throws("schema validate " + l, () => sch.Schema.validate(v, 1), TypeError);
await throws("schema validate bad JSON text", () => sch.Schema.validate("x", 1), SyntaxError);
// scrape
{
    const root = html.HTMLParse("<div><a href='/x'>hi</a><p class=n>42</p><p class=n>7</p><i>{\"j\":1}</i></div>");
    const Sel = (s) => new html.Selector(s);
    const X1 = (spec) => new sc.Extractor(spec, { text: html.HTMLText });
    await throws("scrape sel string", () => X1({ a: { sel: "a" } }), TypeError);
    await throws("scrape field string", () => X1({ a: "a" }), TypeError);
    await throws("scrape as boolean", () => X1({ a: { sel: Sel("a"), as: "boolean" } }), TypeError);
    await throws("scrape unknown field key", () => X1({ a: { sel: Sel("a"), foo: 1 } }), TypeError);
    await throws("scrape spec string", () => new sc.Extractor("x"), TypeError);
    const r1 = X1({ title: { sel: Sel("a"), required: true, trim: true }, n: { sel: Sel(".n"), as: "number" }, all: { sel: Sel(".n"), all: true }, alln: { sel: Sel(".n"), all: true, as: "number" }, u: { sel: Sel("a"), attr: "href", as: "url" }, j: { sel: Sel("i"), as: "json" }, d: { sel: Sel("zz"), default: { x: [1, null, "s"] } }, miss: { sel: Sel("zz") } }).run(root, { base: "http://h/" });
    ok(r1.ok === true && r1.value.title === "hi" && r1.value.n === 42 && JSON.stringify(r1.value.all) === '["42","7"]' && JSON.stringify(r1.value.alln) === "[42,7]" && r1.value.u === "http://h/x" && r1.value.j.j === 1 && JSON.stringify(r1.value.d) === '{"x":[1,null,"s"]}' && r1.value.miss === undefined && r1.missing.length === 0, "scrape value kinds " + JSON.stringify(r1));
    const r2 = X1({ miss: { sel: Sel("zz"), required: true }, ok: { sel: Sel("a") } }).run(root);
    ok(r2.ok === false && r2.missing.join() === "miss" && r2.value.ok === "hi", "scrape required missing");
    ok(X1({ a: { sel: Sel("a"), as: "number" } }).run(root).value.a === undefined, "scrape failed coercion yields undefined");
}
// sqlite
{
    const d = new sq.SQLite(":memory:");
    d.exec("create table t(a integer, b text, c real, d blob, e)"); d.exec("insert into t values (1,'x',1.5,x'0102',null)");
    const row = d.query("select * from t")[0];
    ok(kinds([row.a, row.b, row.c, row.d, row.e]) === "Number,String,Number,Uint8Array,null", "sqlite value kinds " + kinds([row.a, row.b, row.c, row.d, row.e]));
    ok(JSON.stringify(d.query("select 1 as a, 2 as a")) === '[{"a":2}]', "sqlite duplicate column keeps the last");
    d.close();
    const bg = new sq.SQLite(":memory:", { bigint: true }); bg.exec("create table t(a integer)"); bg.exec("insert into t values (9007199254740993)");
    ok(typeof bg.query("select a from t")[0].a === "bigint", "sqlite bigint option"); bg.close();
}
// xml
{
    const x = (s) => xml.XMLToObject(xml.XMLParse(s));
    ok(JSON.stringify(x("<r a='1'><b>t</b><b>u</b><c><d>1</d></c>text</r>")) === '{"r":{"@a":"1","b":["t","u"],"c":{"d":"1"},"#text":"text"}}', "xml XMLToObject attrs/repeat/#text");
    ok(JSON.stringify(x("<r/>")) === '{"r":{}}' && JSON.stringify(x("<r>hello</r>")) === '{"r":"hello"}' && JSON.stringify(x("<r a='1' b='2'/>")) === '{"r":{"@a":"1","@b":"2"}}', "xml XMLToObject empty/text/attrs-only");
    ok(JSON.stringify(x("<r a='1'>x<b/><b>y</b></r>")) === '{"r":{"@a":"1","b":[{},"y"],"#text":"x"}}', "xml XMLToObject mixed array of object|string");
    await throws("xml XMLToObject string", () => xml.XMLToObject("x"), TypeError);
    await throws("xml XMLToObject plain object", () => xml.XMLToObject({}), TypeError);
}
// log
{
    const lines = [];
    const lg = new log.Logger({ dest: (l) => lines.push(l), timestamp: false, base: { svc: "a", n: 1, tags: ["x"], nested: { ok: true, none: null }, f: () => 1, big: 1n } });
    lg.info("m");
    ok(lines[0] === '{"level":"info","svc":"a","n":1,"tags":["x"],"nested":{"ok":true,"none":null},"f":null,"big":null,"msg":"m"}\n', "log base JSON kinds " + lines[0]);
    lines.length = 0;
    new log.Logger({ dest: (l) => lines.push(l), timestamp: false, base: { when: new Date(0) } }).info("m");
    ok(lines[0] === '{"level":"info","when":{},"msg":"m"}\n', "log Date field prints {} (not ISO)");
    lines.length = 0;
    const ch = lg.child({ id: 1, tags: ["a"] }, { level: "warn" });
    ch.info("dropped"); ch.warn("w");
    ok(lines.length === 1 && lines[0].includes("\"id\":1") && lines[0].includes("\"tags\":[\"a\"]"), "log child fields and level " + lines[0]);
    await throws("log unknown level", () => new log.Logger({ level: "loud" }), RangeError);
    await throws("log ctor unknown key", () => new log.Logger({ nope: 1 }), TypeError);
    await throws("log child unknown option", () => lg.child({}, { fields: 1 }), TypeError);
    lg.close?.();
}
// dataframe
{
    const f = new dfm.DataFrame({ a: new Float64Array([1]) });
    ok(JSON.stringify(f.FROM_RECORDS([{ a: 1, b: "x" }, { a: 2, b: "y" }]).TO_RECORDS()) === '[{"a":1,"b":"x"},{"a":2,"b":"y"}]', "dataframe FROM_RECORDS numeric+string columns");
    ok(JSON.stringify(f.FROM_RECORDS([{ a: 1, b: true, c: null, d: undefined, e: 2n }]).TO_RECORDS()) === '[{"a":1,"b":"true","c":"null","d":null,"e":"2"}]', "dataframe FROM_RECORDS scalar coercion");
    ok(JSON.stringify(f.FROM_RECORDS([{ a: 1 }, { a: undefined }, { a: NaN }]).TO_RECORDS()) === '[{"a":1},{"a":null},{"a":null}]', "dataframe numeric column keeps undefined/NaN as null");
    ok(JSON.stringify(f.FROM_RECORDS([{ a: 1 }, { a: "x" }]).TO_RECORDS()) === '[{"a":"1"},{"a":"x"}]', "dataframe mixed column is string");
    await throws("dataframe FROM_RECORDS object", () => f.FROM_RECORDS({ a: 1 }), TypeError);
    await throws("dataframe FROM_RECORDS array row", () => f.FROM_RECORDS([[1, 2]]), TypeError);
    await throws("dataframe FROM_RECORDS zero rows", () => f.FROM_RECORDS([]), RangeError);
}
// html Sanitizer allow
{
    const s1 = new html.Sanitizer({ allow: { a: ["href"], b: true, i: false, p: [] } });
    ok(s1.clean("<a href='x' id=1>l</a><b class=z>b</b><i>i</i><p>p</p>") === '<a href="x">l</a><b>b</b><i>i</i><p>p</p>', "html allow array|boolean");
    await throws("html allow string", () => new html.Sanitizer({ allow: "x" }), TypeError);
    await throws("html allow null", () => new html.Sanitizer({ allow: null }), TypeError);
}
// mathx
{
    const A = (...a) => new mx.NDArray(...a);
    ok(JSON.stringify([A([1, 2, 3]).toArray(), A([[1, 2], [3, 4]]).toArray(), A(5).toArray()]) === "[[1,2,3],[[1,2],[3,4]],5]", "mathx toArray number nesting");
    ok(JSON.stringify([A(new Uint8Array([1, 0]), [2], { dtype: "bool" }).toArray(), A(new Uint8Array([1]), [], { dtype: "bool" }).toArray()]) === "[[true,false],true]", "mathx toArray bool and 0-d bool");
    ok(JSON.stringify(A(new Float64Array(0), [0]).toArray()) === "[]", "mathx toArray empty");
}
// args
{
    const c = new args.Command({ name: "t", options: [{ name: "bool", short: "b" }, { name: "str", short: "s", type: "string" }, { name: "num", short: "n", type: "int" }, { name: "vs", short: "v", type: "list" }], positionals: [{ name: "f" }] });
    const r = c.parse(["-b", "-s", "x", "-n", "3", "-v", "a", "-v", "b", "file"]);
    ok(r.options.bool === true && r.options.str === "x" && r.options.num === 3 && JSON.stringify(r.options.vs) === '["a","b"]' && r.positionals.f === "file" && r.action === "run", "args option value kinds " + JSON.stringify(r));
    await throws("args unknown option", () => c.parse(["--zzz"]), args.ArgsError);
    await throws("args spec not an object", () => new args.Command("t"), TypeError);
}
// config
await throws("toml null", () => cfg.TOML.stringify({ a: null }), TypeError);
await throws("toml undefined", () => cfg.TOML.stringify({ a: undefined }), TypeError);
await throws("toml symbol", () => cfg.TOML.stringify({ a: Symbol("s") }), TypeError);
await throws("toml array root", () => cfg.TOML.stringify([1]), TypeError);
await throws("toml string root", () => cfg.TOML.stringify("x"), TypeError);
ok(cfg.TOML.stringify({ big: 1n, arr: [{ x: 1 }, { x: 2 }], nested: { n: [[1], [2]] } }) === "\nbig = 1\narr = [{x = 1}, {x = 2}]\nnested = {n = [[1], [2]]}", "toml stringify bigint/array of tables/nested arrays");
for (const [l, v] of [["null", null], ["array", [1]], ["nested", { k: { z: 1 } }], ["bigint", 1n], ["undefined", undefined]]) await throws("ini value " + l, () => cfg.INI.stringify({ a: v }), TypeError);
await throws("ini string root", () => cfg.INI.stringify("x"), TypeError);
await throws("ini nested two levels", () => cfg.INI.stringify({ s: { k: { z: 1 } } }), TypeError);
ok(cfg.INI.stringify({ a: 1, b: "x", c: true, s: { k: "v", n: 2 } }) === "a = 1\nb = x\nc = true\n\n[s]\nk = v\nn = 2\n", "ini stringify scalars and one section level");
ok(cfg.Env.parse(cfg.Env.stringify({ A: "1", B: "x y" })).B === "x y", "env round trip is string -> string");
// csv
{
    ok(csv.stringify([[1, "a", true, null, undefined, 2n]]) === "1,a,true,null,,2\n", "csv positional scalars");
    ok(csv.stringify([{ a: 1, b: "x", c: true, d: null, e: undefined, f: 3n }]) === "a,b,c,d,e,f\n1,x,true,null,,3\n", "csv record scalars");
    await throws("csv stringify string", () => csv.stringify("x"), TypeError);
    await throws("csv stringify symbol", () => csv.stringify([{ a: Symbol("s") }]), TypeError);
    await throws("csv mixed forms", () => csv.stringify([["a"], { a: 1 }]), TypeError);
    const dir = file.makeTempDir("types3csv");
    try {
        const cf = new csv.CSVFile(new file.Path(dir + "/a.csv")); cf.create({ headers: ["a", "b"] });
        ok(cf.addRow({ rows: [{ a: 1, b: true }, { a: null, b: undefined }, { a: 2n, b: "x" }] }).added === 3 && cf.addRow({ rows: [[1, "x", false, null]] }).added === 1 && cf.addRow([5, "y", undefined]).added === 1, "csv addRow scalars");
        await throws("csv addRow symbol", () => cf.addRow({ rows: [{ a: Symbol("s") }] }), TypeError);
    } finally { file.removeAll(dir); }
    const bytes = te.encode("a,b\n1,2\n");
    for (const [l, v] of [["string", "a,b\n1,2\n"], ["Uint8Array", bytes], ["Int8Array", new Int8Array(bytes.buffer.slice(0))], ["Uint16Array", new Uint16Array(2)], ["ArrayBuffer", bytes.buffer.slice(0)], ["SharedArrayBuffer", (() => { const s = new SharedArrayBuffer(8); new Uint8Array(s).set(bytes.subarray(0, 8)); return s; })()]]) { let o = false; try { csv.index(v); o = true; } catch (e) {} ok(o, "csv.index accepts " + l); }
    for (const [l, v] of [["DataView", new DataView(bytes.buffer)], ["number", 5], ["Array", [1]]]) await throws("csv.index " + l, () => csv.index(v), TypeError);
}
// asn1
{
    const enc = asn1.ASN1.encode(asn1.ASN1.seq([asn1.ASN1.int(5), asn1.ASN1.bool(true)]));
    const ab = enc.buffer.slice(enc.byteOffset, enc.byteOffset + enc.length);
    const same = (n) => n.tag === 16 && n.value.length === 2 && n.value[0].value === 5;
    for (const [l, v] of [["Uint8Array", enc], ["ArrayBuffer", ab], ["DataView", new DataView(ab)], ["Int8Array", new Int8Array(ab)], ["Uint8ClampedArray", new Uint8ClampedArray(ab)], ["SharedArrayBuffer", (() => { const s = new SharedArrayBuffer(enc.length); new Uint8Array(s).set(enc); return s; })()]]) ok(same(asn1.ASN1.decode(v)), "asn1.decode accepts " + l);
    for (const [l, v] of [["Float64Array", new Float64Array(2)], ["string", "30 00"], ["Array", [0x30, 0]]]) await throws("asn1.decode " + l, () => asn1.ASN1.decode(v), TypeError);
}
// RawBytesLike consumers that need a peer: imap, smtp, postgres (argument checks run before any connection)
{
    const cands = [["u8", new Uint8Array(4)], ["Int16Array", new Int16Array(2)], ["Float64Array", new Float64Array(1)], ["ArrayBuffer", new ArrayBuffer(4)], ["SharedArrayBuffer", new SharedArrayBuffer(4)], ["string", "x"]];
    const bad = [["DataView", new DataView(new ArrayBuffer(4))], ["number", 5], ["null", null]];
    const im = new imap.ImapClient({ host: "127.0.0.1", port: 1, tls: "none" });
    for (const [l, v] of cands) { let o = false; try { im.append("INBOX", v).catch(() => {}); o = true; } catch (e) {} ok(o, "imap.append accepts " + l); }
    for (const [l, v] of bad) await throws("imap.append " + l, () => im.append("INBOX", v), TypeError);
    im.close();
    const sm = new smtp.SmtpClient({ host: "127.0.0.1", port: 1, tls: "none" });
    for (const [l, v] of cands) { let o = false; try { sm.send({ from: "a@b.c", to: "d@e.f", data: v }).catch(() => {}); o = true; } catch (e) {} ok(o, "smtp.send data accepts " + l); }
    for (const [l, v] of bad) await throws("smtp.send data " + l, () => sm.send({ from: "a@b.c", to: "d@e.f", data: v }), TypeError);
    sm.close();
    const pgc = new pgm.PostgreSQL({ host: "127.0.0.1", port: 1 });
    for (const [l, v] of cands) { let o = false; try { pgc.copyFrom("COPY t FROM STDIN", v).catch(() => {}); o = true; } catch (e) {} ok(o, "postgres.copyFrom accepts " + l); }
    for (const [l, v] of bad.slice(0, 2)) await throws("postgres.copyFrom " + l, () => pgc.copyFrom("COPY t FROM STDIN", v), TypeError);
    pgc.close();
}
// redis: wire bytes through a fake server
{
    const got = [];
    const srv = new net.TCPServer({ port: 0 });
    srv.start({ data: (c, b) => { got.push(new TextDecoder().decode(b)); c.write(te.encode("+OK\r\n")); } });
    const rd = new rds.Redis({ host: "127.0.0.1", port: srv.port });
    const ab = new Uint8Array([65, 66]).buffer, sab = new SharedArrayBuffer(2); new Uint8Array(sab).set([67, 68]);
    const wire = async (v) => { await rd.command("PING", v); return got.pop(); };
    const frame = (s) => "*2\r\n$4\r\nPING\r\n$" + s.length + "\r\n" + s + "\r\n";
    try {
        await rd.command("PING", "warm"); got.length = 0;
        for (const [l, v, s] of [["string", "x", "x"], ["number", 5, "5"], ["bigint", 7n, "7"], ["Uint8Array", new Uint8Array([65]), "A"], ["Int16Array", new Int16Array([0x4141]), "AA"], ["DataView", new DataView(ab), "AB"], ["ArrayBuffer", ab, "AB"], ["SharedArrayBuffer", sab, "CD"]]) ok((await wire(v)) === frame(s), "redis argument " + l);
        await throws("redis symbol argument", () => rd.command("PING", Symbol("s")), TypeError);
        await throws("redis pipeline symbol", () => rd.pipeline([["PING", Symbol("s")]]), TypeError);
        await rd.pipeline([["PING", new DataView(ab)]]); ok(got.pop() === frame("AB"), "redis pipeline DataView");
    } finally { rd.close(); srv.close(); }
}
// MIME / query maps
ok(JSON.stringify(http.ContentTypeParse('text/html; Charset="UTF-8"; Boundary=x').parameters) === '{"charset":"UTF-8","boundary":"x"}', "http ContentTypeParse lowercases parameter names");
ok(JSON.stringify(cfg.Env.parse("A=1\nB='x y'")) === '{"A":"1","B":"x y"}', "env parse string map");
// http upload handler return
{
    const dir = file.makeTempDir("types3up");
    const app = new http.App({ port: 0 });
    let mode = "obj";
    app.upload("/upsync", { dir: new file.Path(dir), maxFileSize: 4096, allow: ["text/plain"] }, (saved, meta) => mode === "promise" ? Promise.resolve({ p: 1 }) : mode === "obj" ? { ok: 1, size: meta.size, tags: ["a"] } : mode === "arr" ? [1, 2] : undefined);
    app.start();
    try {
        const post = async (p) => (await fetch("http://127.0.0.1:" + app.port + p, { method: "POST", headers: { "content-type": "text/plain" }, body: "hello" })).text();
        for (const [m, want] of [["obj", '{"ok":1,"size":5,"tags":["a"]}'], ["arr", "[1,2]"], ["promise", '{"p":1}']]) { mode = m; const got = await post("/upsync"); ok(got === want, "http upload handler returning " + m + " replies " + got); }
        mode = "none"; ok(/^\{"ok":true,"id":"[^"]+"\}$/.test(await post("/upsync")), "http upload handler returning undefined replies {ok,id}");
    } finally { app.close(); file.removeAll(dir); }
}
// ml predict shapes
{
    const Xp = [[1, 0], [2, 1], [3, 0], [4, 1], [5, 0], [6, 1], [7, 0], [8, 1]], yc = [0, 1, 0, 1, 0, 1, 0, 1], yr = [1, 2, 3, 4, 5, 6, 7, 8];
    const regs = new Set(["LinearRegression", "DecisionTreeRegressor", "RandomForestRegressor", "GradientBoostingRegressor", "XGBRegressor", "KNRegressor"]);
    const names = ["LinearRegression", "LogisticRegression", "SVC", "GaussianNB", "DecisionTreeClassifier", "DecisionTreeRegressor", "RandomForestClassifier", "RandomForestRegressor", "GradientBoostingRegressor", "GradientBoostingClassifier", "XGBRegressor", "XGBClassifier", "KNClassifier", "KNRegressor"];
    let seen = 0;
    for (const n of names) {
        const m = new ml[n]();
        await m.fit(Xp, regs.has(n) ? yr : yc);
        const flat = new Float64Array(Xp.flat());
        const a = await m.predict(Xp), b = await m.predict(Xp, undefined, undefined, { as: "f64" }), c = await m.predict(Xp, undefined, undefined, { as: undefined }), d = await m.predict(flat, 8, 2, { as: "f64" }), e = await m.predict(flat, 8, 2);
        ok(Array.isArray(a) && b instanceof Float64Array && Array.isArray(c) && d instanceof Float64Array && Array.isArray(e) && a.length === 8 && b.length === 8, "ml predict shapes " + n);
        await throws("ml predict as f32 " + n, () => m.predict(Xp, undefined, undefined, { as: "f32" }), TypeError);
        m.close(); seen++;
    }
    for (const [n, mk] of [["KMeans", () => new ml.KMeans(2, 1)], ["GaussianMixture", () => new ml.GaussianMixture(2, { seed: 1 })]]) {
        const m = mk();
        await m.fit(Xp);
        const flat = new Float64Array(Xp.flat());
        const a = await m.predict(Xp), b = await m.predict(Xp, undefined, undefined, { as: "f64" }), c = await m.predict(flat, 8, 2, { as: undefined }), d = await m.predict(flat, 8, 2, { as: "f64" });
        ok(Array.isArray(a) && b instanceof Float64Array && Array.isArray(c) && d instanceof Float64Array && a.length === 8 && b.length === 8, "ml predict shapes " + n);
        await throws("ml predict as f32 " + n, () => m.predict(Xp, undefined, undefined, { as: "f32" }), TypeError);
        m.close(); seen++;
    }
    ok(seen === 16, "ml predict overloads probed on 16 classes");
}
await throws("term sgr unknown style key", () => term.ansi.sgr({ bogus: true }));
await throws("term sgr depth 3", () => term.ansi.sgr({}, { depth: 3 }), RangeError);
await throws("term cursorMove direction", () => term.ansi.cursorMove("sideways", 1), TypeError);
await throws("term cursorTo string row", () => term.ansi.cursorTo("1", 1), TypeError);
await throws("term mode object", () => term.ansi.mode({}, true), TypeError);
await throws("term parse number", () => term.vtparse.parse(5), TypeError);
await throws("term parse maxOsc string", () => term.vtparse.parse("x", { maxOsc: "16" }), TypeError);
await throws("term lineedit unknown option", () => new term.lineedit.Editor({ bogus: true }), TypeError);
await throws("term lineedit mode", () => new term.lineedit.Editor({ mode: "nano" }), RangeError);
await throws("term lineedit maxBytes string", () => new term.lineedit.Editor({ maxBytes: "5" }), TypeError);
await throws("term lineedit bind command", () => new term.lineedit.Editor().bind("C-a", "nope"), RangeError);
await throws("term lineedit insert number", () => new term.lineedit.Editor().insert(5), TypeError);
await throws("term lineedit render string", () => new term.lineedit.Editor().render("5"), TypeError);
{ const le = new term.lineedit.Editor({ mode: "vi", multiline: true, maxBytes: 4096, history: { max: 10, dedupe: "all" }, complete: (b, a) => [b + a] }); ok((le.key("C-a") | le.insert("x") | le.paste("y") | le.set("abc", 1)) >= 0 && le.render(80, { promptWidth: 2, rows: 3 }).lines.length === 1, "term lineedit positive"); le.close(); }
ok(term.ansi.sgr({ fg: "#ff0000", bg: [1, 2, 3], underline: "curly", bold: true }, { depth: 8, colon: true }).length > 3, "term sgr positive");
ok(term.vtparse.parse(new Uint8Array(4), { c1: false, maxOsc: 64 }).length === 4, "term parse positive");
await throws("term grid put x string", () => new term.grid.Grid(2, 2).put("0", 0, "x"), TypeError);
await throws("term grid render cursor show", () => new term.grid.Screen(2, 2).render(new term.grid.Grid(2, 2), { cursor: "show" }), TypeError);
await throws("term prompt text without message", () => term.prompt.text({}), TypeError);
await throws("term prompt text unknown option", () => term.prompt.text({ message: "m", bogus: 1 }), TypeError);
await throws("term prompt select choices string", () => term.prompt.select({ message: "m", choices: "abc" }), TypeError);
await throws("term prompt number min string", () => term.prompt.number({ message: "m", min: "1" }), TypeError);
await throws("term prompt List labels string", () => new term.prompt.List("a"), TypeError);
await throws("term a11y set number", () => term.a11y.set(1), TypeError);
await throws("term prompt fuzzy items string", () => term.prompt.fuzzy("a", "abc"), TypeError);
{ const pl = new term.prompt.List(["a", "b"], { multiple: true }); ok(pl.setQuery("b") === 1 && term.prompt.fuzzy("ab", ["abc", "xyz"]).length === 1 && pl.render(20, 3).lines.length === 1, "term prompt positive"); }
await throws("term grid render not a grid", () => new term.grid.Screen(2, 2).render("x"), TypeError);
await throws("term format wrap without width", () => term.format.wrap("a"), TypeError);
await throws("term format node without label", () => term.format.tree({ children: [] }), TypeError);
await throws("term format box border", () => term.format.box("x", { border: "simple" }), RangeError);
{ const f = term.format; ok(f.wrap("a b", 10, { align: "justify", algorithm: "optimal", hard: false, indent: 1, hangingIndent: 2 })[0] === " a b" && f.box("x", { title: "t", width: 20, padding: 0, border: "double", align: "center", a11y: false }).startsWith("╔") && f.tree([{ label: "a", children: ["b"], style: { bold: true } }], { guides: "ascii", width: 20, overflow: "truncate", maxDepth: 3, a11y: false }).endsWith("`-- b\n"), "term format block positive"); }
await throws("term format boolean cell", () => term.format.table([[true]]), TypeError);
await throws("term format border name", () => term.format.table([["a"]], { border: "dotted" }), RangeError);
await throws("term format csv option", () => term.format.table([["a"]], { format: "csv" }), TypeError);
await throws("term format bar without total", () => new term.format.ProgressBar({}), TypeError);
await throws("term format bar value string", () => new term.format.ProgressBar({ total: 1 }).update("1"), TypeError);
{ const t = term.format.table([["a", 1, { text: "x", style: { fg: 1 } }]], { head: ["k", "n", { text: "s" }], border: "rounded", width: 40, overflow: "truncate", columns: [{ minWidth: 2, align: "center" }], a11y: false }); const b = new term.format.ProgressBar({ total: 3, label: "x", unicode: true, a11y: false }); ok(t.includes("╭") && term.format.table({ count: 10, row: (i) => [i] }, { offset: 2, limit: 3, a11y: false }) === "2\n3\n4\n" && typeof b.update(1) === "string" && new term.format.StatusLine({ width: 10, a11y: true, interval: 0, clock: () => 0 }).set("x") === "x\n", "term format positive"); }
await throws("term layout justify left", () => term.layout.solve({ justify: "left" }, { width: 5, height: 5 }), TypeError);
await throws("term layout width percent string", () => term.layout.solve({ children: [{ width: "50%" }] }, { width: 5, height: 5 }), TypeError);
ok(new term.grid.Screen(2, 1).render(new term.grid.Grid(2, 1), { sync: true, cursor: { x: 1, y: 0 }, profile: { depth: 8 } }).length > 3, "term grid positive");
ok(term.layout.solve({ direction: "column", gap: 1, children: [{ height: 3 }, { height: { fill: 2, min: 1, max: 10 }, border: ["top", "left"], padding: [0, 1, 0, 1] }, { height: { ratio: [1, 3] } }] }, { width: 80, height: 24 }).children.length === 3, "term layout positive");
await throws("term image format bgra", () => term.image.sixel({ width: 2, height: 2, data: new Uint8Array(16), format: "bgra" }), TypeError);
await throws("term image method x", () => term.image.sixel({ width: 2, height: 2, data: new Uint8Array(16) }, { method: "x" }), TypeError);
await throws("term image mode sextant", () => term.image.cells({ width: 2, height: 2, data: new Uint8Array(16) }, { mode: "sextant" }), TypeError);
await throws("term image bytes as image", () => term.image.sixel(new Uint8Array(16)), TypeError);
await throws("term image terminator esc", () => term.image.iterm2(new Uint8Array(40), { terminator: "esc" }), TypeError);
ok(term.image.sixel({ width: 2, height: 2, data: new Uint8Array(16) }, { colors: 16, method: "median", dither: "floyd" }).startsWith("\x1bP"), "term image positive");
print("test_types_runtime_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
