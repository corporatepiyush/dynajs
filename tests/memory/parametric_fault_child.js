// Child of test_modules_parametric_worst_case.js: runs one module's calls with the fault window armed; arg is the module name.
import { arm, disarm } from "../lib/faultalloc.js";
import { Bytes } from "dyna:bytes";
import * as E from "dyna:encoding";
import * as C from "dyna:csv";
import * as Y from "dyna:yaml";
import * as X from "dyna:xml";
import * as S from "dyna:semver";
import * as H from "dyna:hash";
import * as Z from "dyna:compress";
import * as CFG from "dyna:config";
import * as T from "dyna:time";
import * as J from "dyna:json";

const data = new Uint8Array(70000).map((_, i) => (i * 31) & 255);
const text = "a,b,c\n" + "1,x,\"y\"\n".repeat(3000);
const JOBS = {
    bytes: () => [new Bytes(data).indexOf(new Bytes(data).slice(60000, 60040).array), Bytes.concat(data, data).length],
    encoding: () => [E.base64Decode(E.base64Encode(data)), E.json5Parse("{a:[1,'x',{b:2}]}"), new E.JSONPath("$..a").all({ a: { a: 1 } }), E.qrEncode("hello")],
    csv: () => [C.parse(text), C.index(text).column(1, "dict"), C.parseDataFrame(text)],
    yaml: () => [Y.parse(Y.stringify({ a: Array.from({ length: 500 }, (_, i) => ({ i, s: "x" + i })) }))],
    xml: () => [X.xmlParse("<r>" + "<a k='v'>t&amp;</a>".repeat(500) + "</r>")],
    semver: () => [S.parse("1.2.3-a.b+c"), new S.Range("^1.2 || >=3 <4")],
    hash: () => [new H.Hasher("sha256").update(data), H.sha256(data)],
    compress: () => [Z.gunzip?.(Z.gzip(data))],
    config: () => [CFG.TOML.parse("[a]\nb = [1,2,3]\n".repeat(1)), CFG.INI.parse("[s]\nk=v\n".repeat(300))],
    time: () => [new T.Format("2006-01-02").format(0), T.RRule.fromString("FREQ=DAILY;COUNT=500", { dtstart: 0 }).all()],
    json: () => [J.Patch.apply({ a: [1] }, [{ op: "add", path: "/a/-", value: { b: 2 } }]), J.Ndjson.parse("{\"a\":1}\n".repeat(500))],
};

const job = JOBS[scriptArgs[1]];
job();
let failed = null;
arm();
try { job(); } catch (e) { failed = e; }
disarm();
if (failed && !(failed instanceof Error || failed === null)) throw failed;
globalThis.gc?.();
job();
console.log("OK");
