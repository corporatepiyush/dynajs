// covers: contract dyna:csv.parse -- malformed text, hostile options and rows, limits of dyna:csv
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, hostileProxy, returnsOrThrowsError, sharedView } from "../lib/worstcase.js";
import * as C from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-worst-case-parse");
const tmp = F.makeTempDir("dyna-param-csv-wc-");
t.after(() => { try { F.removeAll(tmp); } catch (e) {} });

t.test("delimiter and quote must be one ASCII char, distinct, not CR or LF", (a) => {
    const BAD = ["", "ab", ",,", "é", "中", "😀", "\r", "\n"];
    for (const d of [...BAD, '"']) {
        a.throws(() => C.parse("a", { delimiter: d }), undefined, "parse delimiter " + JSON.stringify(d));
        a.throws(() => C.stringify([["a"]], { delimiter: d }), undefined, "stringify delimiter " + JSON.stringify(d));
        a.throws(() => C.index("a", { delimiter: d }), undefined, "index delimiter " + JSON.stringify(d));
    }
    for (const q of [...BAD, ","]) {
        a.throws(() => C.parse("a", { quote: q }), undefined, "parse quote " + JSON.stringify(q));
        a.throws(() => C.index("a", { quote: q }), undefined, "index quote " + JSON.stringify(q));
    }
    a.throws(() => C.parse("a", { delimiter: ";", quote: ";" }), undefined);
});

t.test("strict mode throws SyntaxError on every unterminated quote and trailing garbage; tolerant mode returns", (a) => {
    const newline = inputs("csv/strict_newlines", sanScale(120, 30), (rng) => Array.from({ length: 6 }, () => rng.bool()));
    for (const [rows, pick] of newline.entries()) {
        const head = "h1,h2\n" + "x,y\n".repeat(rows % 40);
        for (const [k, tail] of ['"abc', 'a,"', '"a""', '"abc"def,1', '1,"q" ', '"x\ny'].entries()) {
            const text = head + tail + (pick[k] ? "" : "\n");
            a.throws(() => C.parse(text, { strict: true }), SyntaxError, JSON.stringify(tail) + " after " + rows);
            a.throws(() => C.index(text, { strict: true }), SyntaxError, "index " + JSON.stringify(tail));
            returnsOrThrowsError(a, () => C.parse(text), "tolerant");
        }
    }
});

t.test("short rows pad with empty strings and long rows truncate, at every width", (a) => {
    for (let w = 1; w <= 40; w++) {
        const head = Array.from({ length: w }, (_, i) => "h" + i);
        for (let n = 1; n <= w + 3; n += 1 + (w >> 3)) {
            const row = Array.from({ length: n }, (_, i) => "v" + i);
            const want = head.map((_, i) => (i < n ? "v" + i : ""));
            a.deep(C.parse(head.join(",") + "\n" + row.join(",") + "\n").rows, [want], "w=" + w + " n=" + n);
            a.deep(C.index(head.join(",") + "\n" + row.join(",")).row(0), want);
        }
    }
});

t.test("random quote-heavy text: parse and index agree with each other", (a) => {
    for (const s of inputs("csv/soup", sanScale(8000, 1500), (rng) => {
        const A = ['"', '"', ",", "\n", "\r", "a", " ", "é", "\0"], H = [""];
        let s = H[rng.int(H.length)];
        for (let n = 0 + rng.int(30); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) {
        for (const hasHeader of [true, false]) {
            const p = C.parse(s, { hasHeader }), ix = C.index(s, { hasHeader });
            const rows = Array.from({ length: ix.rowCount }, (_, r) => ix.row(r));
            a.deep(rows, p.rows, JSON.stringify(s) + " hasHeader " + hasHeader);
            a.deep(ix.headers, p.headers, JSON.stringify(s));
        }
    }
});

t.test("large inputs crossing the 2 MiB threaded path give the same cells as parse", (a) => {
    const n = sanScale(200000, 20000);
    let text = "a,b,c\n";
    for (let i = 0; i < n; i++) text += i + ',"q' + (i % 10) + ',\n""z""",' + (i * 0.5) + "\n";
    const ix = C.index(text), p = C.parse(text);
    a.eq(ix.rowCount, n); a.eq(p.totalRows, n);
    const col = ix.column("a", "i32"), f = ix.column("c", "f64"), s = ix.column("b");
    let bad = 0;
    for (let i = 0; i < n; i++) if (col[i] !== i || f[i] !== i * 0.5 || s[i] !== 'q' + (i % 10) + ',\n"z"' || p.rows[i][1] !== s[i]) bad++;
    a.eq(bad, 0, "mismatching rows of " + n + ", " + text.length + " chars");
});

await t.run();
