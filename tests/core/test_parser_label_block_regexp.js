// An arrow-parameter default holding a function whose body has `label: {} /re/` (a labelled empty block, then a regular
// expression literal that contains a bracket) was a SyntaxError: the parameter pre-scan took `{` after `label:` for an
// object literal, so `/` was a division and the `]` closed the wrong bracket. Case 248 of the 12-05 parser differential.
import { suite } from "./../lib/kit.js";

const t = suite("parser-label-block-regexp");
const ok = [
    "(x = function(){ label: {} /]/ }) => typeof x",
    "(x = function(){ l: {} /[)]/.test('a') }) => 1",
    "(x = () => { l: {} /]/ }) => 1",
    "({a = function(){ l: {} /]/ }}) => 1",
    "(x = {m(){ l: {} /]/ }}) => 1",
    "(x = function(){ a: b: {} /]/ }) => 1",
    "(x = function(){ {} /]/ }) => 1",
    "(x = function(){ l: { /]/ } }) => 1",
    "(x = function(){ switch (1) { case 1: l: {} /]/ } }) => 1",
    "(function(){ l: {} /]/ })",
    "(x = function(){ switch (1) { case 1: {} /]/ } }) => 1",
    "(x = function(){ switch (1) { case a: {} /]/ } }) => 1",
    "(x = function(){ switch (1) { case a ? 1 : 2: {} /]/ } }) => 1",
    "(x = function(){ switch (1) { default: {} /]/ } }) => 1",
    "(x = function(){ function f(){} /]/ }) => 1",
    "(x = function(){ function* g(a, b){} /]/ }) => 1",
    "(x = function(){ with (a) {} /]/ }) => 1",
    "(x = function(){ class C { m(){} } /]/ }) => 1",
    "(x = function(){ class C extends B { m(){} } /]/ }) => 1",
    "(x = function(){ f()\nlabel: {} /]/ }) => 1",
    "(x = function(){ f()\n{ {} } /]/ }) => 1",
    "(x = function(){ a = 1\nfunction f(){} /]/ }) => 1",
    "(x = function(){ if (1) {} /r/\nwhile (0) {} /]/ }) => 1",
];
const bad = [
    "(x = function(){ l: {} /)/ }) => 1",
    "(x = function(){ l: {} /(/ }) => 1",
];
const objectValue = [
    ["(x = {a: {}} / 1) => 1", "ok"],
    ["(x = [ {} / 1 ]) => 1", "ok"],
    ["(x = c ? {} / 1 : 2) => 1", "ok"],
    ["(x = {l: {}}.l / 2) => 1", "ok"],
];
for (const src of ok) t.test("accepts " + src, (a) => { (0, eval)(src); a.ok(true); });
for (const src of bad) t.test("rejects the invalid regexp in " + src, (a) => { try { (0, eval)(src); a.ok(false, "accepted"); } catch (e) { a.ok(e instanceof SyntaxError, e.constructor.name); } });
for (const [src] of objectValue) t.test("still reads an object value as an expression: " + src, (a) => { (0, eval)(src); a.ok(true); });
await t.run();
