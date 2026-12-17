// covers: contract dyna:uuid.* dyna:decimal.* dyna:schema.* dyna:matcher.* dyna:url.* dyna:crypto.* dyna:compress.* dyna:dataframe.* dyna:simd.* dyna:ai.* dyna:bench.* dyna:csv.* dyna:structures.*
// An option key holding a NUL byte is an unknown option: it is never read as the prefix before the NUL.
import * as uuid from "dyna:uuid";
import * as decimal from "dyna:decimal";
import * as schema from "dyna:schema";
import * as matcher from "dyna:matcher";
import * as url from "dyna:url";
import * as crypto from "dyna:crypto";
import * as compress from "dyna:compress";
import * as df from "dyna:dataframe";
import * as simd from "dyna:simd";
import * as ai from "dyna:ai";
import * as csv from "dyna:csv";
import * as structures from "dyna:structures";
import { bench } from "dyna:bench";
import { suite } from "../lib/kit.js";

const t = suite("test_api_nul_option_keys");
const frame = () => new df.DataFrame({ a: new Float64Array([2, 1]) });
const cases = [
    ["uuid.v7", /unknown option "as/, () => uuid.v7({ "as\0zz": "bytes" })],
    ["Decimal.add", /unknown option "precision\\x00zz"/, () => new decimal.Decimal("1.5").add("1", { "precision\0zz": 2 })],
    ["Money.fromString", /unknown option "minorDigits\\x00x"/, () => decimal.Money.fromString("1", "USD", { "minorDigits\0x": 2 })],
    ["Schema.compile", /unknown option "formats\\x00zz"/, () => schema.Schema.compile(true, { "formats\0zz": "annotation" })],
    ["UnifiedDiff", /unknown option "context\\x00zz"/, () => matcher.UnifiedDiff("a", "b", { "context\0zz": 1 })],
    ["SmithWaterman", /unknown option "match\\x00zz"/, () => matcher.SmithWaterman("a", "b", { "match\0zz": 1 })],
    ["matchSpansInto", /unknown option "longestOnly\\x00z"/, () => new matcher.MultiMatcher(["a"]).matchSpansInto(new Uint8Array(1),
        new Int32Array(1), new Int32Array(1), new Int32Array(1), { "longestOnly\0z": true })],
    ["domainToASCII", /unknown option "strict\\x00zz"/, () => url.domainToASCII("a.com", { "strict\0zz": true })],
    ["TextDecoder", /unknown option "fatal\\x00zz"/, () => new TextDecoder("utf-8", { "fatal\0zz": true })],
    ["ZipPack entry", /unknown option "method\\x00q"/, () => compress.ZipPack([{ name: "a", data: new Uint8Array(1), "method\0q": 1 }])],
    ["X509.generateSelfSigned", /unknown option "days\\x00q"/, () => crypto.X509.generateSelfSigned({ "days\0q": 1 })],
    ["AESGCM.sealInto", /unknown option "prefixNonce\\x00q"/, () => new crypto.AESGCM(new Uint8Array(32)).sealInto(new Uint8Array(32),
        new Uint8Array(12), new Uint8Array(1), new Uint8Array(0), { tagOut: new Uint8Array(16), "prefixNonce\0q": true })],
    ["DataFrame ADD out bag", /unknown option "out\\x00q"/, () => frame().ADD("a", 1, { out: "b", "out\0q": 1 })],
    ["simd.sum window", /unknown option "offset\\x00q"/, () => simd.sum(new Float32Array(4), { "offset\0q": 1 })],
    ["Anthropic options", /unknown option "baseURL\\x00q"/, () => new ai.Anthropic({ apiKey: "k", "baseURL\0q": "x" })],
    ["Anthropic header name", /invalid header|header/, () => new ai.Anthropic({ apiKey: "k", headers: { "x-a\0q": "v" } })],
    ["bench", /unknown option "timeMs\\x00q"/, () => bench("x", () => {}, { "timeMs\0q": 1, timeMs: 1 })],
    ["BitSet options", /unknown .*option "cache\\x00q"/, () => new structures.BitSet(64, { "cache\0q": true })],
    ["csv.parse", /unknown option "hasHeader\\x00zz"/, () => csv.parse("a\n1\n", { "hasHeader\0zz": true })],
];

t.test("a NUL in an option key is refused by name", (a) => {
    for (const [id, re, fn] of cases)
        a.throws(fn, { type: TypeError, message: re }, id);
});

t.test("a NUL key neither makes nor breaks a dataframe out bag", (a) => {
    a.eq(String(frame().ADD("a", { "out\0q": "b" })), "NaN,NaN", "out\\0q is not out");
    a.throws(() => frame().ADD("a", { "0\0q": 1, out: "b" }), { type: TypeError, message: /right operand/ }, "0\\0q is not an index key");
});

t.test("a name value holding a NUL is not read as its prefix", (a) => {
    a.throws(() => uuid.v7({ as: "bytes\0x" }), { type: TypeError }, "uuid as");
});

await t.run();
