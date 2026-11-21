// covers: c:src/libunicode.c c:src/builtins/builtin-string.c -- String.prototype.normalize Hangul composition (UAX #15 section 1.2.2 and 3.12)
// Reason: libunicode composed an LV syllable with U+11A7 (TBase) as if it were a trailing consonant, dropping the character: "가ᆧ" NFC became one code unit.
// TBase is the code point BEFORE the first trailing consonant (TCount 28, T in U+11A8..U+11C2), so LV + U+11A7 never composes. Oracle: the Hangul algorithm written out
// below with the Unicode constants (SBase AC00, LBase 1100, VBase 1161, TBase 11A7, LCount 19, VCount 21, TCount 28), independent of the engine.
// Mutants killed: c1 >= 0x11a7 in compose_pair, T range end (0x11a7 + 28), the LV test ((c0 - 0xac00) % 28), a chunk boundary that splits LV | T in the polled path.
import { suite } from "../lib/kit.js";

const t = suite("string-normalize-hangul");
const SBase = 0xAC00, LBase = 0x1100, VBase = 0x1161, TBase = 0x11A7, LCount = 19, VCount = 21, TCount = 28, NCount = VCount * TCount, SCount = LCount * NCount;
const S = (...c) => String.fromCodePoint(...c);
const lv = (l, v) => SBase + (l * VCount + v) * TCount;

function refNFD(cp) {
    if (cp < SBase || cp >= SBase + SCount) return S(cp);
    const s = cp - SBase, l = LBase + Math.floor(s / NCount), v = VBase + Math.floor((s % NCount) / TCount), tt = TBase + (s % TCount);
    return tt === TBase ? S(l, v) : S(l, v, tt);
}

t.test("every LV syllable followed by every code point of U+11A6..U+11C3: composes only for U+11A8..U+11C2", (a) => {
    let bad = 0, checked = 0;
    for (let l = 0; l < LCount; l++) for (let v = 0; v < VCount; v++) {
        const base = lv(l, v);
        for (let tt = TBase - 1; tt <= TBase + TCount; tt++) {
            const want = tt > TBase && tt < TBase + TCount ? S(base + (tt - TBase)) : S(base, tt);
            const got = S(base, tt).normalize("NFC");
            checked++;
            if (got !== want && ++bad < 6) a.eq(got.codePointAt(0).toString(16) + "/" + got.length, want.codePointAt(0).toString(16) + "/" + want.length, "NFC of U+" + base.toString(16) + " U+" + tt.toString(16));
        }
    }
    a.eq(bad, 0);
    a.eq(checked, LCount * VCount * (TCount + 2));
});

t.test("the reported case: LV + U+11A7 keeps both code units in NFC and NFKC", (a) => {
    for (const f of ["NFC", "NFKC"]) {
        a.eq("가ᆧ".normalize(f).length, 2, f);
        a.eq("가ᆧ".normalize(f), "가ᆧ", f);
    }
    a.eq("각".normalize("NFC"), "각", "LV + U+11A8 composes");
    a.eq("갛".normalize("NFC"), "갛", "LV + U+11C2 composes");
    a.eq("가ᇃ".normalize("NFC").length, 2, "U+11C3 is past the T range");
});

t.test("L V T sequences: U+11A7 as the third jamo composes to LV and keeps U+11A7", (a) => {
    a.eq(S(0x1100, 0x1161, 0x11A7).normalize("NFC"), S(0xAC00, 0x11A7));
    a.eq(S(0x1100, 0x1161, 0x11A8).normalize("NFC"), S(0xAC01));
    a.eq(S(0xAC01, 0x11A8).normalize("NFC"), S(0xAC01, 0x11A8), "an LVT does not take another T");
    a.eq(S(0xAC00, 0x11A7, 0x11A8).normalize("NFC"), S(0xAC00, 0x11A7, 0x11A8), "no composition across U+11A7");
});

t.test("NFD of all 11172 syllables, and NFC(NFD(s)) = s", (a) => {
    let bad = 0;
    for (let cp = SBase; cp < SBase + SCount; cp++) {
        const s = S(cp), d = s.normalize("NFD");
        if (d !== refNFD(cp) || d.normalize("NFC") !== s || s.normalize("NFKD") !== d || s.normalize("NFKC") !== s) bad++;
    }
    a.eq(bad, 0);
});

t.test("a chunk boundary of the polled path never separates an LV from its T", (a) => {
    const step = (1 << 20) >> 2;
    for (const [tt, want] of [[0x11A8, S(0xAC01)], [0x11C2, S(0xAC1B)], [0x11A7, S(0xAC00, 0x11A7)]]) {
        for (const delta of [-2, -1, 0, 1]) {
            const head = "a".repeat(step - 1 + delta), tail = "b".repeat(8);
            const got = (head + S(0xAC00, tt) + tail).normalize("NFC");
            a.ok(got === head + want + tail, "T=U+" + tt.toString(16) + " delta " + delta + " got length " + got.length + " want " + (head + want + tail).length);
        }
    }
});

await t.run();
