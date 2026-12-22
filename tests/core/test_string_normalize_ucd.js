// covers: c:src/libunicode.c c:src/builtins/builtin-string.c -- String.prototype.normalize against the whole Unicode NormalizationTest.txt (UAX #15 conformance)
// Oracle: NormalizationTest.txt 17.0.0 from the cache .agent-work/ugc/ucd (DYNA_UGC overrides the directory). Cases skip loudly and are counted when the file is absent.
// Invariants per the file header: c2 = NFC(c1,c2,c3); c4 = NFC(c4,c5); c3 = NFD(c1,c2,c3); c5 = NFD(c4,c5); c4 = NFKC(c1..c5); c5 = NFKD(c1..c5);
// and every code point missing from Part 1 is unchanged by all four forms. tests/nlp/test_textk_norm.c runs the same file against dyna:nlp's own tables.
// Mutants killed: Hangul LV + T range in compose_pair, canonical ordering, the composition blocking test, the compatibility mappings.
import { suite } from "../lib/kit.js";
import * as file from "dyna:file";
import * as sys from "dyna:sys";

const t = suite("string-normalize-ucd");
const UGC = sys.getEnv("DYNA_UGC") || ".agent-work/ugc";
const PATH = UGC + "/ucd/NormalizationTest.txt";

function load() {
    if (!file.exists(PATH)) return null;
    const rows = [], single = new Set();
    let part = 0;
    for (const line of new TextDecoder().decode(file.readFile(PATH, { bytes: true })).split("\n")) {
        const m = /^@Part(\d)/.exec(line);
        if (m) { part = +m[1]; continue; }
        if (!line || line[0] === "#") continue;
        const f = line.split("#")[0].split(";");
        if (f.length < 5) continue;
        const cols = f.slice(0, 5).map((x) => String.fromCodePoint(...x.trim().split(" ").map((h) => parseInt(h, 16))));
        rows.push(cols);
        if (part === 1) single.add(cols[0].codePointAt(0));
    }
    return { rows, single };
}

const D = load();

t.test("conformance rows: " + (D ? "all" : "skipped, no NormalizationTest.txt"), (a) => {
    if (!D) return a.skip("missing " + PATH + " (fetch it into .agent-work/ugc; the owner approved the download)");
    let bad = 0;
    const hex = (s) => Array.from(s, (c) => c.codePointAt(0).toString(16)).join(" ");
    const chk = (got, want, what, row) => { if (got !== want && ++bad < 8) a.eq(hex(got), hex(want), what + " of " + hex(row)); };
    for (const [c1, c2, c3, c4, c5] of D.rows) {
        for (const c of [c1, c2, c3]) { chk(c.normalize("NFC"), c2, "NFC c2", c); chk(c.normalize("NFD"), c3, "NFD c3", c); }
        for (const c of [c4, c5]) { chk(c.normalize("NFC"), c4, "NFC c4", c); chk(c.normalize("NFD"), c5, "NFD c5", c); }
        for (const c of [c1, c2, c3, c4, c5]) { chk(c.normalize("NFKC"), c4, "NFKC c4", c); chk(c.normalize("NFKD"), c5, "NFKD c5", c); }
    }
    a.eq(bad, 0);
    a.ok(D.rows.length > 19000, "rows read: " + D.rows.length);
});

t.test("code points absent from Part 1 are unchanged by every form", (a) => {
    if (!D) return a.skip("missing " + PATH);
    let bad = 0;
    for (let cp = 0; cp <= 0x10FFFF; cp++) {
        if ((cp >= 0xD800 && cp <= 0xDFFF) || D.single.has(cp) || (cp >= 0xAC00 && cp <= 0xD7A3)) continue;
        const s = String.fromCodePoint(cp);
        if (s.normalize("NFC") !== s || s.normalize("NFD") !== s || s.normalize("NFKC") !== s || s.normalize("NFKD") !== s) {
            if (++bad < 8) a.eq(s.normalize("NFD").codePointAt(0).toString(16), cp.toString(16), "invariant U+" + cp.toString(16));
        }
    }
    a.eq(bad, 0);
});

await t.run();
