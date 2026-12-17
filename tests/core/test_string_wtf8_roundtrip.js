// covers: c:src/runtime/class.inc.c c:src/value/atoms.inc.c c:src/serialize/bc_read.inc.c c:src/builtins/builtin-json.c -- a JS string with a lone surrogate survives the engine's own UTF-8 round trips
// JS_ToCStringLen gives WTF-8 (a lone surrogate is its 3-byte form) and JS_NewStringLenWtf8 reads it back, so function source text, JSON.parse source text and the native
// modules that convert a JS string to bytes and back keep a lone surrogate; only ill-formed bytes (truncated, overlong, > U+10FFFF) become U+FFFD, one per maximal subpart.
// A strict decoder (JS_NewStringLen, the WHATWG rules for outside bytes) turns each of these into three U+FFFD, so every round-trip site must use JS_NewStringLenWtf8.
// Mutants killed: an engine round-trip site (atoms, source text, JSON source, error formatter) or a module of the round-trip classification routed to JS_NewStringLen.
import { suite } from "../lib/kit.js";
import { Pointer } from "dyna:json";
import { StableStringify } from "dyna:encoding";

const t = suite("string-wtf8-roundtrip");
const LO = String.fromCharCode(0xdc00), HI = String.fromCharCode(0xd800);
const hex = (s) => Array.from({ length: s.length }, (_, i) => s.charCodeAt(i).toString(16)).join(" ");

t.test("Function.prototype.toString keeps a lone surrogate of the source text", (a) => {
    const f = eval("(function(){ return '" + HI + "'; })");
    a.eq(hex(f.toString()), hex("function(){ return '" + HI + "'; }"));
    const g = new Function("return '" + LO + HI + "'");
    a.ok(g.toString().includes(LO + HI), "new Function source keeps a reversed pair");
});

t.test("JSON.parse reviver context.source keeps a lone surrogate", (a) => {
    let seen = null;
    JSON.parse('"' + HI + '"', (k, v, ctx) => { seen = ctx.source; return v; });
    a.eq(hex(seen), hex('"' + HI + '"'));
});

t.test("native modules that round trip a JS string keep a lone surrogate", (a) => {
    a.eq(hex(Pointer.unescape(Pointer.escape(LO))), hex(LO), "json Pointer");
    const o = JSON.parse(StableStringify({ [HI]: 1 }));
    a.eq(hex(Object.keys(o)[0]), hex(HI), "StableStringify key");
});

t.test("a well-formed pair is not split and a pair of lone halves stays two units", (a) => {
    const f = eval("(function(){ return '\u{1F600}'; })");
    a.eq(f.toString().length, "function(){ return '\u{1F600}'; }".length);
    const g = eval("(function(){ return '" + HI + LO + "'; })");
    a.eq(hex(g.toString()), hex("function(){ return '" + HI + LO + "'; }"));
});

await t.run();
