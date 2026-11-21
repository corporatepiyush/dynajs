// flags: --test-hooks
// covers: dyna:yaml.ParseStream
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_yaml_parse_stream");
import { ParseStream, ParseAll, Stringify } from "dyna:yaml";
import * as sys from "dyna:sys";

let n = 0, fails = 0;
function assert(c, msg) { n++; if (!c) { fails++; print("FAIL: " + msg); } }
function eq(a, b, msg) {
    assert(a === b, msg + " (got " + JSON.stringify(a) + ", want " + JSON.stringify(b) + ")");
}
function eqj(a, b, msg) {
    assert(JSON.stringify(a) === JSON.stringify(b), msg +
        " (got " + JSON.stringify(a) + ", want " + JSON.stringify(b) + ")");
}
function throwsMsg(fn, re, msg) {
    let e = null;
    try { fn(); } catch (ex) { e = ex; }
    assert(e !== null && re.test(e.message),
        msg + " (threw " + (e && e.message) + ")");
}
const collect = (text, opts) => {
    const out = [];
    for (const d of ParseStream(text, opts)) out.push(d);
    return out;
};

eqj(collect("---\na: 1\n---\nb: 2\n"), [{ a: 1 }, { b: 2 }], "two documents");

eqj(collect("a: 1\n"), [{ a: 1 }], "one document without a leading marker");

eqj(collect(""), [], "empty input has no documents");

eqj(collect("# only a comment\n"), [], "comment-only input");

eqj(collect("---\n---\n"), [null, null], "empty documents are null");

eqj(collect("a: 1\n...\n"), [{ a: 1 }], "a ... terminator ends the stream");

eqj(collect("# lead\n---\n1 # one\n---\n# mid\n2\n...\n# tail\n"),
    [1, 2], "comments between and around documents");

eqj(collect("---\n{a: [1, {b: null}]}\n---\n'q': \"d\"\n---\n|\n  block\n"),
    [{ a: [1, { b: null }] }, { q: "d" }, "block\n"],
    "flow, quoted and block scalars per document");

eqj(collect("---\n---\nx\n---\n"), [null, "x", null], "trailing open marker");

__kitS.section("in-order consumption", () => {
    const seen = [];
    for (const d of ParseStream("---\n1\n---\n2\n---\n3\n"))
        seen.push(d);
    eqj(seen, [1, 2, 3], "in-order consumption");
});

__kitS.section("next() reports not-done", () => {
    const it = ParseStream("---\na\n---\nb\n");
    eq(it.next().done, false, "next() reports not-done");
    eqj(it.next().value, "b", "next() yields each document");
    eq(it.next().done, true, "next() reports done");
    eq(it.next().done, true, "next() stays done");
});

__kitS.section("for-of break exits early", () => {
    let n2 = 0;
    for (const d of ParseStream("---\n1\n---\n2\n---\n3\n")) {
        n2++;
        if (n2 === 2) break;
    }
    eq(n2, 2, "for-of break exits early");
});

__kitS.section("return() closes the iterator", () => {
    const it = ParseStream("---\n1\n---\n2\n");
    it.next();
    eq(it.return().done, true, "return() closes the iterator");
    eq(it.next().done, true, "next() after return() is done");
});

__kitS.section("abandoned iterator survives GC without incident", () => {
    let big = "";
    for (let i = 0; i < 2000; i++) big += "---\nk" + i + ": " + i + "\n";
    let it = ParseStream(big);
    big = null;
    it.next();
    it = null;
    gc();
    gc();
    assert(true, "abandoned iterator survives GC without incident");
});

__kitS.section("a: 1 b: *alias c: 3", () => {
    const it = ParseStream("---\na: 1\n---\nb: *alias\n---\nc: 3\n");
    eqj(it.next().value, { a: 1 }, "the document before the error is fine");
    throwsMsg(() => it.next(), /^ParseStream: document 2: .* at line 4$/,
        "the error names document 2 and its line");
    throwsMsg(() => it.next(), /^ParseStream: document 2: /,
        "the error is sticky after the throw");
});

__kitS.section("ok ok bad", () => {
    const it = ParseStream("---\nok\n---\nok\n---\nbad: [1,\n---\nok\n");
    it.next(); it.next();
    throwsMsg(() => it.next(), /^ParseStream: document 3: /,
        "document 3 carries its own index");
});

throwsMsg(() => collect("---\na: 1\n---\nb: [1\n"),
    /^ParseStream: document 2: /, "unterminated flow in doc 2");

throwsMsg(() => collect("---\na: &anchor 1\n"),
    /^ParseStream: document 1: /, "anchors are refused in doc 1, by name");

throwsMsg(() => collect("---\na: 1\n---\n... junk\n"),
    /^ParseStream: document 3: content after the document-end marker at line \d+$/,
    "a non-comment tail after ... is refused");

__kitS.section("a: b: c: d: 1", () => {
    const it = ParseStream("---\na:\n  b:\n    c:\n      d: 1\n", { maxDepth: 2 });
    throwsMsg(() => it.next(), /^ParseStream: document 1: nesting exceeds/,
        "maxDepth lowers the cap");
});

eqj(collect("---\na:\n  b: 1\n", { maxDepth: 2 }), [{ a: { b: 1 } }],
    "maxDepth above the real depth is fine");

throwsMsg(() => ParseStream("---\na: 1\n", { schema: "full" }),
    /^ParseStream: the YAML 1.2 full schema is not implemented/,
    "schema full is refused by name");

throwsMsg(() => ParseStream("---\na: 1\n", { dep: 1 }),
    /^unknown option "dep" \(valid: maxDepth, schema, bigint\)$/,
    "the options bag is strict");

throwsMsg(() => ParseStream(42), /^text must be a string$/, "non-string input");

throwsMsg(() => ParseStream(), /^ParseStream\(text\): text is required$/,
    "missing text");

__kitS.section("10k documents stream one at a time", () => {
    let text = "";
    for (let i = 0; i < 10000; i++) text += "---\nk" + i + ": " + i + "\n";
    let count = 0;
    for (const d of ParseStream(text)) count++;
    eq(count, 10000, "10k documents stream one at a time");
});

eqj(collect("---\n...\n---\n1\n"), [null, 1], "a marker-only document is null");

__kitS.section("--- bad: [1", () => {
    const it = ParseStream("---\nbad: [1\n");
    it.return();
    eq(it.next().done, true, "next after return() is done");
});
__kitS.end();

eqj(collect("---\r\na: 1\r\n---\r\nb: 2\r\n"), [{ a: 1 }, { b: 2 }],
    "CRLF line endings");

eqj(collect("\uFEFF---\na: 1\n"), [{ a: 1 }], "a leading BOM is not content");

if (fails === 0) print("test_yaml_stream: all " + n + " tests passed");
else { print("test_yaml_stream: " + fails + " of " + n + " FAILED"); sys.exit(1); }
