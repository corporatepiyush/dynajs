// covers: contract dyna:nlp.UnicodeNormalize -- UAX #15 NFC/NFD/NFKC/NFKD (Unicode 17.0.0) through the module boundary
// Oracle: tests/nlp/fixtures/norm-cases.json, 705 strings x 4 forms from String.prototype.normalize of node 26 (Unicode 17.0.0; tests/nlp/gen-hf-fixtures.js); the C suite
// tests/nlp/test_textk_norm.c runs 100% of NormalizationTest.txt, tests/core/test_string_normalize_hangul.js and _ucd.js run the engine String.prototype.normalize against the same data.
// Mutants killed: form switch, WTF-8 pass-through of lone surrogates, byte-view validation, unchanged-input fast path, long combining runs.
import { suite } from "../lib/kit.js";
import { UnicodeNormalize } from "dyna:nlp";

const t = suite("nlp-normalize");
const cases = JSON.parse(new TextDecoder().decode(await import("dyna:file").then((f) => f.readFile("tests/nlp/fixtures/norm-cases.json", { bytes: true })))).cases;
const FORMS = ["NFC", "NFD", "NFKC", "NFKD"];
const te = new TextEncoder(), td = new TextDecoder();

t.test("705 reference strings x 4 forms, as strings", (a) => {
    let bad = 0;
    for (const c of cases) for (const f of FORMS) {
        if (!a.eq(UnicodeNormalize(c.s, f), c[f], f + " of " + JSON.stringify(c.s)) && ++bad > 8) return;
    }
});

t.test("the same strings as byte views give the same bytes", (a) => {
    let bad = 0;
    for (const c of cases) {
        if (/[\ud800-\udfff]/.test(c.s.replace(/[\ud800-\udbff][\udc00-\udfff]/g, ""))) continue;
        for (const f of FORMS) {
            const out = UnicodeNormalize(te.encode(c.s), f);
            if (!a.ok(out instanceof Uint8Array && td.decode(out) === c[f], f + " bytes of " + JSON.stringify(c.s)) && ++bad > 8) return;
        }
    }
});

t.test("specifics: Hangul, U+11A7 stays, Tibetan reordering, singletons, lone surrogates pass through", (a) => {
    a.eq(UnicodeNormalize("각", "NFC"), "각");
    a.eq(UnicodeNormalize("각", "NFD"), "각");
    a.eq(UnicodeNormalize("가ᆧ", "NFC"), "가ᆧ", "U+11A7 is a vowel, not a trailing consonant");
    a.eq(UnicodeNormalize("Å", "NFC"), "Å", "Angstrom sign singleton");
    a.eq(UnicodeNormalize("ཱིུ", "NFD"), "ཱིུ");
    a.eq(UnicodeNormalize("ạ́", "NFC"), UnicodeNormalize("ạ́", "NFC"), "canonical ordering before composition");
    a.eq(UnicodeNormalize("\ud800a\udc00", "NFC"), "\ud800a\udc00");
    a.eq(UnicodeNormalize("\ud800́", "NFD"), "\ud800́");
    a.eq(UnicodeNormalize("a\u0000b\u0301", "NFC"), "a\u0000b\u0301", "a NUL is an ordinary starter; b + acute has no composite");
    a.eq(UnicodeNormalize("", "NFC"), "");
    a.eq(UnicodeNormalize(te.encode(""), "NFD").length, 0);
    a.eq(UnicodeNormalize("ﬁ", "NFC"), "ﬁ");
    a.eq(UnicodeNormalize("ﬁ", "NFKC"), "fi");
});

t.test("a long text and a long combining run (no quadratic reordering)", (a) => {
    const unit = "café ẛ̣ 각 ﬁ Å é̖̣ ";
    const big = unit.repeat(40000);
    const want = UnicodeNormalize(unit, "NFKD").repeat(40000);
    a.eq(UnicodeNormalize(big, "NFKD"), want);
    a.eq(UnicodeNormalize(UnicodeNormalize(big, "NFC"), "NFC"), UnicodeNormalize(big, "NFC"));
    const run = "a" + "̖̣́̂̕".repeat(40000);
    const out = UnicodeNormalize(run, "NFD");
    a.eq(out.length, run.length);
    const asc = [...out.slice(1)].map((c) => ({ "̖": 220, "̣": 220, "́": 230, "̂": 230, "̕": 232 })[c]);
    let sorted = true;
    for (let i = 1; i < asc.length; i++) if (asc[i - 1] > asc[i]) { sorted = false; break; }
    a.ok(sorted, "marks sorted by combining class");
});

t.test("errors: form, text type, invalid UTF-8", (a) => {
    a.throws(() => UnicodeNormalize("a", "nfc"), RangeError);
    a.throws(() => UnicodeNormalize("a", "NFC "), RangeError);
    a.throws(() => UnicodeNormalize("a"), TypeError);
    a.throws(() => UnicodeNormalize("a", 1), TypeError);
    a.throws(() => UnicodeNormalize(5, "NFC"), TypeError);
    a.throws(() => UnicodeNormalize(null, "NFC"), TypeError);
    a.throws(() => UnicodeNormalize({}, "NFC"), TypeError);
    a.throws(() => UnicodeNormalize(Uint8Array.of(0xc3), "NFC"), RangeError);
    a.throws(() => UnicodeNormalize(Uint8Array.of(0xed, 0xa0, 0x80), "NFC"), RangeError, "an encoded surrogate in a byte view is invalid UTF-8");
    a.throws(() => UnicodeNormalize(new Uint16Array(2), "NFC"), TypeError);
    const SENT = new Error("sentinel");
    a.throws(() => UnicodeNormalize("a", { toString() { throw SENT; } }), TypeError);
    a.eq(UnicodeNormalize(new DataView(te.encode("é").buffer), "NFC").length, 2, "a DataView is accepted");
    a.eq(UnicodeNormalize(te.encode("é").buffer, "NFC").length, 2, "an ArrayBuffer is accepted");
});

await t.run();
