// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x2020);
const pick = (a) => a[r.int(a.length)];
const KEYS = ["a", "b", "c", "x1", "x2", "é", ""];
const STRS = ["", "a", "ab", "abc", "x1", "12", "é中", "😀", "a b", "zzzzzzzz"];
const PATTERNS = ["^a", "b$", "^[a-z]*$", "\\d+", "^.{2}$", "x"];
const NUMS = [-10, -2.5, -1, 0, 1, 2, 2.5, 3, 4, 6, 9, 10, 100];

const value = (d) => {
    const k = r.int(d > 2 ? 4 : 6);
    if (k === 0) return pick([null, true, false]);
    if (k === 1) return pick(NUMS);
    if (k === 2) return pick(STRS);
    if (k === 3) return pick(NUMS);
    if (k === 4) return Array.from({ length: r.int(5) }, () => value(d + 1));
    return Object.fromEntries(Array.from({ length: r.int(5) }, () => [pick(KEYS), value(d + 1)]));
};

const many = (d, n) => Array.from({ length: n }, () => schema(d + 1));
const KEYWORDS = [
    () => ["type", pick(["null", "boolean", "object", "array", "number", "integer", "string", ["string", "number"], ["null", "array"]])],
    () => ["enum", Array.from({ length: 1 + r.int(5) }, () => value(1))],
    () => ["const", value(1)],
    () => ["minimum", pick(NUMS)], () => ["maximum", pick(NUMS)], () => ["exclusiveMinimum", pick(NUMS)], () => ["exclusiveMaximum", pick(NUMS)],
    () => ["multipleOf", pick([1, 2, 3, 0.5, 2.5])],
    () => ["minLength", r.int(5)], () => ["maxLength", r.int(5)], () => ["pattern", pick(PATTERNS)],
    () => ["minItems", r.int(4)], () => ["maxItems", r.int(4)], () => ["uniqueItems", r.int(2) === 1],
    (d) => ["items", schema(d + 1)], (d) => ["prefixItems", many(d, 1 + r.int(3))], (d) => ["contains", schema(d + 1)],
    () => ["minProperties", r.int(4)], () => ["maxProperties", r.int(4)],
    () => ["required", [...new Set(Array.from({ length: 1 + r.int(3) }, () => pick(KEYS)))]],
    (d) => ["properties", Object.fromEntries(many(d, 1 + r.int(3)).map((s) => [pick(KEYS), s]))],
    (d) => ["patternProperties", { [pick(PATTERNS)]: schema(d + 1) }],
    (d) => ["additionalProperties", schema(d + 1)], (d) => ["propertyNames", schema(d + 1)],
    () => ["dependentRequired", { [pick(KEYS)]: [pick(KEYS)] }],
    (d) => ["dependentSchemas", { [pick(KEYS)]: schema(d + 1) }],
    (d) => ["allOf", many(d, 1 + r.int(3))], (d) => ["anyOf", many(d, 1 + r.int(3))], (d) => ["oneOf", many(d, 1 + r.int(3))], (d) => ["not", schema(d + 1)],
    (d) => ["if", schema(d + 1)], (d) => ["then", schema(d + 1)], (d) => ["else", schema(d + 1)],
];
function schema(d) {
    if (d > 2 || r.int(8) === 0) return pick([true, false, {}, { type: "string" }, { type: "integer" }, { minimum: 2 }]);
    const s = {};
    for (let n = 1 + r.int(3); n > 0; n--) { const [k, v] = pick(KEYWORDS)(d); s[k] = v; }
    if (s.contains !== undefined && r.int(2)) s[pick(["minContains", "maxContains"])] = r.int(3);
    return s;
}

const isObj = (v) => v !== null && typeof v === "object" && !Array.isArray(v);
const same = (a, b) => a === b || (Array.isArray(a) && Array.isArray(b) && a.length === b.length && a.every((x, i) => same(x, b[i])))
    || (isObj(a) && isObj(b) && Object.keys(a).length === Object.keys(b).length && Object.keys(a).every((k) => Object.hasOwn(b, k) && same(a[k], b[k])));
const typeIs = (v, t) => t === "null" ? v === null : t === "array" ? Array.isArray(v) : t === "object" ? isObj(v) : t === "integer" ? Number.isInteger(v) : typeof v === t;
const re = (p) => new RegExp(p, "u");
function ok(s, v, root) {
    if (typeof s === "boolean") return s;
    if (s.$ref && !ok(root.$defs[s.$ref.slice(8)], v, root)) return false;
    const has = (k) => s[k] !== undefined;
    if (has("type") && ![].concat(s.type).some((t) => typeIs(v, t))) return false;
    if (has("enum") && !s.enum.some((e) => same(e, v))) return false;
    if (has("const") && !same(s.const, v)) return false;
    if (typeof v === "number") {
        if (has("minimum") && v < s.minimum) return false;
        if (has("maximum") && v > s.maximum) return false;
        if (has("exclusiveMinimum") && v <= s.exclusiveMinimum) return false;
        if (has("exclusiveMaximum") && v >= s.exclusiveMaximum) return false;
        if (has("multipleOf") && !Number.isInteger(v / s.multipleOf)) return false;
    }
    if (typeof v === "string") {
        const n = [...v].length;
        if (has("minLength") && n < s.minLength) return false;
        if (has("maxLength") && n > s.maxLength) return false;
        if (has("pattern") && !re(s.pattern).test(v)) return false;
    }
    if (Array.isArray(v)) {
        if (has("minItems") && v.length < s.minItems) return false;
        if (has("maxItems") && v.length > s.maxItems) return false;
        if (s.uniqueItems && v.some((x, i) => v.slice(i + 1).some((y) => same(x, y)))) return false;
        const pre = s.prefixItems ?? [];
        if (!pre.every((p, i) => i >= v.length || ok(p, v[i], root))) return false;
        if (has("items") && !v.slice(pre.length).every((x) => ok(s.items, x, root))) return false;
        if (has("contains")) {
            const n = v.filter((x) => ok(s.contains, x, root)).length;
            if (n < (s.minContains ?? 1) || (has("maxContains") && n > s.maxContains)) return false;
        }
    }
    if (isObj(v)) {
        const keys = Object.keys(v);
        if (has("minProperties") && keys.length < s.minProperties) return false;
        if (has("maxProperties") && keys.length > s.maxProperties) return false;
        if (has("required") && !s.required.every((k) => Object.hasOwn(v, k))) return false;
        for (const k of keys) {
            let seen = false;
            if (s.properties && Object.hasOwn(s.properties, k)) { seen = true; if (!ok(s.properties[k], v[k], root)) return false; }
            for (const [p, sub] of Object.entries(s.patternProperties ?? {})) if (re(p).test(k)) { seen = true; if (!ok(sub, v[k], root)) return false; }
            if (!seen && has("additionalProperties") && !ok(s.additionalProperties, v[k], root)) return false;
            if (has("propertyNames") && !ok(s.propertyNames, k, root)) return false;
        }
        for (const [k, need] of Object.entries(s.dependentRequired ?? {})) if (Object.hasOwn(v, k) && !need.every((n) => Object.hasOwn(v, n))) return false;
        for (const [k, sub] of Object.entries(s.dependentSchemas ?? {})) if (Object.hasOwn(v, k) && !ok(sub, v, root)) return false;
    }
    if (s.allOf && !s.allOf.every((x) => ok(x, v, root))) return false;
    if (s.anyOf && !s.anyOf.some((x) => ok(x, v, root))) return false;
    if (s.oneOf && s.oneOf.filter((x) => ok(x, v, root)).length !== 1) return false;
    if (has("not") && ok(s.not, v, root)) return false;
    if (has("if")) {
        const branch = ok(s.if, v, root) ? s.then : s.else;
        if (branch !== undefined && !ok(branch, v, root)) return false;
    }
    return true;
}

const cases = [];
for (let i = 0; i < 4000; i++) {
    let s = schema(0);
    if (i % 7 === 0 && typeof s === "object") s = { $defs: { d: schema(1) }, ...s, properties: { ...(s.properties ?? {}), a: { $ref: "#/$defs/d" } }, ...(i % 14 === 0 ? { $ref: "#/$defs/d" } : {}) };
    const inst = Array.from({ length: 12 }, () => value(0));
    cases.push({ s, inst, ok: inst.map((v) => (ok(s, v, s) ? 1 : 0)).join("") });
}
put("schema/schema", ({ cases }));
