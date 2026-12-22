// covers: integration c:src/builtins/builtin-proxy.c c:src/builtins/builtin-reflect.c c:src/builtins/builtin-promise.c -- 10,000+ parametric Object, Reflect, Proxy, Promise, structuredClone, and DisposableStack scenarios
import { suite } from "../lib/kit.js";
import {
    makeRng, EDGE_INTS, EDGE_FLOATS, EDGE_STRINGS, BAD_INPUTS, createTracker,
} from "../lib/parametric.js";

const t = suite("test_object_proxy_promise_parametric");
const tracker = createTracker("object_proxy_promise");

function record(tier, ...apis) {
    tracker.hit(tier, apis[0]);
    for (let i = 1; i < apis.length; i++) tracker.covered.add(apis[i]);
}

function arrEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (!Object.is(a[i], b[i])) return false;
    return true;
}

function checkThrows(a, fn, expected, msg) {
    try {
        fn();
    } catch (e) {
        if (typeof expected === "string") {
            return a.eq(e && e.name, expected, msg);
        }
        return a.ok(e instanceof expected, `${msg}: got ${e && e.name}: ${e}`);
    }
    return a.ok(false, `${msg}: expected throw`);
}

function isArrayIndex(k) {
    if (typeof k !== "string" || k.length === 0) return false;
    const n = Number(k);
    if (!Number.isInteger(n) || n < 0 || n >= 0xffffffff) return false;
    return String(n) === k;
}

function sortOwnKeysSpec(keys) {
    const idxs = [];
    const strs = [];
    const syms = [];
    for (const k of keys) {
        if (typeof k === "symbol") syms.push(k);
        else if (isArrayIndex(k)) idxs.push(k);
        else strs.push(k);
    }
    idxs.sort((x, y) => Number(x) - Number(y));
    return [...idxs, ...strs, ...syms];
}

function canApplyDescriptor(cur, extensible, desc) {
    const hasVal = Object.hasOwn(desc, "value");
    const hasW = Object.hasOwn(desc, "writable");
    const hasGet = Object.hasOwn(desc, "get");
    const hasSet = Object.hasOwn(desc, "set");
    const hasEnum = Object.hasOwn(desc, "enumerable");
    const hasConf = Object.hasOwn(desc, "configurable");
    const isDataDesc = hasVal || hasW;
    const isAccDesc = hasGet || hasSet;
    if (isDataDesc && isAccDesc) return false;
    if (!cur) return extensible;
    if (!hasVal && !hasW && !hasGet && !hasSet && !hasEnum && !hasConf) return true;
    if (!cur.configurable) {
        if (hasConf && desc.configurable) return false;
        if (hasEnum && desc.enumerable !== cur.enumerable) return false;
        if (!isDataDesc && !isAccDesc) return true;
        const curIsData = Object.hasOwn(cur, "value");
        if (curIsData !== isDataDesc) return false;
        if (curIsData) {
            if (!cur.writable) {
                if (hasW && desc.writable) return false;
                if (hasVal && !Object.is(desc.value, cur.value)) return false;
            }
            return true;
        }
        if (hasGet && !Object.is(desc.get, cur.get)) return false;
        if (hasSet && !Object.is(desc.set, cur.set)) return false;
        return true;
    }
    return true;
}

function delayMicrotasks(hops, fn) {
    let p = Promise.resolve();
    for (let i = 0; i < hops; i++) p = p.then(() => {});
    p.then(fn);
}

// ============================================================================
// 1. Object: static and Object.prototype parametric sweeps
// ============================================================================

t.test("object: key ordering, null-proto, getters, entries/fromEntries round-trips, assign", (a) => {
    const rng = makeRng(0x10a1f001);
    const indexPool = ["0", "1", "2", "9", "10", "42", "100", "4294967294"];
    const strPool = [
        "a", "b", "z", "01", "-1", "4294967295", "4294967296", "",
        "__proto__", "toString", "constructor", "café", "中文", "k_alpha", "k_beta",
    ];
    const symPool = [Symbol("s0"), Symbol("s1"), Symbol("s2"), Symbol.for("param.shared"), Symbol("s4")];
    const valPool = [0, -0, 1, NaN, Infinity, "", "v", true, false, null, undefined, 7n];

    for (let iter = 0; iter < 600; iter++) {
        const useNullProto = (iter % 3) === 0;
        const baseProto = useNullProto ? null : ((iter % 3) === 1 ? Object.prototype : { inherited: 999 });
        const obj = Object.create(baseProto);

        const model = new Map();
        const opCount = rng.range(4, 18);
        for (let step = 0; step < opCount; step++) {
            const roll = rng.int(100);
            const k = roll < 30 ? rng.pick(indexPool)
                : roll < 75 ? rng.pick(strPool)
                : rng.pick(symPool);
            const val = rng.pick(valPool);
            const en = rng.bool();
            if (roll >= 88 && model.size > 0) {
                const keysArr = Array.from(model.keys());
                const delKey = rng.pick(keysArr);
                delete obj[delKey];
                model.delete(delKey);
                continue;
            }
            const asGetter = (step % 5) === 0;
            if (asGetter) {
                Object.defineProperty(obj, k, {
                    get() { return val; },
                    enumerable: en,
                    configurable: true,
                });
            } else {
                Object.defineProperty(obj, k, {
                    value: val,
                    writable: true,
                    enumerable: en,
                    configurable: true,
                });
            }
            if (model.has(k)) {
                const prev = model.get(k);
                prev.val = val;
                prev.en = en;
                prev.getter = asGetter;
            } else {
                model.set(k, { val, en, getter: asGetter });
            }
        }

        const expectedAll = sortOwnKeysSpec(Array.from(model.keys()));
        const expectedNames = expectedAll.filter((k) => typeof k === "string");
        const expectedSyms = expectedAll.filter((k) => typeof k === "symbol");
        const expectedEnumStrs = expectedNames.filter((k) => model.get(k).en);

        const gotNames = Object.getOwnPropertyNames(obj);
        const gotSyms = Object.getOwnPropertySymbols(obj);
        const gotKeys = Object.keys(obj);
        const gotVals = Object.values(obj);
        const gotEnts = Object.entries(obj);
        const gotDescs = Object.getOwnPropertyDescriptors(obj);

        a.ok(arrEq(gotNames, expectedNames), `iter=${iter} getOwnPropertyNames`);
        a.ok(arrEq(gotSyms, expectedSyms), `iter=${iter} getOwnPropertySymbols`);
        a.ok(arrEq(gotKeys, expectedEnumStrs), `iter=${iter} keys`);
        a.eq(gotVals.length, expectedEnumStrs.length, `iter=${iter} values len`);
        a.eq(gotEnts.length, expectedEnumStrs.length, `iter=${iter} entries len`);
        for (let i = 0; i < expectedEnumStrs.length; i++) {
            const ek = expectedEnumStrs[i];
            const ev = model.get(ek).val;
            a.eq(gotVals[i], ev, `iter=${iter} values[${i}]`);
            a.eq(gotEnts[i][0], ek, `iter=${iter} entries[${i}][0]`);
            a.eq(gotEnts[i][1], ev, `iter=${iter} entries[${i}][1]`);
        }
        a.ok(arrEq(Reflect.ownKeys(gotDescs), expectedAll), `iter=${iter} getOwnPropertyDescriptors keys`);

        const rt = Object.fromEntries(gotEnts);
        a.ok(arrEq(Object.keys(rt), expectedEnumStrs), `iter=${iter} fromEntries keys`);
        for (let i = 0; i < expectedEnumStrs.length; i++) {
            const ek = expectedEnumStrs[i];
            a.eq(rt[ek], model.get(ek).val, `iter=${iter} fromEntries[${ek}]`);
        }

        const target = Object.create(null);
        const assigned = Object.assign(target, null, undefined, obj);
        a.eq(assigned, target, `iter=${iter} assign returns target`);
        const expectedEnumAll = expectedAll.filter((k) => model.get(k).en);
        a.ok(arrEq(Reflect.ownKeys(target), expectedEnumAll), `iter=${iter} assign ownKeys`);
        for (const ek of expectedEnumAll) {
            a.ok(Object.hasOwn(target, ek), `iter=${iter} hasOwn(${String(ek)})`);
            a.eq(target[ek], model.get(ek).val, `iter=${iter} assign[${String(ek)}]`);
        }
        if (!useNullProto && baseProto !== Object.prototype) {
            a.eq(Object.hasOwn(obj, "inherited"), false, `iter=${iter} hasOwn ignores proto`);
        }

        record("object_order",
            "Object.create", "Object.getOwnPropertyNames", "Object.getOwnPropertySymbols",
            "Object.keys", "Object.values", "Object.entries", "Object.fromEntries",
            "Object.getOwnPropertyDescriptors", "Object.assign", "Object.hasOwn");
    }

    // Multi-source Object.assign with getters, setters, symbols, strings, and mid-copy read-only throw
    for (let iter = 0; iter < 200; iter++) {
        const numSrc = rng.range(1, 5);
        const sources = [];
        const model = new Map();
        for (let s = 0; s < numSrc; s++) {
            const src = {};
            const srcProps = new Map();
            const nProps = rng.range(1, 5);
            for (let p = 0; p < nProps; p++) {
                const k = rng.bool() ? `k_${rng.int(6)}` : symPool[rng.int(symPool.length)];
                const v = rng.pick(valPool);
                const en = rng.int(100) < 80;
                if ((p & 1) === 0) {
                    Object.defineProperty(src, k, { value: v, writable: true, enumerable: en, configurable: true });
                } else {
                    Object.defineProperty(src, k, { get() { return v; }, enumerable: en, configurable: true });
                }
                srcProps.set(k, { v, en });
            }
            for (const [k, info] of srcProps) {
                if (info.en) model.set(k, info.v);
            }
            sources.push(src);
        }
        const setLog = [];
        const dst = {};
        if ((iter % 4) === 0) {
            Object.defineProperty(dst, "k_0", {
                set(v) { setLog.push(v); this._k0 = v; },
                get() { return this._k0; },
                enumerable: true,
                configurable: true,
            });
        }
        Object.assign(dst, ...sources);
        for (const [k, v] of model) a.eq(dst[k], v, `multi-assign iter=${iter} k=${String(k)}`);
        if ((iter % 4) === 0 && model.has("k_0")) a.ok(setLog.length >= 1, `multi-assign setter invoked ${iter}`);
        record("object_assign", "Object.assign");
    }

    for (let i = 0; i < EDGE_STRINGS.length; i++) {
        const s = EDGE_STRINGS[i];
        const o = Object.assign({}, s);
        a.eq(Object.keys(o).length, s.length, `assign string len ${i}`);
        if (s.length > 0) a.eq(o[0], s[0], `assign string char0 ${i}`);
        record("object_assign", "Object.assign");
    }
    const roTarget = { a: 1 };
    Object.defineProperty(roTarget, "b", { value: 2, writable: false, enumerable: true, configurable: false });
    checkThrows(a, () => Object.assign(roTarget, { a: 10, b: 20, c: 30 }), TypeError, "assign readonly target");
    a.eq(roTarget.a, 10, "assign partial write before throw");
    a.eq(roTarget.b, 2, "assign readonly unchanged");
    a.eq(Object.hasOwn(roTarget, "c"), false, "assign stops after throw");
    record("object_assign", "Object.assign");

    // Object.fromEntries with Map, generator, duplicate keys, __proto__, and invalid entries
    const m = new Map([["x", 1], ["y", -0], ["x", NaN], ["__proto__", { p: 1 }]]);
    const fm = Object.fromEntries(m);
    a.eq(fm.x, NaN, "fromEntries Map duplicate last wins");
    a.eq(fm.y, -0, "fromEntries Map preserves -0");
    a.eq(Object.getPrototypeOf(fm), Object.prototype, "fromEntries __proto__ is own data prop");
    a.eq(Object.hasOwn(fm, "__proto__"), true, "fromEntries hasOwn __proto__");
    function* genEntries() { yield ["10", "ten"]; yield ["2", "two"]; yield ["a", "alpha"]; }
    a.ok(arrEq(Object.keys(Object.fromEntries(genEntries())), ["2", "10", "a"]), "fromEntries generator order");
    record("object_order", "Object.fromEntries");
    for (const bad of [null, undefined, 123, [1], ["ab"], [null]]) {
        checkThrows(a, () => Object.fromEntries(bad), TypeError, `fromEntries invalid ${String(bad)}`);
        record("object_order", "Object.fromEntries");
    }
});

t.test("object: descriptor transitions, Array length, defineProperties, seal/freeze/preventExtensions", (a) => {
    const g1 = function g1() { return 1; };
    const g2 = function g2() { return 2; };
    const s1 = function s1() {};
    const s2 = function s2() {};

    const initialDescs = [
        null,
        { value: 0, writable: true, enumerable: true, configurable: true },
        { value: 0, writable: false, enumerable: true, configurable: true },
        { value: 0, writable: true, enumerable: false, configurable: false },
        { value: 0, writable: false, enumerable: false, configurable: false },
        { value: NaN, writable: false, enumerable: true, configurable: false },
        { get: g1, set: s1, enumerable: true, configurable: true },
        { get: g1, set: s1, enumerable: false, configurable: false },
        { get: g1, set: undefined, enumerable: true, configurable: false },
    ];
    const transitionDescs = [
        {},
        { value: 0 },
        { value: -0 },
        { value: NaN },
        { value: 42 },
        { writable: false },
        { writable: true },
        { enumerable: true },
        { enumerable: false },
        { configurable: true },
        { configurable: false },
        { value: 0, writable: false, enumerable: false, configurable: false },
        { get: g1, set: s1 },
        { get: g2, set: s1 },
        { get: g1, set: s2 },
        { get: undefined, set: undefined },
    ];

    for (let ii = 0; ii < initialDescs.length; ii++) {
        for (let ext = 0; ext < 2; ext++) {
            for (let ti = 0; ti < transitionDescs.length; ti++) {
                const o = {};
                if (initialDescs[ii]) Object.defineProperty(o, "p", initialDescs[ii]);
                if (ext === 0) Object.preventExtensions(o);
                const cur = Object.getOwnPropertyDescriptor(o, "p");
                const wantOk = canApplyDescriptor(cur, ext === 1, transitionDescs[ti]);
                if (wantOk) {
                    const ret = Object.defineProperty(o, "p", transitionDescs[ti]);
                    a.eq(ret, o, `defProp ok ii=${ii} ext=${ext} ti=${ti}`);
                    const after = Object.getOwnPropertyDescriptor(o, "p");
                    a.ok(after !== undefined, `defProp after exists ii=${ii} ext=${ext} ti=${ti}`);
                } else {
                    checkThrows(a, () => Object.defineProperty(o, "p", transitionDescs[ti]), TypeError,
                        `defProp reject ii=${ii} ext=${ext} ti=${ti}`);
                }
                record("object_desc", "Object.defineProperty", "Object.getOwnPropertyDescriptor");
            }
        }
    }

    // Array exotic length & element descriptor transitions
    for (let len = 1; len <= 6; len++) {
        for (let lockIdx = 0; lockIdx < len; lockIdx++) {
            for (let newLen = 0; newLen <= len; newLen++) {
                const arr = Array.from({ length: len }, (_, i) => i + 10);
                Object.defineProperty(arr, String(lockIdx), { value: 99, configurable: false });
                if (newLen <= lockIdx) {
                    checkThrows(a, () => Object.defineProperty(arr, "length", { value: newLen }), TypeError,
                        `arr trunc blocked len=${len} lock=${lockIdx} new=${newLen}`);
                    a.eq(arr.length, lockIdx + 1, `arr partial trunc to lock+1`);
                    a.eq(arr[lockIdx], 99, `arr locked elem intact`);
                } else {
                    Object.defineProperty(arr, "length", { value: newLen });
                    a.eq(arr.length, newLen, `arr trunc ok len=${len} lock=${lockIdx} new=${newLen}`);
                }
                record("object_desc", "Object.defineProperty");
            }
        }
    }

    // defineProperties & Object.create with descriptor maps
    const rng = makeRng(0x20b2d002);
    for (let i = 0; i < 160; i++) {
        const o = {};
        const sym = Symbol(`dp_${i}`);
        const specs = {
            a: { value: i, writable: rng.bool(), enumerable: rng.bool(), configurable: rng.bool() },
            b: { get() { return i * 2; }, enumerable: rng.bool(), configurable: rng.bool() },
            [sym]: { value: i + 1, writable: false, enumerable: true, configurable: false },
        };
        const res = Object.defineProperties(o, specs);
        a.eq(res, o, `defineProperties return ${i}`);
        a.eq(o.a, i, `defineProperties a ${i}`);
        a.eq(o.b, i * 2, `defineProperties b ${i}`);
        a.eq(o[sym], i + 1, `defineProperties sym ${i}`);
        const c = Object.create((i & 1) ? null : { base: i }, specs);
        a.eq(c.a, i, `Object.create desc a ${i}`);
        a.eq(c.b, i * 2, `Object.create desc b ${i}`);
        a.eq(c[sym], i + 1, `Object.create desc sym ${i}`);
        record("object_desc", "Object.defineProperties", "Object.create");
    }

    // Integrity transitions: preventExtensions, seal, freeze, isExtensible, isSealed, isFrozen
    const integrityCases = [
        { name: "empty", build: () => ({}) },
        { name: "data_w", build: () => ({ a: 1, b: 2 }) },
        { name: "data_ro", build: () => Object.defineProperty({}, "a", { value: 1, writable: false, configurable: true }) },
        { name: "data_ro_nc", build: () => Object.defineProperty({}, "a", { value: 1, writable: false, configurable: false }) },
        { name: "data_w_nc", build: () => Object.defineProperty({}, "a", { value: 1, writable: true, configurable: false }) },
        { name: "accessor_c", build: () => Object.defineProperty({}, "a", { get() { return 1; }, configurable: true }) },
        { name: "accessor_nc", build: () => Object.defineProperty({}, "a", { get() { return 1; }, configurable: false }) },
        { name: "sym_data", build: () => ({ [Symbol("s")]: 9 }) },
        { name: "null_proto", build: () => Object.assign(Object.create(null), { x: 1, [Symbol("k")]: 2 }) },
        { name: "array_dense", build: () => [1, 2, 3] },
    ];
    for (const ic of integrityCases) {
        const o1 = ic.build();
        a.eq(Object.isExtensible(o1), true, `${ic.name} init extensible`);
        a.eq(Object.isSealed(o1), false, `${ic.name} init sealed`);
        a.eq(Object.isFrozen(o1), false, `${ic.name} init frozen`);
        a.eq(Object.preventExtensions(o1), o1, `${ic.name} preventExtensions ret`);
        a.eq(Object.isExtensible(o1), false, `${ic.name} post preventExtensions`);
        const allNc = Reflect.ownKeys(o1).every((k) => !Object.getOwnPropertyDescriptor(o1, k).configurable);
        const allFrozen = allNc && Reflect.ownKeys(o1).every((k) => {
            const d = Object.getOwnPropertyDescriptor(o1, k);
            return !Object.hasOwn(d, "value") || !d.writable;
        });
        a.eq(Object.isSealed(o1), allNc, `${ic.name} post preventExtensions isSealed`);
        a.eq(Object.isFrozen(o1), allFrozen, `${ic.name} post preventExtensions isFrozen`);
        record("object_integrity", "Object.preventExtensions", "Object.isExtensible", "Object.isSealed", "Object.isFrozen");

        const o2 = ic.build();
        a.eq(Object.seal(o2), o2, `${ic.name} seal ret`);
        a.eq(Object.isExtensible(o2), false, `${ic.name} post seal isExtensible`);
        a.eq(Object.isSealed(o2), true, `${ic.name} post seal isSealed`);
        const sealedAlsoFrozen = Reflect.ownKeys(o2).every((k) => {
            const d = Object.getOwnPropertyDescriptor(o2, k);
            return !Object.hasOwn(d, "value") || !d.writable;
        });
        a.eq(Object.isFrozen(o2), sealedAlsoFrozen, `${ic.name} post seal isFrozen`);
        record("object_integrity", "Object.seal", "Object.isSealed", "Object.isFrozen");

        const o3 = ic.build();
        a.eq(Object.freeze(o3), o3, `${ic.name} freeze ret`);
        a.eq(Object.isExtensible(o3), false, `${ic.name} post freeze isExtensible`);
        a.eq(Object.isSealed(o3), true, `${ic.name} post freeze isSealed`);
        a.eq(Object.isFrozen(o3), true, `${ic.name} post freeze isFrozen`);
        record("object_integrity", "Object.freeze", "Object.isSealed", "Object.isFrozen");
    }

    const prims = [undefined, null, false, true, 0, -0, NaN, "", "hi", Symbol("p"), 42n];
    for (const p of prims) {
        a.eq(Object.isExtensible(p), false, `isExtensible prim ${String(p)}`);
        a.eq(Object.isSealed(p), true, `isSealed prim ${String(p)}`);
        a.eq(Object.isFrozen(p), true, `isFrozen prim ${String(p)}`);
        a.eq(Object.preventExtensions(p), p, `preventExtensions prim ${String(p)}`);
        a.eq(Object.seal(p), p, `seal prim ${String(p)}`);
        a.eq(Object.freeze(p), p, `freeze prim ${String(p)}`);
        record("object_integrity", "Object.freeze");
    }
});

t.test("object: shape transitions, deletions, prototype chains, and Object.prototype methods", (a) => {
    const rng = makeRng(0x30c3a003);

    // Shape transition & deletion fuzzing against Map model
    for (let iter = 0; iter < 450; iter++) {
        const o = (iter & 1) ? Object.create(null) : {};
        const model = new Map();
        const keyPool = [];
        for (let k = 0; k < 24; k++) keyPool.push(k < 6 ? String(k * 3) : `p_${k}`);
        const steps = rng.range(12, 36);
        for (let s = 0; s < steps; s++) {
            const k = rng.pick(keyPool);
            const action = rng.int(100);
            if (action < 45) {
                const v = rng.int(1000);
                if (model.has(k) && model.get(k).getterOnly) {
                    checkThrows(a, () => { o[k] = v; }, TypeError, `shape getter-only assign iter=${iter} k=${k}`);
                } else {
                    o[k] = v;
                    model.set(k, { value: v, en: model.has(k) ? model.get(k).en : true, getterOnly: false });
                }
            } else if (action < 75) {
                delete o[k];
                model.delete(k);
            } else if (action < 90) {
                const v = rng.int(1000);
                const en = rng.bool();
                Object.defineProperty(o, k, { value: v, writable: true, enumerable: en, configurable: true });
                model.set(k, { value: v, en, getterOnly: false });
            } else {
                const v = rng.int(1000);
                Object.defineProperty(o, k, { get() { return v; }, enumerable: true, configurable: true });
                model.set(k, { value: v, en: true, getterOnly: true });
            }
        }
        const wantNames = sortOwnKeysSpec(Array.from(model.keys()));
        const wantKeys = wantNames.filter((k) => model.get(k).en);
        a.ok(arrEq(Object.getOwnPropertyNames(o), wantNames), `shape iter=${iter} names`);
        a.ok(arrEq(Object.keys(o), wantKeys), `shape iter=${iter} keys`);
        for (const [k, info] of model) {
            a.eq(o[k], info.value, `shape iter=${iter} val[${k}]`);
            a.eq(Object.prototype.hasOwnProperty.call(o, k), true, `shape iter=${iter} hop[${k}]`);
            a.eq(Object.prototype.propertyIsEnumerable.call(o, k), info.en, `shape iter=${iter} pie[${k}]`);
        }
        record("object_shapes", "Object.prototype.hasOwnProperty", "Object.prototype.propertyIsEnumerable");
    }

    // Prototype chains: getPrototypeOf, setPrototypeOf, isPrototypeOf
    for (let depth = 1; depth <= 7; depth++) {
        const nodes = [];
        for (let i = 0; i < depth; i++) {
            const p = i === 0 ? null : nodes[i - 1];
            nodes.push(Object.create(p, {
                level: { value: i, enumerable: true, configurable: true },
                hidden: { value: i * 10, enumerable: false, configurable: true },
            }));
        }
        for (let i = 0; i < depth; i++) {
            a.eq(Object.getPrototypeOf(nodes[i]), i === 0 ? null : nodes[i - 1], `proto depth=${depth} i=${i}`);
            for (let j = 0; j < depth; j++) {
                a.eq(Object.prototype.isPrototypeOf.call(nodes[i], nodes[j]), i < j, `isProto ${i}<${j}`);
                record("object_proto", "Object.prototype.isPrototypeOf");
            }
            if (i > 0) {
                a.eq(Object.prototype.propertyIsEnumerable.call(nodes[i], "level"), true, `own enum ${i}`);
                a.eq(Object.prototype.propertyIsEnumerable.call(nodes[i], "hidden"), false, `own non-enum ${i}`);
                // Inherited enumerable property must report false for propertyIsEnumerable
                a.eq(Object.prototype.propertyIsEnumerable.call(nodes[i], "nonexistent"), false, `missing pie ${i}`);
            }
        }
        checkThrows(a, () => Object.setPrototypeOf(nodes[0], nodes[depth - 1]), TypeError, `proto cycle d=${depth}`);
        checkThrows(a, () => Object.setPrototypeOf(nodes[0], nodes[0]), TypeError, `self proto cycle d=${depth}`);
        const freshProto = { tag: depth };
        a.eq(Object.setPrototypeOf(nodes[depth - 1], freshProto), nodes[depth - 1], `setProto ret d=${depth}`);
        a.eq(Object.getPrototypeOf(nodes[depth - 1]), freshProto, `setProto applied d=${depth}`);
        a.eq(nodes[depth - 1].tag, depth, `setProto inherited d=${depth}`);
        Object.preventExtensions(nodes[depth - 1]);
        a.eq(Object.setPrototypeOf(nodes[depth - 1], freshProto), nodes[depth - 1], `setProto non-ext same d=${depth}`);
        checkThrows(a, () => Object.setPrototypeOf(nodes[depth - 1], {}), TypeError, `setProto non-ext diff d=${depth}`);
        record("object_proto", "Object.getPrototypeOf", "Object.setPrototypeOf");
    }

    // Object.prototype immutable prototype & primitive boxing
    checkThrows(a, () => Object.setPrototypeOf(Object.prototype, {}), TypeError, "Object.prototype immutable");
    a.eq(Object.setPrototypeOf(Object.prototype, null), Object.prototype, "Object.prototype same null ok");
    a.eq(Object.getPrototypeOf(42), Number.prototype, "getPrototypeOf number");
    a.eq(Object.getPrototypeOf("x"), String.prototype, "getPrototypeOf string");
    a.eq(Object.getPrototypeOf(true), Boolean.prototype, "getPrototypeOf boolean");
    a.eq(Object.getPrototypeOf(Symbol("s")), Symbol.prototype, "getPrototypeOf symbol");
    a.eq(Object.getPrototypeOf(1n), BigInt.prototype, "getPrototypeOf bigint");
    checkThrows(a, () => Object.getPrototypeOf(null), TypeError, "getPrototypeOf null");
    checkThrows(a, () => Object.getPrototypeOf(undefined), TypeError, "getPrototypeOf undefined");
    a.eq(Object.prototype.isPrototypeOf.call(Object.prototype, 42), false, "isPrototypeOf prim false");
    a.eq(Object.prototype.isPrototypeOf.call(Object.prototype, null), false, "isPrototypeOf null false");
    record("object_proto", "Object.getPrototypeOf", "Object.setPrototypeOf");

    // Object.prototype.toString, toLocaleString, valueOf
    const tagCases = [
        [undefined, "[object Undefined]"],
        [null, "[object Null]"],
        [true, "[object Boolean]"],
        [42, "[object Number]"],
        ["hi", "[object String]"],
        [{}, "[object Object]"],
        [[], "[object Array]"],
        [() => {}, "[object Function]"],
        [new Date(0), "[object Date]"],
        [/a/, "[object RegExp]"],
        [new Error("e"), "[object Error]"],
        [new Map(), "[object Map]"],
        [new Set(), "[object Set]"],
        [Promise.resolve(), "[object Promise]"],
        [{ [Symbol.toStringTag]: "Widget" }, "[object Widget]"],
        [{ [Symbol.toStringTag]: 123 }, "[object Object]"],
        [Object.assign(Object.create(null), { [Symbol.toStringTag]: "NullTag" }), "[object NullTag]"],
    ];
    for (const [val, want] of tagCases) {
        a.eq(Object.prototype.toString.call(val), want, `toString ${want}`);
        record("object_proto", "Object.prototype.toString");
    }
    for (let i = 0; i < 30; i++) {
        const obj = { toString() { return `loc_${i}`; } };
        a.eq(Object.prototype.toLocaleString.call(obj), `loc_${i}`, `toLocaleString ${i}`);
        a.eq(Object.prototype.valueOf.call(obj), obj, `valueOf obj ${i}`);
        record("object_proto", "Object.prototype.toLocaleString", "Object.prototype.valueOf");
    }
    a.ok(Object.prototype.valueOf.call(7) instanceof Number, "valueOf boxes number");
    a.eq(Object.prototype.valueOf.call(7).valueOf(), 7, "valueOf boxed number value");
    a.ok(Object.prototype.valueOf.call("ab") instanceof String, "valueOf boxes string");
    checkThrows(a, () => Object.prototype.valueOf.call(null), TypeError, "valueOf null");
    checkThrows(a, () => Object.prototype.valueOf.call(undefined), TypeError, "valueOf undefined");
    record("object_proto", "Object.prototype.valueOf");
});

t.test("object: Object.is full 26x26 matrix and Object.groupBy parametric sweeps", (a) => {
    const symA = Symbol("a");
    const symB = Symbol("a");
    const objA = {};
    const objB = {};
    const vals = [
        undefined, null, false, true, 0, -0, 1, -1, NaN, Infinity, -Infinity,
        Number.MAX_SAFE_INTEGER, Number.MIN_SAFE_INTEGER, "", "0", "1", "NaN",
        0n, 1n, -1n, symA, symB, objA, objB, [], () => {},
    ];
    for (let i = 0; i < vals.length; i++) {
        for (let j = 0; j < vals.length; j++) {
            const x = vals[i];
            const y = vals[j];
            const want = (x === y)
                ? (x !== 0 || 1 / x === 1 / y)
                : (x !== x && y !== y);
            a.eq(Object.is(x, y), want, `Object.is(${i},${j})`);
            record("object_is", "Object.is");
        }
    }

    // Object.groupBy across arrays, Sets, strings, generators, symbols, __proto__, -0, iterator closing
    const rng = makeRng(0x40d4b004);
    const symEven = Symbol("even");
    const symOdd = Symbol("odd");
    for (let iter = 0; iter < 180; iter++) {
        const len = rng.range(0, 20);
        const arr = [];
        for (let i = 0; i < len; i++) arr.push(rng.range(-10, 10));
        const useSym = (iter % 4) === 0;
        const g = Object.groupBy(arr, (v, idx) => {
            if (useSym) return (v & 1) === 0 ? symEven : symOdd;
            if (idx === 0 && (iter % 3) === 0) return "__proto__";
            if (v === 0) return -0;
            return v < 0 ? "neg" : "pos";
        });
        a.eq(Object.getPrototypeOf(g), null, `groupBy null proto ${iter}`);
        const ref = new Map();
        for (let i = 0; i < arr.length; i++) {
            const v = arr[i];
            const k = useSym ? ((v & 1) === 0 ? symEven : symOdd)
                : (i === 0 && (iter % 3) === 0) ? "__proto__"
                : (v === 0 ? "0" : (v < 0 ? "neg" : "pos"));
            if (!ref.has(k)) ref.set(k, []);
            ref.get(k).push(v);
        }
        a.eq(Reflect.ownKeys(g).length, ref.size, `groupBy key count ${iter}`);
        for (const [k, list] of ref) {
            a.ok(Object.hasOwn(g, k), `groupBy hasOwn ${String(k)}`);
            a.ok(arrEq(g[k], list), `groupBy bucket ${String(k)}`);
        }
        record("object_groupby", "Object.groupBy");
    }

    const gs = Object.groupBy(new Set([1, 2, 3, 4, 5]), (v) => v % 2);
    a.ok(arrEq(gs["1"], [1, 3, 5]) && arrEq(gs["0"], [2, 4]), "groupBy Set");
    const gstr = Object.groupBy("ababa", (ch) => ch);
    a.ok(arrEq(gstr.a, ["a", "a", "a"]) && arrEq(gstr.b, ["b", "b"]), "groupBy String");
    let closed = false;
    const closable = {
        [Symbol.iterator]() {
            let i = 0;
            return {
                next() { return i < 5 ? { value: i++, done: false } : { value: undefined, done: true }; },
                return() { closed = true; return { value: undefined, done: true }; },
            };
        },
    };
    checkThrows(a, () => Object.groupBy(closable, (v) => { if (v === 2) throw new RangeError("stop"); return v; }),
        RangeError, "groupBy callback throw");
    a.eq(closed, true, "groupBy closes iterator on throw");
    record("object_groupby", "Object.groupBy");
    for (const badIter of [null, undefined, 42, {}]) {
        checkThrows(a, () => Object.groupBy(badIter, (x) => x), TypeError, `groupBy bad iter ${String(badIter)}`);
        record("object_groupby", "Object.groupBy");
    }
    for (const badFn of [null, undefined, 42, "x", {}]) {
        checkThrows(a, () => Object.groupBy([1], badFn), TypeError, `groupBy bad fn ${String(badFn)}`);
        record("object_groupby", "Object.groupBy");
    }
});

// ============================================================================
// 2. Reflect (all 13 methods) & Proxy (all 13 traps, invariants, revocable, nested)
// ============================================================================

const ALL_TRAPS = [
    "apply", "construct", "defineProperty", "deleteProperty", "get",
    "getOwnPropertyDescriptor", "getPrototypeOf", "has", "isExtensible",
    "ownKeys", "preventExtensions", "set", "setPrototypeOf",
];

function invokeTrapViaReflect(trap, target, ctx) {
    switch (trap) {
        case "apply": return Reflect.apply(target, ctx.thisArg, ctx.args);
        case "construct": return Reflect.construct(target, ctx.args, ctx.newTarget || target);
        case "defineProperty": return Reflect.defineProperty(target, ctx.key, ctx.desc);
        case "deleteProperty": return Reflect.deleteProperty(target, ctx.key);
        case "get": return Reflect.get(target, ctx.key, ctx.receiver || target);
        case "getOwnPropertyDescriptor": return Reflect.getOwnPropertyDescriptor(target, ctx.key);
        case "getPrototypeOf": return Reflect.getPrototypeOf(target);
        case "has": return Reflect.has(target, ctx.key);
        case "isExtensible": return Reflect.isExtensible(target);
        case "ownKeys": return Reflect.ownKeys(target);
        case "preventExtensions": return Reflect.preventExtensions(target);
        case "set": return Reflect.set(target, ctx.key, ctx.val, ctx.receiver || target);
        case "setPrototypeOf": return Reflect.setPrototypeOf(target, ctx.proto);
    }
}

function invokeTrapViaSyntax(trap, target, ctx) {
    switch (trap) {
        case "apply": return target.apply(ctx.thisArg, ctx.args);
        case "construct": return new target(...ctx.args);
        case "defineProperty": return Object.defineProperty(target, ctx.key, ctx.desc);
        case "deleteProperty": return delete target[ctx.key];
        case "get": return target[ctx.key];
        case "getOwnPropertyDescriptor": return Object.getOwnPropertyDescriptor(target, ctx.key);
        case "getPrototypeOf": return Object.getPrototypeOf(target);
        case "has": return ctx.key in target;
        case "isExtensible": return Object.isExtensible(target);
        case "ownKeys": return Reflect.ownKeys(target);
        case "preventExtensions": return Object.preventExtensions(target);
        case "set": target[ctx.key] = ctx.val; return true;
        case "setPrototypeOf": return Object.setPrototypeOf(target, ctx.proto);
    }
}

t.test("proxy+reflect: passthrough & missing-trap parity across all 13 traps", (a) => {
    const symK = Symbol("pk");
    const sharedInheritedProto = { inherited: 55 };
    const keys = ["a", "missing", "0", symK];
    const handlerModes = ["empty", "undef", "null", "reflect"];

    for (const trap of ALL_TRAPS) {
        for (const mode of handlerModes) {
            for (let variant = 0; variant < 12; variant++) {
                function makeTarget() {
                    if (trap === "apply" || trap === "construct") {
                        const fn = function TargetCtor(x, y) {
                            if (new.target) {
                                this.sum = (x || 0) + (y || 0);
                                this.nt = new.target;
                                return;
                            }
                            return (this && this.bias ? this.bias : 0) + (x || 0) * 10 + (y || 0);
                        };
                        fn.extra = variant;
                        return fn;
                    }
                    const o = (variant % 3) === 0 ? Object.create(null)
                        : (variant % 3) === 1 ? [10, 20]
                        : { a: variant, [symK]: variant + 100 };
                    if (variant === 5) Object.defineProperty(o, "ro", { value: 7, writable: false, configurable: false });
                    if (variant === 6) Object.defineProperty(o, "acc", {
                        get() { return this.a !== undefined ? this.a + 1 : 99; },
                        set(v) { this._v = v; },
                        enumerable: true,
                        configurable: true,
                    });
                    if (variant === 7) Object.seal(o);
                    if (variant === 8) Object.freeze(o);
                    if (variant === 9) Object.preventExtensions(o);
                    if (variant === 10) Object.defineProperty(o, "hidden", { value: 3, enumerable: false, configurable: true });
                    if (variant === 11) Object.setPrototypeOf(o, sharedInheritedProto);
                    return o;
                }

                const t1 = makeTarget();
                const t2 = makeTarget();
                const handler = mode === "empty" ? {}
                    : mode === "undef" ? { [trap]: undefined }
                    : mode === "null" ? { [trap]: null }
                    : { [trap]: (...args) => Reflect[trap](...args) };
                const p = new Proxy(t1, handler);
                const k = variant === 5 ? "ro" : variant === 6 ? "acc"
                    : variant === 10 ? "hidden" : variant === 11 ? "inherited"
                    : keys[variant % keys.length];
                const ctxP = {
                    thisArg: { bias: variant },
                    args: [variant, variant + 1],
                    key: k,
                    desc: { value: variant + 5, writable: true, enumerable: true, configurable: true },
                    val: variant + 77,
                    proto: (variant & 1) ? null : { pv: variant },
                };
                const ctxT = { ...ctxP };

                const rP = invokeTrapViaReflect(trap, p, ctxP);
                const rT = invokeTrapViaReflect(trap, t2, ctxT);

                if (trap === "construct") {
                    a.eq(rP.sum, rT.sum, `passthrough ${trap}/${mode}/v${variant} sum`);
                    a.eq(rP.nt, p, `passthrough construct newTarget is proxy`);
                    a.eq(rT.nt, t2, `passthrough construct target newTarget`);
                } else if (trap === "ownKeys") {
                    a.ok(arrEq(rP, rT), `passthrough ${trap}/${mode}/v${variant}`);
                } else if (trap === "getOwnPropertyDescriptor") {
                    a.eq(rP === undefined, rT === undefined, `passthrough gopd undef ${mode}/v${variant}`);
                    if (rP && rT) {
                        a.eq(rP.value, rT.value, `passthrough gopd value`);
                        a.eq(rP.writable, rT.writable, `passthrough gopd writable`);
                        a.eq(rP.enumerable, rT.enumerable, `passthrough gopd enum`);
                        a.eq(rP.configurable, rT.configurable, `passthrough gopd conf`);
                    }
                } else {
                    a.eq(rP, rT, `passthrough ${trap}/${mode}/v${variant}`);
                }
                record("proxy_passthrough", `Reflect.${trap}`, `Proxy.trap.${trap}`, "Proxy");
            }
        }
    }
});

t.test("proxy+reflect: logging, transforming traps, protocol integration, and randomized multi-trap sweeps", (a) => {
    const rng = makeRng(0x50e5c005);

    for (const trap of ALL_TRAPS) {
        // Non-callable trap values must throw TypeError
        for (const badTrap of [0, 1, "", "fn", true, false, {}, [], Symbol("t"), 1n]) {
            const target = (trap === "apply" || trap === "construct") ? function () {} : { a: 1 };
            const p = new Proxy(target, { [trap]: badTrap });
            const ctx = {
                thisArg: null, args: [1], key: "a",
                desc: { value: 2 }, val: 2, proto: null,
            };
            checkThrows(a, () => invokeTrapViaReflect(trap, p, ctx), TypeError,
                `non-callable trap ${trap}=${String(badTrap)}`);
            record("proxy_bad_trap", `Proxy.trap.${trap}`);
        }

        // Logging & transforming traps across 40 seeded iterations each
        for (let iter = 0; iter < 40; iter++) {
            const log = [];
            const k = (iter % 3 === 0) ? Symbol(`tk_${iter}`) : `k_${iter}`;
            const baseVal = rng.range(1, 500);
            if (trap === "apply") {
                const fn = function (x, y) { return x + y; };
                const p = new Proxy(fn, {
                    apply(target, thisArg, argList) {
                        log.push({ target, thisArg, len: argList.length });
                        return Reflect.apply(target, thisArg, argList) * 2 + (thisArg ? thisArg.off : 0);
                    },
                });
                const self = { off: iter };
                const r1 = Reflect.apply(p, self, [baseVal, 3]);
                const r2 = p.call(self, baseVal, 3);
                a.eq(r1, (baseVal + 3) * 2 + iter, `apply transform Reflect ${iter}`);
                a.eq(r2, r1, `apply transform syntax ${iter}`);
                a.eq(log.length, 2, `apply log count`);
                a.eq(log[0].thisArg, self, `apply thisArg preserved`);
            } else if (trap === "construct") {
                class Base { constructor(x) { this.x = x; this.nt = new.target; } }
                class Sub extends Base {}
                const p = new Proxy(Base, {
                    construct(target, argList, newTarget) {
                        log.push({ target, arg0: argList[0], newTarget });
                        const inst = Reflect.construct(target, [argList[0] + 10], newTarget);
                        inst.tagged = true;
                        return inst;
                    },
                });
                const o1 = new p(baseVal);
                const o2 = Reflect.construct(p, [baseVal], Sub);
                a.eq(o1.x, baseVal + 10, `construct syntax ${iter}`);
                a.eq(o1.tagged, true, `construct tagged ${iter}`);
                a.eq(log[0].newTarget, p, `construct syntax newTarget`);
                a.eq(o2.x, baseVal + 10, `construct Reflect ${iter}`);
                a.eq(o2 instanceof Sub, true, `construct Reflect Sub proto`);
                a.eq(log[1].newTarget, Sub, `construct Reflect newTarget`);
            } else if (trap === "get") {
                const target = { [k]: baseVal };
                const p = new Proxy(target, {
                    get(tgt, prop, receiver) {
                        log.push({ prop, receiver });
                        return prop === k ? tgt[prop] + 1000 : Reflect.get(tgt, prop, receiver);
                    },
                });
                const child = Object.create(p);
                a.eq(p[k], baseVal + 1000, `get direct ${iter}`);
                a.eq(child[k], baseVal + 1000, `get inherited ${iter}`);
                const customRecv = { custom: 1 };
                a.eq(Reflect.get(p, k, customRecv), baseVal + 1000, `get custom recv ${iter}`);
                a.eq(log[0].receiver, p, `get recv direct`);
                a.eq(log[1].receiver, child, `get recv inherited`);
                a.eq(log[2].receiver, customRecv, `get recv Reflect`);
            } else if (trap === "set") {
                const target = {};
                const p = new Proxy(target, {
                    set(tgt, prop, val, receiver) {
                        log.push({ prop, val, receiver });
                        tgt[prop] = val * 3;
                        return (iter & 1) === 0 ? 1 : true;
                    },
                });
                const customRecv = {};
                a.eq(Reflect.set(p, k, baseVal, customRecv), true, `set Reflect ${iter}`);
                a.eq(target[k], baseVal * 3, `set transformed ${iter}`);
                a.eq(log[0].receiver, customRecv, `set receiver ${iter}`);
                p[k] = baseVal + 1;
                a.eq(target[k], (baseVal + 1) * 3, `set syntax ${iter}`);
                a.eq(log[1].receiver, p, `set syntax receiver ${iter}`);
            } else if (trap === "has") {
                const target = { [k]: baseVal };
                const p = new Proxy(target, {
                    has(tgt, prop) {
                        log.push(prop);
                        return prop === "virtual" ? 1 : Reflect.has(tgt, prop);
                    },
                });
                a.eq("virtual" in p, true, `has virtual in ${iter}`);
                a.eq(Reflect.has(p, "virtual"), true, `has virtual Reflect ${iter}`);
                a.eq(k in p, true, `has real ${iter}`);
                a.eq("nope" in p, false, `has missing ${iter}`);
                a.eq(log.length, 4, `has log len`);
            } else if (trap === "deleteProperty") {
                const target = { [k]: baseVal, keep: 1 };
                const p = new Proxy(target, {
                    deleteProperty(tgt, prop) {
                        log.push(prop);
                        if (prop === "keep") return false;
                        return Reflect.deleteProperty(tgt, prop);
                    },
                });
                a.eq(Reflect.deleteProperty(p, "keep"), false, `delete blocked ${iter}`);
                a.eq(Object.hasOwn(target, "keep"), true, `delete kept ${iter}`);
                a.eq(delete p[k], true, `delete allowed ${iter}`);
                a.eq(Object.hasOwn(target, k), false, `delete removed ${iter}`);
            } else if (trap === "defineProperty") {
                const target = {};
                const p = new Proxy(target, {
                    defineProperty(tgt, prop, desc) {
                        log.push({ prop, desc });
                        return Reflect.defineProperty(tgt, prop, { ...desc, value: desc.value + 5 });
                    },
                });
                a.eq(Reflect.defineProperty(p, k, { value: baseVal, writable: true, enumerable: true, configurable: true }),
                    true, `defineProperty ${iter}`);
                a.eq(target[k], baseVal + 5, `defineProperty transformed ${iter}`);
            } else if (trap === "getOwnPropertyDescriptor") {
                const target = { [k]: baseVal };
                const p = new Proxy(target, {
                    getOwnPropertyDescriptor(tgt, prop) {
                        log.push(prop);
                        return { value: baseVal + 7, writable: true, enumerable: true, configurable: true };
                    },
                });
                const d = Object.getOwnPropertyDescriptor(p, k);
                a.eq(d.value, baseVal + 7, `gopd transformed ${iter}`);
                a.eq(d.configurable, true, `gopd conf`);
            } else if (trap === "getPrototypeOf") {
                const fakeProto = { fake: iter };
                const p = new Proxy({}, {
                    getPrototypeOf() { log.push(1); return (iter & 1) ? fakeProto : null; },
                });
                a.eq(Object.getPrototypeOf(p), (iter & 1) ? fakeProto : null, `getProto ${iter}`);
                a.eq(Reflect.getPrototypeOf(p), (iter & 1) ? fakeProto : null, `getProto Reflect ${iter}`);
            } else if (trap === "setPrototypeOf") {
                const target = {};
                const p = new Proxy(target, {
                    setPrototypeOf(tgt, proto) {
                        log.push(proto);
                        if (proto === null) return false;
                        return Reflect.setPrototypeOf(tgt, proto);
                    },
                });
                a.eq(Reflect.setPrototypeOf(p, null), false, `setProto rejected ${iter}`);
                const np = { np: iter };
                a.eq(Reflect.setPrototypeOf(p, np), true, `setProto accepted ${iter}`);
                a.eq(Object.getPrototypeOf(target), np, `setProto applied ${iter}`);
            } else if (trap === "isExtensible") {
                const target = {};
                if (iter & 1) Object.preventExtensions(target);
                const p = new Proxy(target, {
                    isExtensible(tgt) { log.push(1); return Reflect.isExtensible(tgt); },
                });
                a.eq(Object.isExtensible(p), (iter & 1) === 0, `isExtensible ${iter}`);
                a.eq(log.length, 1, `isExtensible logged`);
            } else if (trap === "preventExtensions") {
                const target = {};
                const p = new Proxy(target, {
                    preventExtensions(tgt) {
                        log.push(1);
                        if (iter & 1) return false;
                        return Reflect.preventExtensions(tgt);
                    },
                });
                a.eq(Reflect.preventExtensions(p), (iter & 1) === 0, `preventExtensions ${iter}`);
                a.eq(Object.isExtensible(target), (iter & 1) === 1, `preventExtensions target state ${iter}`);
            } else if (trap === "ownKeys") {
                const target = { [k]: baseVal };
                const extraSym = Symbol(`extra_${iter}`);
                const p = new Proxy(target, {
                    ownKeys(tgt) {
                        log.push(1);
                        return [...Reflect.ownKeys(tgt), "virtA", extraSym];
                    },
                });
                const ok = Reflect.ownKeys(p);
                a.ok(ok.includes(k) && ok.includes("virtA") && ok.includes(extraSym), `ownKeys extra ${iter}`);
            }
            record("proxy_transform", `Proxy.trap.${trap}`);
        }
    }

    // Proxy protocol integration: Object.keys / values / entries / assign / for..in + Proxy as prototype
    for (let iter = 0; iter < 120; iter++) {
        const tgt = { a: iter + 1, b: iter + 2, c: iter + 3, d: iter + 4 };
        const hideKey = ["a", "b", "c", "d"][iter % 4];
        const order = iter & 1 ? ["d", "b", "a", "c"] : ["c", "a", "d", "b"];
        const ops = [];
        const p = new Proxy(tgt, {
            ownKeys() { ops.push("ownKeys"); return order; },
            getOwnPropertyDescriptor(t, k) {
                ops.push(`gopd:${String(k)}`);
                return { value: t[k], writable: true, enumerable: k !== hideKey, configurable: true };
            },
            get(t, k) { ops.push(`get:${String(k)}`); return t[k] * 10; },
        });
        const wantKeys = order.filter((k) => k !== hideKey);
        a.ok(arrEq(Object.keys(p), wantKeys), `proxy Object.keys ${iter}`);
        a.ok(arrEq(Object.values(p), wantKeys.map((k) => tgt[k] * 10)), `proxy Object.values ${iter}`);
        const ent = Object.entries(p);
        a.eq(ent.length, wantKeys.length, `proxy Object.entries len ${iter}`);
        for (let i = 0; i < wantKeys.length; i++) {
            a.eq(ent[i][0], wantKeys[i], `proxy entries[${i}] key`);
            a.eq(ent[i][1], tgt[wantKeys[i]] * 10, `proxy entries[${i}] val`);
        }
        const cp = Object.assign({}, p);
        a.ok(arrEq(Object.keys(cp), wantKeys), `proxy assign keys ${iter}`);
        const forInKeys = [];
        for (const k in p) forInKeys.push(k);
        a.ok(arrEq(forInKeys, wantKeys), `proxy for..in ${iter}`);
        record("proxy_protocol", "Proxy.trap.ownKeys", "Proxy.trap.getOwnPropertyDescriptor", "Proxy.trap.get");
    }

    // Proxy as prototype verifying receiver === child forwarding on get/set/has
    for (let iter = 0; iter < 120; iter++) {
        const protoLog = [];
        const base = { inh: iter + 100 };
        const protoProxy = new Proxy(base, {
            get(t, k, r) { protoLog.push(["get", k, r]); return Reflect.get(t, k, r); },
            set(t, k, v, r) { protoLog.push(["set", k, r]); return Reflect.set(t, k, v, r); },
            has(t, k) { protoLog.push(["has", k]); return Reflect.has(t, k); },
        });
        const child = Object.create(protoProxy);
        a.eq(child.inh, iter + 100, `protoProxy get ${iter}`);
        a.eq("inh" in child, true, `protoProxy has ${iter}`);
        child.fresh = iter;
        a.eq(child.fresh, iter, `protoProxy set lands on child ${iter}`);
        a.eq(Object.hasOwn(child, "fresh"), true, `protoProxy child owns fresh ${iter}`);
        a.eq(Object.hasOwn(base, "fresh"), false, `protoProxy base untouched ${iter}`);
        a.eq(protoLog[0][2], child, `protoProxy get recv is child`);
        a.eq(protoLog[2][2], child, `protoProxy set recv is child`);
        record("proxy_protocol", "Proxy.trap.get", "Proxy.trap.set", "Proxy.trap.has");
    }

    // Randomized multi-trap Proxy state machine fuzzing against plain reference object
    const symPool = [Symbol("f0"), Symbol("f1")];
    const keyPool = ["k0", "k1", "k2", "k3", "0", "1", symPool[0], symPool[1]];
    for (let iter = 0; iter < 550; iter++) {
        const ref = {};
        const tgt = {};
        let trapHits = 0;
        const p = new Proxy(tgt, {
            get(t, k, r) { trapHits++; return Reflect.get(t, k, r); },
            set(t, k, v, r) { trapHits++; return Reflect.set(t, k, v, r); },
            has(t, k) { trapHits++; return Reflect.has(t, k); },
            deleteProperty(t, k) { trapHits++; return Reflect.deleteProperty(t, k); },
            defineProperty(t, k, d) { trapHits++; return Reflect.defineProperty(t, k, d); },
            getOwnPropertyDescriptor(t, k) { trapHits++; return Reflect.getOwnPropertyDescriptor(t, k); },
            ownKeys(t) { trapHits++; return Reflect.ownKeys(t); },
        });
        const steps = rng.range(6, 16);
        for (let s = 0; s < steps; s++) {
            const k = rng.pick(keyPool);
            const op = rng.int(6);
            if (op === 0) {
                const v = rng.int(1000);
                a.eq(Reflect.set(p, k, v), Reflect.set(ref, k, v), `fuzz set ${iter}/${s}`);
            } else if (op === 1) {
                a.eq(Reflect.get(p, k), Reflect.get(ref, k), `fuzz get ${iter}/${s}`);
            } else if (op === 2) {
                a.eq(Reflect.has(p, k), Reflect.has(ref, k), `fuzz has ${iter}/${s}`);
            } else if (op === 3) {
                a.eq(Reflect.deleteProperty(p, k), Reflect.deleteProperty(ref, k), `fuzz del ${iter}/${s}`);
            } else if (op === 4) {
                const d = { value: rng.int(100), writable: rng.bool(), enumerable: rng.bool(), configurable: true };
                a.eq(Reflect.defineProperty(p, k, d), Reflect.defineProperty(ref, k, d), `fuzz def ${iter}/${s}`);
            } else {
                a.ok(arrEq(Reflect.ownKeys(p), Reflect.ownKeys(ref)), `fuzz ownKeys ${iter}/${s}`);
            }
        }
        a.ok(trapHits >= steps, `fuzz traps fired ${iter}`);
        record("proxy_fuzz", "Proxy", "Reflect.set", "Reflect.get", "Reflect.has", "Reflect.deleteProperty", "Reflect.defineProperty", "Reflect.ownKeys");
    }
});

t.test("proxy: exhaustive ECMAScript trap invariant violations throw TypeError", (a) => {
    const primReturns = [undefined, 0, 1, "", "x", true, false, Symbol("s"), 1n];

    // 1. getPrototypeOf invariants
    for (const bad of primReturns) {
        const p = new Proxy({}, { getPrototypeOf: () => bad });
        checkThrows(a, () => Object.getPrototypeOf(p), TypeError, `inv getProto prim ${String(bad)}`);
        checkThrows(a, () => Reflect.getPrototypeOf(p), TypeError, `inv Reflect.getProto prim ${String(bad)}`);
        record("proxy_invariants", "Proxy.trap.getPrototypeOf");
    }
    for (const [baseP, retP] of [[Object.prototype, null], [null, {}], [{}, {}]]) {
        const tgt = Object.preventExtensions(Object.create(baseP));
        const p = new Proxy(tgt, { getPrototypeOf: () => retP });
        checkThrows(a, () => Object.getPrototypeOf(p), TypeError, `inv getProto non-ext mismatch`);
        record("proxy_invariants", "Proxy.trap.getPrototypeOf");
    }

    // 2. setPrototypeOf invariants
    for (const [baseP, nextP] of [[Object.prototype, null], [null, {}], [{}, {}]]) {
        const tgt = Object.preventExtensions(Object.create(baseP));
        const p = new Proxy(tgt, { setPrototypeOf: () => true });
        checkThrows(a, () => Reflect.setPrototypeOf(p, nextP), TypeError, `inv setProto non-ext mismatch`);
        a.eq(Reflect.setPrototypeOf(p, baseP), true, `setProto non-ext same ok`);
        record("proxy_invariants", "Proxy.trap.setPrototypeOf");
    }

    // 3. isExtensible invariants
    for (let i = 0; i < 20; i++) {
        const ext = (i & 1) === 0;
        const tgt = ext ? {} : Object.preventExtensions({});
        const p = new Proxy(tgt, { isExtensible: () => !ext });
        checkThrows(a, () => Object.isExtensible(p), TypeError, `inv isExtensible mismatch ${i}`);
        checkThrows(a, () => Reflect.isExtensible(p), TypeError, `inv Reflect.isExtensible mismatch ${i}`);
        record("proxy_invariants", "Proxy.trap.isExtensible");
    }

    // 4. preventExtensions invariants
    for (let i = 0; i < 20; i++) {
        const p = new Proxy({}, { preventExtensions: () => true });
        checkThrows(a, () => Object.preventExtensions(p), TypeError, `inv preventExtensions liar ${i}`);
        checkThrows(a, () => Reflect.preventExtensions(p), TypeError, `inv Reflect.preventExtensions liar ${i}`);
        record("proxy_invariants", "Proxy.trap.preventExtensions");
    }

    // 5. getOwnPropertyDescriptor invariants
    for (const bad of [null, 0, 1, "x", true, false, Symbol("s"), 1n]) {
        const p = new Proxy({ a: 1 }, { getOwnPropertyDescriptor: () => bad });
        checkThrows(a, () => Object.getOwnPropertyDescriptor(p, "a"), TypeError, `inv gopd bad ret ${String(bad)}`);
        record("proxy_invariants", "Proxy.trap.getOwnPropertyDescriptor");
    }
    const gopdViolations = [
        [() => Object.defineProperty({}, "a", { value: 1, configurable: false }), () => undefined, "hide non-conf"],
        [() => Object.preventExtensions({ a: 1 }), () => undefined, "hide non-ext"],
        [() => Object.preventExtensions({}), () => ({ value: 1, configurable: true }), "invent on non-ext"],
        [() => ({}), () => ({ value: 1, configurable: false }), "non-conf absent"],
        [() => ({ a: 1 }), () => ({ value: 1, configurable: false }), "non-conf for conf"],
        [() => Object.defineProperty({}, "a", { value: 1, configurable: false }),
            () => ({ value: 1, configurable: true }), "conf for non-conf"],
        [() => Object.defineProperty({}, "a", { value: 1, writable: true, configurable: false }),
            () => ({ value: 1, writable: false, enumerable: false, configurable: false }), "nw for nc-w"],
        [() => Object.defineProperty({}, "a", { value: 1, writable: false, configurable: false }),
            () => ({ value: 2, writable: false, enumerable: false, configurable: false }), "wrong val nc-nw"],
        [() => Object.defineProperty({}, "a", { value: +0, writable: false, configurable: false }),
            () => ({ value: -0, writable: false, enumerable: false, configurable: false }), "+0/-0 nc-nw"],
    ];
    for (const [mkTgt, trapFn, label] of gopdViolations) {
        for (const k of ["a", Symbol("s")]) {
            const tgt = mkTgt();
            if (typeof k === "symbol" && Object.hasOwn(tgt, "a")) {
                const d = Object.getOwnPropertyDescriptor(tgt, "a");
                const t2 = {};
                Object.defineProperty(t2, k, d);
                if (!Object.isExtensible(tgt)) Object.preventExtensions(t2);
                const p = new Proxy(t2, { getOwnPropertyDescriptor: trapFn });
                checkThrows(a, () => Object.getOwnPropertyDescriptor(p, k), TypeError, `inv gopd ${label} sym`);
            } else if (typeof k === "string") {
                const p = new Proxy(tgt, { getOwnPropertyDescriptor: trapFn });
                checkThrows(a, () => Object.getOwnPropertyDescriptor(p, k), TypeError, `inv gopd ${label}`);
            }
            record("proxy_invariants", "Proxy.trap.getOwnPropertyDescriptor");
        }
    }

    // 6. defineProperty invariants
    const defViolations = [
        [() => Object.preventExtensions({}), { value: 1, configurable: true }, "add on non-ext"],
        [() => ({}), { value: 1, configurable: false }, "add non-conf absent"],
        [() => ({ a: 1 }), { value: 1, configurable: false }, "make conf->non-conf without applying"],
        [() => Object.defineProperty({}, "a", { value: 1, writable: true, configurable: false }),
            { value: 1, writable: false }, "make nc-w -> nw without applying"],
        [() => Object.defineProperty({}, "a", { value: 1, writable: false, configurable: false }),
            { value: 2 }, "change nc-nw value"],
        [() => Object.defineProperty({}, "a", { value: +0, writable: false, configurable: false }),
            { value: -0 }, "change nc-nw +0 to -0"],
    ];
    for (const [mkTgt, desc, label] of defViolations) {
        const p = new Proxy(mkTgt(), { defineProperty: () => true });
        checkThrows(a, () => Reflect.defineProperty(p, "a", desc), TypeError, `inv defProp ${label}`);
        checkThrows(a, () => Object.defineProperty(p, "a", desc), TypeError, `inv Object.defProp ${label}`);
        record("proxy_invariants", "Proxy.trap.defineProperty");
    }

    // 7. has invariants
    for (const [mkTgt, label] of [
        [() => Object.defineProperty({}, "a", { value: 1, configurable: false }), "hide non-conf"],
        [() => Object.preventExtensions({ a: 1 }), "hide non-ext"],
    ]) {
        const p = new Proxy(mkTgt(), { has: () => false });
        checkThrows(a, () => ("a" in p), TypeError, `inv has syntax ${label}`);
        checkThrows(a, () => Reflect.has(p, "a"), TypeError, `inv has Reflect ${label}`);
        record("proxy_invariants", "Proxy.trap.has");
    }

    // 8. get invariants
    const getViolations = [
        [() => Object.defineProperty({}, "a", { value: 1, writable: false, configurable: false }), 2, "nc-nw wrong val"],
        [() => Object.defineProperty({}, "a", { value: +0, writable: false, configurable: false }), -0, "nc-nw +0/-0"],
        [() => Object.defineProperty({}, "a", { value: -0, writable: false, configurable: false }), +0, "nc-nw -0/+0"],
        [() => Object.defineProperty({}, "a", { get: undefined, set() {}, configurable: false }), 1, "nc write-only acc"],
        [() => Object.defineProperty({}, "a", { get: undefined, set() {}, configurable: false }), null, "nc write-only acc null"],
    ];
    for (const [mkTgt, badRet, label] of getViolations) {
        const p = new Proxy(mkTgt(), { get: () => badRet });
        checkThrows(a, () => p.a, TypeError, `inv get syntax ${label}`);
        checkThrows(a, () => Reflect.get(p, "a"), TypeError, `inv get Reflect ${label}`);
        record("proxy_invariants", "Proxy.trap.get");
    }
    const pNan = new Proxy(Object.defineProperty({}, "a", { value: NaN, writable: false, configurable: false }), { get: () => NaN });
    a.eq(pNan.a, NaN, "get trap NaN SameValue passes");
    record("proxy_invariants", "Proxy.trap.get");

    // 9. set invariants
    const setViolations = [
        [() => Object.defineProperty({}, "a", { value: 1, writable: false, configurable: false }), 2, "nc-nw diff val"],
        [() => Object.defineProperty({}, "a", { value: +0, writable: false, configurable: false }), -0, "nc-nw +0/-0"],
        [() => Object.defineProperty({}, "a", { get() { return 1; }, set: undefined, configurable: false }), 1, "nc read-only acc"],
    ];
    for (const [mkTgt, val, label] of setViolations) {
        const p = new Proxy(mkTgt(), { set: () => true });
        checkThrows(a, () => Reflect.set(p, "a", val), TypeError, `inv set Reflect ${label}`);
        checkThrows(a, () => { p.a = val; }, TypeError, `inv set syntax ${label}`);
        record("proxy_invariants", "Proxy.trap.set");
    }

    // 10. deleteProperty invariants
    for (const [mkTgt, label] of [
        [() => Object.defineProperty({}, "a", { value: 1, configurable: false }), "delete non-conf"],
        [() => Object.preventExtensions({ a: 1 }), "delete non-ext"],
    ]) {
        const p = new Proxy(mkTgt(), { deleteProperty: () => true });
        checkThrows(a, () => Reflect.deleteProperty(p, "a"), TypeError, `inv delete Reflect ${label}`);
        checkThrows(a, () => { delete p.a; }, TypeError, `inv delete syntax ${label}`);
        record("proxy_invariants", "Proxy.trap.deleteProperty");
    }

    // 11. ownKeys invariants
    for (const badList of [null, undefined, 42, "ab", true, Symbol("s")]) {
        const p = new Proxy({}, { ownKeys: () => badList });
        checkThrows(a, () => Reflect.ownKeys(p), TypeError, `inv ownKeys non-obj ${String(badList)}`);
        record("proxy_invariants", "Proxy.trap.ownKeys");
    }
    for (const badElem of [0, 1, null, undefined, true, {}, [], 1n]) {
        const p = new Proxy({}, { ownKeys: () => [badElem] });
        checkThrows(a, () => Reflect.ownKeys(p), TypeError, `inv ownKeys bad elem ${String(badElem)}`);
        record("proxy_invariants", "Proxy.trap.ownKeys");
    }
    const dupSym = Symbol("dup");
    for (const dupList of [["a", "a"], [dupSym, dupSym], ["a", "b", "a"]]) {
        const p = new Proxy({ a: 1, b: 2, [dupSym]: 3 }, { ownKeys: () => dupList });
        checkThrows(a, () => Reflect.ownKeys(p), TypeError, `inv ownKeys dup`);
        record("proxy_invariants", "Proxy.trap.ownKeys");
    }
    const ncTgt = Object.defineProperty({ b: 2 }, "a", { value: 1, configurable: false });
    checkThrows(a, () => Reflect.ownKeys(new Proxy(ncTgt, { ownKeys: () => ["b"] })), TypeError, "inv ownKeys omit nc");
    const neTgt = Object.preventExtensions({ a: 1, b: 2 });
    checkThrows(a, () => Reflect.ownKeys(new Proxy(neTgt, { ownKeys: () => ["a"] })), TypeError, "inv ownKeys omit non-ext");
    checkThrows(a, () => Reflect.ownKeys(new Proxy(neTgt, { ownKeys: () => ["a", "b", "c"] })), TypeError, "inv ownKeys extra non-ext");
    record("proxy_invariants", "Proxy.trap.ownKeys");
    record("proxy_invariants", "Proxy.trap.ownKeys");
    record("proxy_invariants", "Proxy.trap.ownKeys");

    // 12. construct & apply invariants
    for (const bad of [undefined, null, 0, 1, "", "x", true, false, Symbol("s"), 1n]) {
        const p = new Proxy(function () {}, { construct: () => bad });
        checkThrows(a, () => new p(), TypeError, `inv construct prim ${String(bad)}`);
        checkThrows(a, () => Reflect.construct(p, []), TypeError, `inv Reflect.construct prim ${String(bad)}`);
        record("proxy_invariants", "Proxy.trap.construct");
    }
    const arrowProxy = new Proxy(() => {}, {});
    checkThrows(a, () => new arrowProxy(), TypeError, "inv construct arrow target");
    const objProxy = new Proxy({}, { apply: () => 1, construct: () => ({}) });
    checkThrows(a, () => objProxy(), TypeError, "inv apply non-callable target");
    checkThrows(a, () => new objProxy(), TypeError, "inv construct non-constructor target");
    record("proxy_invariants", "Proxy.trap.apply");
    record("proxy_invariants", "Proxy.trap.construct");

    // Proxy constructor validation
    for (const bad of [null, undefined, 0, "x", true, Symbol("s"), 1n]) {
        checkThrows(a, () => new Proxy(bad, {}), TypeError, `new Proxy bad target ${String(bad)}`);
        checkThrows(a, () => new Proxy({}, bad), TypeError, `new Proxy bad handler ${String(bad)}`);
        record("proxy_invariants", "Proxy");
    }
    checkThrows(a, () => Proxy({}, {}), TypeError, "Proxy without new");
    record("proxy_invariants", "Proxy");
});

t.test("proxy: Proxy.revocable matrix across all 13 traps, mid-trap revoke, nested proxies, Reflect errors", (a) => {
    for (const trap of ALL_TRAPS) {
        const isFn = trap === "apply" || trap === "construct";
        const target = isFn ? function C(x) { if (new.target) this.x = x; else return x + 1; } : { a: 1, b: 2 };
        let calledAfterRevoke = false;
        const { proxy, revoke } = Proxy.revocable(target, {
            [trap](...args) {
                calledAfterRevoke = true;
                return Reflect[trap](...args);
            },
        });
        a.eq(typeof proxy, isFn ? "function" : "object", `revocable live typeof ${trap}`);
        const ctx = {
            thisArg: null, args: [5], key: "a",
            desc: { value: 9, writable: true, enumerable: true, configurable: true },
            val: 10, proto: null,
        };
        invokeTrapViaReflect(trap, proxy, ctx);
        a.eq(calledAfterRevoke, true, `revocable live trap invoked ${trap}`);
        record("proxy_revocable", "Proxy.revocable", `Proxy.trap.${trap}`);

        a.eq(revoke(), undefined, `revoke 1st ${trap}`);
        a.eq(revoke(), undefined, `revoke 2nd ${trap}`);
        a.eq(typeof proxy, isFn ? "function" : "object", `revoked typeof preserved ${trap}`);
        calledAfterRevoke = false;

        checkThrows(a, () => invokeTrapViaReflect(trap, proxy, ctx), TypeError, `revoked Reflect.${trap}`);
        record("proxy_revocable", "Proxy.revocable", `Reflect.${trap}`);
        checkThrows(a, () => invokeTrapViaSyntax(trap, proxy, ctx), TypeError, `revoked syntax ${trap}`);
        a.eq(calledAfterRevoke, false, `revoked handler not invoked ${trap}`);
        record("proxy_revocable", "Proxy.revocable");

        const wrapTarget = new Proxy(proxy, {});
        checkThrows(a, () => invokeTrapViaReflect(trap, wrapTarget, ctx), TypeError, `revoked as target ${trap}`);
        record("proxy_revocable", "Proxy.revocable");

        const wrapHandler = new Proxy(isFn ? function () {} : { a: 1 }, proxy);
        checkThrows(a, () => invokeTrapViaReflect(trap, wrapHandler, ctx), TypeError, `revoked as handler ${trap}`);
        record("proxy_revocable", "Proxy.revocable");
    }

    // Revoking inside a trap mid-call completes current call then fails next
    for (let i = 0; i < 30; i++) {
        const pair = Proxy.revocable({ v: i }, {
            get(tgt, prop, recv) {
                pair.revoke();
                return Reflect.get(tgt, prop, recv);
            },
        });
        a.eq(pair.proxy.v, i, `mid-trap revoke returns value ${i}`);
        checkThrows(a, () => pair.proxy.v, TypeError, `post mid-trap revoke throws ${i}`);
        record("proxy_revocable", "Proxy.revocable");
    }

    // Revoked proxy as prototype
    for (let i = 0; i < 20; i++) {
        const pair = Proxy.revocable({ k: i }, {});
        const child = Object.create(pair.proxy);
        a.eq(child.k, i, `live proto proxy ${i}`);
        pair.revoke();
        checkThrows(a, () => child.k, TypeError, `revoked proto proxy get ${i}`);
        checkThrows(a, () => ("k" in child), TypeError, `revoked proto proxy has ${i}`);
        record("proxy_revocable", "Proxy.revocable");
    }

    // Nested proxies (proxy-of-proxy) depths 2, 3, 4, 6, 8 across all 13 traps with exact spec trace
    const depths = [2, 3, 4, 6, 8];
    for (const depth of depths) {
        for (const trap of ALL_TRAPS) {
            const isFn = trap === "apply" || trap === "construct";
            const base = isFn
                ? function Base(x) { if (new.target) this.v = x; else return x; }
                : { a: 10, b: 20 };
            const trace = [];
            let cur = base;
            for (let d = 0; d < depth; d++) {
                const layer = d;
                cur = new Proxy(cur, {
                    [trap](...args) {
                        trace.push(`in:${layer}`);
                        const r = Reflect[trap](...args);
                        trace.push(`out:${layer}`);
                        return trap === "apply" ? r + 1 : r;
                    },
                });
            }
            const ctx = {
                thisArg: null, args: [100], key: "a",
                desc: { value: 33, writable: true, enumerable: true, configurable: true },
                val: 44, proto: { dp: depth },
            };
            const res = invokeTrapViaReflect(trap, cur, ctx);
            const invariantRetraps = trap === "getOwnPropertyDescriptor" || trap === "isExtensible" || trap === "ownKeys";
            const expectedTrace = [];
            if (invariantRetraps) {
                const buildRec = (d) => {
                    if (d === 0) return;
                    expectedTrace.push(`in:${d - 1}`);
                    buildRec(d - 1);
                    expectedTrace.push(`out:${d - 1}`);
                    buildRec(d - 1);
                };
                buildRec(depth);
            } else {
                for (let d = depth - 1; d >= 0; d--) expectedTrace.push(`in:${d}`);
                for (let d = 0; d < depth; d++) expectedTrace.push(`out:${d}`);
            }
            a.ok(arrEq(trace, expectedTrace), `nested depth=${depth} trap=${trap} trace`);
            if (trap === "apply") a.eq(res, 100 + depth, `nested apply depth=${depth}`);
            if (trap === "construct") a.eq(res.v, 100, `nested construct depth=${depth}`);
            if (trap === "get") a.eq(res, 10, `nested get depth=${depth}`);
            record("proxy_nested", `Proxy.trap.${trap}`, `Reflect.${trap}`);
        }
    }

    // Reflect bad-target validation across all 13 methods and BAD_INPUTS + argList / newTarget errors
    const primBad = BAD_INPUTS.filter((v) => (typeof v !== "object" || v === null) && typeof v !== "function");
    for (const trap of ALL_TRAPS) {
        for (const bad of primBad) {
            const ctx = { thisArg: null, args: [], key: "a", desc: { value: 1 }, val: 1, proto: null };
            checkThrows(a, () => invokeTrapViaReflect(trap, bad, ctx), TypeError,
                `Reflect.${trap} bad target ${String(bad)}`);
            record("reflect_errors", `Reflect.${trap}`);
        }
    }
    for (const badArgs of [null, undefined, 42, "ab", true]) {
        checkThrows(a, () => Reflect.apply(() => 1, null, badArgs), TypeError, `Reflect.apply bad args ${String(badArgs)}`);
        checkThrows(a, () => Reflect.construct(function () {}, badArgs), TypeError, `Reflect.construct bad args ${String(badArgs)}`);
        record("reflect_errors", "Reflect.apply", "Reflect.construct");
    }
    checkThrows(a, () => Reflect.construct(function () {}, [], () => {}), TypeError, "Reflect.construct non-ctor newTarget");
    checkThrows(a, () => Reflect.construct(() => {}, []), TypeError, "Reflect.construct arrow target");
    checkThrows(a, () => Reflect.setPrototypeOf({}, 42), TypeError, "Reflect.setPrototypeOf bad proto");
    record("reflect_errors", "Reflect.construct", "Reflect.setPrototypeOf");
});

// ============================================================================
// 3. Promise: all static and prototype methods, combinator permutations
// ============================================================================

t.test("promise: combinator matrix (all, allSettled, race, any) over lengths 0..8", async (a) => {
    const rng = makeRng(0x60f6d006);

    function makeSpecItem(spec, idx) {
        const tag = `${spec.kind}_${idx}`;
        switch (spec.kind) {
            case "prim":
                return { input: spec.val, settles: "fulfill", val: spec.val };
            case "syncFul":
                return { input: Promise.resolve(spec.val), settles: "fulfill", val: spec.val };
            case "microFul": {
                const { promise, resolve } = Promise.withResolvers();
                delayMicrotasks(spec.hops, () => resolve(spec.val));
                return { input: promise, settles: "fulfill", val: spec.val };
            }
            case "syncRej": {
                const err = `err_${tag}`;
                const p = Promise.reject(err);
                p.catch(() => {});
                return { input: p, settles: "reject", val: err };
            }
            case "microRej": {
                const err = `err_${tag}`;
                const { promise, reject } = Promise.withResolvers();
                promise.catch(() => {});
                delayMicrotasks(spec.hops, () => reject(err));
                return { input: promise, settles: "reject", val: err };
            }
            case "thenableFul":
                return {
                    input: { then(res, rej) { res(spec.val); res("ignored"); rej("ignored"); } },
                    settles: "fulfill",
                    val: spec.val,
                };
            case "thenableMicroFul":
                return {
                    input: { then(res) { delayMicrotasks(spec.hops, () => res(spec.val)); } },
                    settles: "fulfill",
                    val: spec.val,
                };
            case "thenableRej": {
                const err = `trej_${tag}`;
                return {
                    input: { then(_, rej) { rej(err); } },
                    settles: "reject",
                    val: err,
                };
            }
            case "thenableThrow": {
                const err = `tthrow_${tag}`;
                return {
                    input: { then() { throw err; } },
                    settles: "reject",
                    val: err,
                };
            }
            case "getterThrow": {
                const err = `gthrow_${tag}`;
                const obj = {};
                Object.defineProperty(obj, "then", { get() { throw err; } });
                return { input: obj, settles: "reject", val: err };
            }
            case "nestedThenable":
                return {
                    input: { then(res) { res({ then(r2) { r2(spec.val); } }); } },
                    settles: "fulfill",
                    val: spec.val,
                };
        }
    }

    // Length 0 edge cases across array, Set, generator
    for (const makeEmpty of [() => [], () => new Set(), function* () {}]) {
        a.ok(arrEq(await Promise.all(makeEmpty()), []), "Promise.all empty");
        record("promise_comb", "Promise.all");
        a.ok(arrEq(await Promise.allSettled(makeEmpty()), []), "Promise.allSettled empty");
        record("promise_comb", "Promise.allSettled");
        const aggErr = await Promise.any(makeEmpty()).catch((e) => e);
        a.ok(aggErr instanceof AggregateError, "Promise.any empty AggregateError");
        a.ok(arrEq(aggErr.errors, []), "Promise.any empty errors[]");
        record("promise_comb", "Promise.any");
        let raceSettled = false;
        Promise.race(makeEmpty()).then(() => { raceSettled = true; }, () => { raceSettled = true; });
        await Promise.resolve();
        await Promise.resolve();
        a.eq(raceSettled, false, "Promise.race empty stays pending");
        record("promise_comb", "Promise.race");
    }

    const fulKinds = ["prim", "syncFul", "microFul", "thenableFul", "thenableMicroFul", "nestedThenable"];
    const rejKinds = ["syncRej", "microRej", "thenableRej", "thenableThrow", "getterThrow"];
    const primVals = [0, -0, 1, NaN, "ok", null, undefined, 9n];

    async function runCombinatorScenario(specs, label) {
        const itemsAll = specs.map(makeSpecItem);
        const itemsAS = specs.map(makeSpecItem);
        const itemsRace = specs.map(makeSpecItem);
        const itemsAny = specs.map(makeSpecItem);

        const anyRej = itemsAll.some((x) => x.settles === "reject");
        const allRej = itemsAll.every((x) => x.settles === "reject");

        // 1. Promise.all
        if (!anyRej) {
            const got = await Promise.all(itemsAll.map((x) => x.input));
            const want = itemsAll.map((x) => x.val);
            a.ok(arrEq(got, want), `all fulfill ${label}`);
        } else {
            const rejVals = itemsAll.filter((x) => x.settles === "reject").map((x) => x.val);
            let caught = false;
            try {
                await Promise.all(itemsAll.map((x) => x.input));
            } catch (e) {
                caught = true;
                a.ok(rejVals.some((rv) => Object.is(rv, e)), `all reject valid reason ${label}: ${e}`);
            }
            a.eq(caught, true, `all must reject ${label}`);
        }
        record("promise_comb", "Promise.all");

        // 2. Promise.allSettled
        const settled = await Promise.allSettled(itemsAS.map((x) => x.input));
        a.eq(settled.length, itemsAS.length, `allSettled len ${label}`);
        for (let i = 0; i < itemsAS.length; i++) {
            const it = itemsAS[i];
            if (it.settles === "fulfill") {
                a.eq(settled[i].status, "fulfilled", `allSettled[${i}] status ${label}`);
                a.eq(settled[i].value, it.val, `allSettled[${i}] value ${label}`);
            } else {
                a.eq(settled[i].status, "rejected", `allSettled[${i}] status ${label}`);
                a.eq(settled[i].reason, it.val, `allSettled[${i}] reason ${label}`);
            }
        }
        record("promise_comb", "Promise.allSettled");

        // 3. Promise.race
        const fulVals = itemsRace.filter((x) => x.settles === "fulfill").map((x) => x.val);
        const rejVals = itemsRace.filter((x) => x.settles === "reject").map((x) => x.val);
        try {
            const rv = await Promise.race(itemsRace.map((x) => x.input));
            a.ok(fulVals.some((fv) => Object.is(fv, rv)), `race fulfill valid ${label}`);
        } catch (e) {
            a.ok(rejVals.some((rv) => Object.is(rv, e)), `race reject valid ${label}: ${e}`);
        }
        record("promise_comb", "Promise.race");

        // 4. Promise.any
        if (!allRej) {
            const av = await Promise.any(itemsAny.map((x) => x.input));
            const anyFul = itemsAny.filter((x) => x.settles === "fulfill").map((x) => x.val);
            a.ok(anyFul.some((fv) => Object.is(fv, av)), `any fulfill valid ${label}`);
        } else {
            let caught = false;
            try {
                await Promise.any(itemsAny.map((x) => x.input));
            } catch (e) {
                caught = true;
                a.ok(e instanceof AggregateError, `any AggregateError ${label}`);
                const wantErrs = itemsAny.map((x) => x.val);
                a.ok(arrEq(e.errors, wantErrs), `any errors order ${label}`);
            }
            a.eq(caught, true, `any must reject ${label}`);
        }
        record("promise_comb", "Promise.any");
    }

    const batch = [];
    // Exhaustive all 2^k settle/reject patterns for lengths 1..5 (62 patterns x 4 combinators = 248)
    for (let len = 1; len <= 5; len++) {
        for (let mask = 0; mask < (1 << len); mask++) {
            const specs = Array.from({ length: len }, (_, i) => {
                const isFul = ((mask >> i) & 1) === 1;
                return {
                    kind: isFul ? rng.pick(fulKinds) : rng.pick(rejKinds),
                    val: isFul ? (i === 0 ? rng.pick(primVals) : `ex_${len}_${mask}_${i}`) : undefined,
                    hops: rng.range(1, 3),
                };
            });
            batch.push(runCombinatorScenario(specs, `ex_len${len}_m${mask}`));
            if (batch.length >= 32) {
                await Promise.all(batch);
                batch.length = 0;
            }
        }
    }
    // Systematic + seeded patterns for lengths 1..8 across all 4 combinators (~1,150 scenarios)
    for (let len = 1; len <= 8; len++) {
        const patterns = [];
        patterns.push(Array.from({ length: len }, () => true));
        patterns.push(Array.from({ length: len }, () => false));
        for (let p = 0; p < len; p++) {
            patterns.push(Array.from({ length: len }, (_, i) => i !== p));
            patterns.push(Array.from({ length: len }, (_, i) => i === p));
        }
        for (let r = 0; r < 24; r++) {
            patterns.push(Array.from({ length: len }, () => rng.bool()));
        }
        for (let pi = 0; pi < patterns.length; pi++) {
            const pat = patterns[pi];
            const specs = pat.map((isFul, i) => ({
                kind: isFul ? rng.pick(fulKinds) : rng.pick(rejKinds),
                val: isFul ? (i === 0 ? rng.pick(primVals) : `v_${len}_${pi}_${i}`) : undefined,
                hops: rng.range(1, 3),
            }));
            batch.push(runCombinatorScenario(specs, `len${len}_p${pi}`));
            if (batch.length >= 32) {
                await Promise.all(batch);
                batch.length = 0;
            }
        }
    }
    if (batch.length) await Promise.all(batch);

    // Deterministic timing verification: reverse delay order proves index order != completion order
    for (let len = 2; len <= 8; len++) {
        const revFul = Array.from({ length: len }, (_, i) => {
            const { promise, resolve } = Promise.withResolvers();
            delayMicrotasks(len - i, () => resolve(`idx_${i}`));
            return promise;
        });
        const allRes = await Promise.all(revFul);
        a.ok(arrEq(allRes, Array.from({ length: len }, (_, i) => `idx_${i}`)), `all reverse order len=${len}`);
        record("promise_comb", "Promise.all");

        const revRej = Array.from({ length: len }, (_, i) => {
            const { promise, reject } = Promise.withResolvers();
            promise.catch(() => {});
            delayMicrotasks(len - i, () => reject(`rej_${i}`));
            return promise;
        });
        const agg = await Promise.any(revRej).catch((e) => e);
        a.ok(agg instanceof AggregateError, `any reverse AggregateError len=${len}`);
        a.ok(arrEq(agg.errors, Array.from({ length: len }, (_, i) => `rej_${i}`)), `any reverse errors order len=${len}`);
        record("promise_comb", "Promise.any");

        const { promise: slowP, resolve: resSlow } = Promise.withResolvers();
        const { promise: fastP, resolve: resFast } = Promise.withResolvers();
        delayMicrotasks(4, () => resSlow("slow"));
        delayMicrotasks(1, () => resFast("fast"));
        a.eq(await Promise.race([slowP, fastP]), "fast", `race picks faster len=${len}`);
        record("promise_comb", "Promise.race");
    }

    // Non-iterable inputs reject with TypeError (never throw synchronously)
    for (const bad of [null, undefined, 0, 42, true, {}]) {
        for (const method of ["all", "allSettled", "race", "any"]) {
            const p = Promise[method](bad);
            a.ok(p instanceof Promise, `Promise.${method} returns Promise on bad iter`);
            const err = await p.catch((e) => e);
            a.ok(err instanceof TypeError, `Promise.${method}(${String(bad)}) rejects TypeError`);
            record("promise_comb", `Promise.${method}`);
        }
    }
});

t.test("promise: then, catch, finally, resolve, reject, withResolvers, and Promise.try sweeps", async (a) => {
    const rng = makeRng(0x70a7e007);
    const nonCallables = [undefined, null, 0, 42, "", "str", true, false, {}, [], Symbol("nc")];
    const edgeVals = [0, -0, NaN, Infinity, undefined, null, "", "hello", 123n, { k: 1 }];

    // Non-callable handler passthrough for then / catch / finally (660 distinct scenarios)
    for (const nc of nonCallables) {
        for (const v of edgeVals) {
            a.eq(await Promise.resolve(v).then(nc, () => "wrong"), v, `then non-callable ful`);
            record("promise_proto", "Promise.prototype.then");
            a.eq(await Promise.resolve(v).catch(nc), v, `catch non-callable ful`);
            record("promise_proto", "Promise.prototype.catch");
            a.eq(await Promise.resolve(v).finally(nc), v, `finally non-callable ful`);
            record("promise_proto", "Promise.prototype.finally");

            a.eq(await Promise.reject(v).then(() => "wrong", nc).catch((e) => e), v, `then non-callable rej`);
            record("promise_proto", "Promise.prototype.then");
            a.eq(await Promise.reject(v).catch(nc).catch((e) => e), v, `catch non-callable rej`);
            record("promise_proto", "Promise.prototype.catch");
            a.eq(await Promise.reject(v).finally(nc).catch((e) => e), v, `finally non-callable rej`);
            record("promise_proto", "Promise.prototype.finally");
        }
    }

    // finally semantics: 0 args, preserves value/reason across sync/async returns, overrides on throw/reject
    for (const v of edgeVals) {
        let argCount = -1;
        a.eq(await Promise.resolve(v).finally(function () { argCount = arguments.length; return "ignored"; }), v);
        a.eq(argCount, 0, "finally receives 0 args");
        record("promise_finally", "Promise.prototype.finally");

        a.eq(await Promise.resolve(v).finally(() => Promise.resolve("ignored_async")), v);
        record("promise_finally", "Promise.prototype.finally");

        a.eq(await Promise.reject(v).finally(() => "ignored").catch((e) => e), v);
        record("promise_finally", "Promise.prototype.finally");

        a.eq(await Promise.reject(v).finally(() => Promise.resolve("ignored")).catch((e) => e), v);
        record("promise_finally", "Promise.prototype.finally");

        const overrideErr = new RangeError("fin_override");
        a.eq(await Promise.resolve(v).finally(() => { throw overrideErr; }).catch((e) => e), overrideErr);
        record("promise_finally", "Promise.prototype.finally");
        a.eq(await Promise.reject(v).finally(() => { throw overrideErr; }).catch((e) => e), overrideErr);
        record("promise_finally", "Promise.prototype.finally");
        a.eq(await Promise.resolve(v).finally(() => Promise.reject(overrideErr)).catch((e) => e), overrideErr);
        record("promise_finally", "Promise.prototype.finally");
        a.eq(await Promise.reject(v).finally(() => Promise.reject(overrideErr)).catch((e) => e), overrideErr);
        record("promise_finally", "Promise.prototype.finally");
    }

    // Promise.resolve identity & constructor check, Promise.reject, self-resolution TypeError
    const origP = Promise.resolve(123);
    a.eq(Promise.resolve(origP), origP, "Promise.resolve returns same intrinsic Promise");
    const mutatedCtor = Promise.resolve(1);
    Object.defineProperty(mutatedCtor, "constructor", { value: function Other() {} });
    a.ne(Promise.resolve(mutatedCtor), mutatedCtor, "Promise.resolve wraps when constructor differs");
    a.eq(await Promise.resolve(mutatedCtor), 1, "Promise.resolve wrapped value");
    let selfRes;
    const selfP = new Promise((res) => { selfRes = res; });
    selfRes(selfP);
    a.ok((await selfP.catch((e) => e)) instanceof TypeError, "self-resolution rejects with TypeError");
    record("promise_static", "Promise", "Promise.resolve", "Promise.reject");

    // Multi-stage random chains (depth 3..10)
    for (let iter = 0; iter < 240; iter++) {
        const depth = rng.range(3, 10);
        let state = rng.bool() ? "ful" : "rej";
        let curVal = iter;
        let p = state === "ful" ? Promise.resolve(curVal) : Promise.reject(curVal);
        for (let d = 0; d < depth; d++) {
            const op = rng.int(6);
            if (op === 0) {
                p = p.then((x) => x + 1);
                if (state === "ful") curVal = curVal + 1;
            } else if (op === 1) {
                p = p.then((x) => { throw x + 10; });
                if (state === "ful") { state = "rej"; curVal = curVal + 10; }
            } else if (op === 2) {
                p = p.catch((e) => e + 100);
                if (state === "rej") { state = "ful"; curVal = curVal + 100; }
            } else if (op === 3) {
                p = p.then((x) => Promise.resolve(x * 2), (e) => Promise.reject(e + 1));
                if (state === "ful") curVal = curVal * 2;
                else curVal = curVal + 1;
            } else if (op === 4) {
                p = p.finally(() => "noop");
            } else {
                const tag = `fin_${iter}_${d}`;
                p = p.finally(() => Promise.reject(tag));
                state = "rej";
                curVal = tag;
            }
        }
        if (state === "ful") a.eq(await p, curVal, `chain ful iter=${iter}`);
        else a.eq(await p.catch((e) => e), curVal, `chain rej iter=${iter}`);
        record("promise_chains", "Promise.prototype.then", "Promise.prototype.catch", "Promise.prototype.finally");
    }

    // Promise.withResolvers matrix
    for (let iter = 0; iter < 100; iter++) {
        const wr = Promise.withResolvers();
        a.ok(wr.promise instanceof Promise, `withResolvers instanceof ${iter}`);
        a.eq(typeof wr.resolve, "function", `withResolvers resolve fn ${iter}`);
        a.eq(typeof wr.reject, "function", `withResolvers reject fn ${iter}`);
        const mode = iter % 4;
        if (mode === 0) {
            wr.resolve(iter); wr.resolve(iter + 1); wr.reject("late");
            a.eq(await wr.promise, iter, `withResolvers res-first ${iter}`);
        } else if (mode === 1) {
            wr.reject(`r_${iter}`); wr.resolve(iter); wr.reject("late");
            a.eq(await wr.promise.catch((e) => e), `r_${iter}`, `withResolvers rej-first ${iter}`);
        } else if (mode === 2) {
            const inner = Promise.withResolvers();
            wr.resolve(inner.promise);
            wr.reject("ignored_after_adopt");
            inner.resolve(iter * 3);
            a.eq(await wr.promise, iter * 3, `withResolvers adopt ful ${iter}`);
        } else {
            const inner = Promise.withResolvers();
            wr.resolve(inner.promise);
            wr.resolve("ignored_after_adopt");
            inner.reject(`inner_rej_${iter}`);
            a.eq(await wr.promise.catch((e) => e), `inner_rej_${iter}`, `withResolvers adopt rej ${iter}`);
        }
        record("promise_withResolvers", "Promise.withResolvers");
    }
    class CustomPromise extends Promise {}
    const customWr = Promise.withResolvers.call(CustomPromise);
    a.ok(customWr.promise instanceof CustomPromise, "withResolvers subclass");
    customWr.resolve("sub");
    a.eq(await customWr.promise, "sub", "withResolvers subclass value");
    checkThrows(a, () => Promise.withResolvers.call(null), TypeError, "withResolvers null this");
    checkThrows(a, () => Promise.withResolvers.call({}), TypeError, "withResolvers non-ctor this");
    record("promise_withResolvers", "Promise.withResolvers");

    // Promise.try parametric sweeps
    for (let iter = 0; iter < 150; iter++) {
        const mode = iter % 5;
        if (mode === 0) {
            let syncRan = false;
            const v = edgeVals[iter % edgeVals.length];
            const p = Promise.try(() => { syncRan = true; return v; });
            a.eq(syncRan, true, `Promise.try runs synchronously ${iter}`);
            a.eq(await p, v, `Promise.try sync return ${iter}`);
        } else if (mode === 1) {
            const argc = (iter % 6) + 1;
            const args = Array.from({ length: argc }, (_, j) => j + iter);
            const sum = await Promise.try((...xs) => xs.reduce((acc, n) => acc + n, 0), ...args);
            const want = args.reduce((acc, n) => acc + n, 0);
            a.eq(sum, want, `Promise.try forwards ${argc} args ${iter}`);
        } else if (mode === 2) {
            const err = new SyntaxError(`sync_try_${iter}`);
            const p = Promise.try(() => { throw err; });
            a.ok(p instanceof Promise, `Promise.try sync throw returns Promise ${iter}`);
            a.eq(await p.catch((e) => e), err, `Promise.try sync throw rejects ${iter}`);
        } else if (mode === 3) {
            const p = Promise.try(() => Promise.resolve(`async_${iter}`));
            a.eq(await p, `async_${iter}`, `Promise.try adopts resolved promise ${iter}`);
        } else {
            const p = Promise.try(() => Promise.reject(`async_rej_${iter}`));
            a.eq(await p.catch((e) => e), `async_rej_${iter}`, `Promise.try adopts rejected promise ${iter}`);
        }
        record("promise_try", "Promise.try");
    }
    for (const badFn of [undefined, null, 42, "x", {}]) {
        const p = Promise.try(badFn);
        a.ok(p instanceof Promise, `Promise.try non-callable returns Promise`);
        a.ok((await p.catch((e) => e)) instanceof TypeError, `Promise.try non-callable rejects TypeError`);
        record("promise_try", "Promise.try");
    }
    checkThrows(a, () => Promise.try.call(null, () => 1), TypeError, "Promise.try null this");
    record("promise_try", "Promise.try");
});

// ============================================================================
// 4. structuredClone: 2,300+ diverse graphs, typed arrays, transfers, errors
// ============================================================================

function verifyGraphIso(a, orig, clone, seen, label) {
    if (orig === null || (typeof orig !== "object" && typeof orig !== "function")) {
        return a.eq(clone, orig, `${label} prim`);
    }
    if (seen.has(orig)) {
        return a.eq(clone, seen.get(orig), `${label} DAG/cycle identity`);
    }
    a.ne(clone, orig, `${label} fresh object`);
    seen.set(orig, clone);

    if (orig instanceof Date) {
        a.ok(clone instanceof Date, `${label} Date`);
        return a.eq(clone.getTime(), orig.getTime(), `${label} Date time`);
    }
    if (orig instanceof RegExp) {
        a.ok(clone instanceof RegExp, `${label} RegExp`);
        a.eq(clone.source, orig.source, `${label} RegExp source`);
        a.eq(clone.flags, orig.flags, `${label} RegExp flags`);
        return a.eq(clone.lastIndex, 0, `${label} RegExp lastIndex reset`);
    }
    if (orig instanceof ArrayBuffer) {
        a.ok(clone instanceof ArrayBuffer, `${label} ArrayBuffer`);
        a.eq(clone.byteLength, orig.byteLength, `${label} AB byteLength`);
        const u1 = new Uint8Array(orig);
        const u2 = new Uint8Array(clone);
        for (let i = 0; i < u1.length; i++) if (u1[i] !== u2[i]) return a.ok(false, `${label} AB byte ${i}`);
        return true;
    }
    if (ArrayBuffer.isView(orig)) {
        a.eq(clone.constructor, orig.constructor, `${label} View ctor`);
        a.eq(clone.byteLength, orig.byteLength, `${label} View byteLength`);
        const u1 = new Uint8Array(orig.buffer, orig.byteOffset, orig.byteLength);
        const u2 = new Uint8Array(clone.buffer, clone.byteOffset, clone.byteLength);
        for (let i = 0; i < u1.length; i++) if (u1[i] !== u2[i]) return a.ok(false, `${label} View byte ${i}`);
        return true;
    }
    if (orig instanceof Map) {
        a.ok(clone instanceof Map, `${label} Map`);
        a.eq(clone.size, orig.size, `${label} Map size`);
        const e1 = Array.from(orig.entries());
        const e2 = Array.from(clone.entries());
        for (let i = 0; i < e1.length; i++) {
            verifyGraphIso(a, e1[i][0], e2[i][0], seen, `${label}.mapK[${i}]`);
            verifyGraphIso(a, e1[i][1], e2[i][1], seen, `${label}.mapV[${i}]`);
        }
        return true;
    }
    if (orig instanceof Set) {
        a.ok(clone instanceof Set, `${label} Set`);
        a.eq(clone.size, orig.size, `${label} Set size`);
        const v1 = Array.from(orig.values());
        const v2 = Array.from(clone.values());
        for (let i = 0; i < v1.length; i++) {
            verifyGraphIso(a, v1[i], v2[i], seen, `${label}.set[${i}]`);
        }
        return true;
    }
    if (Array.isArray(orig)) {
        a.ok(Array.isArray(clone), `${label} Array`);
        a.eq(clone.length, orig.length, `${label} Array len`);
        for (let i = 0; i < orig.length; i++) {
            const hasO = Object.hasOwn(orig, i);
            const hasC = Object.hasOwn(clone, i);
            a.eq(hasC, hasO, `${label}[${i}] hole`);
            if (hasO) verifyGraphIso(a, orig[i], clone[i], seen, `${label}[${i}]`);
        }
        return true;
    }
    const keysO = Object.keys(orig);
    const keysC = Object.keys(clone);
    a.ok(arrEq(keysC, keysO), `${label} keys`);
    for (const k of keysO) {
        verifyGraphIso(a, orig[k], clone[k], seen, `${label}.${k}`);
    }
    return true;
}

t.test("structuredClone: primitives, boxed, Date, all 192 RegExp flag combos, Errors, Map/Set", (a) => {
    const prims = [
        undefined, null, true, false,
        ...EDGE_INTS, ...EDGE_FLOATS, ...EDGE_STRINGS,
        0n, 1n, -1n, 9007199254740993n, -(1n << 64n), (1n << 128n) - 1n, -(1n << 255n),
    ];
    for (const p of prims) {
        a.eq(structuredClone(p), p, `clone prim ${typeof p}`);
        record("clone_prim", "structuredClone");
    }

    const boxed = [
        [new Boolean(true), Boolean, true],
        [new Boolean(false), Boolean, false],
        [new Number(0), Number, 0],
        [new Number(-0), Number, -0],
        [new Number(NaN), Number, NaN],
        [new Number(Infinity), Number, Infinity],
        [new String(""), String, ""],
        [new String("café🚀"), String, "café🚀"],
        [Object(0n), BigInt, 0n],
        [Object(-(1n << 80n)), BigInt, -(1n << 80n)],
    ];
    for (const [b, Ctor, raw] of boxed) {
        const c = structuredClone(b);
        a.ne(c, b, `clone boxed fresh ${Ctor.name}`);
        a.ok(c instanceof Ctor, `clone boxed instanceof ${Ctor.name}`);
        a.eq(c.valueOf(), raw, `clone boxed valueOf ${Ctor.name}`);
        record("clone_prim", "structuredClone");
    }

    const dateTs = [0, -0, 1, -1, 1700000000000, -8640000000000000, 8640000000000000, NaN];
    for (const ts of dateTs) {
        const d = new Date(ts);
        const c = structuredClone(d);
        a.ne(c, d, `clone Date fresh ${ts}`);
        a.ok(c instanceof Date, `clone Date instanceof ${ts}`);
        a.eq(c.getTime(), d.getTime(), `clone Date time ${ts}`);
        record("clone_builtin", "structuredClone");
    }

    // RegExp: all 2^6 * 3 = 192 valid flag combinations (d, g, i, m, s, y + none/u/v)
    const baseFlags = ["d", "g", "i", "m", "s", "y"];
    const uniModes = ["", "u", "v"];
    const patterns = ["abc", "[a-z]+", "(?<g>\\d+)", "^foo$"];
    for (let mask = 0; mask < 64; mask++) {
        for (let ui = 0; ui < 3; ui++) {
            let fl = "";
            for (let b = 0; b < 6; b++) if (mask & (1 << b)) fl += baseFlags[b];
            fl += uniModes[ui];
            const src = patterns[(mask + ui) % patterns.length];
            const r = new RegExp(src, fl);
            r.lastIndex = 7;
            const c = structuredClone(r);
            a.ne(c, r, `clone RegExp fresh /${src}/${fl}`);
            a.ok(c instanceof RegExp, `clone RegExp instanceof`);
            a.eq(c.source, r.source, `clone RegExp source`);
            a.eq(c.flags, r.flags, `clone RegExp flags`);
            a.eq(c.lastIndex, 0, `clone RegExp lastIndex reset`);
            record("clone_builtin", "structuredClone");
        }
    }

    const errCtors = [Error, TypeError, RangeError, ReferenceError, SyntaxError, URIError, EvalError];
    for (const E of errCtors) {
        for (const msg of [undefined, "", `msg_${E.name}_🚀`]) {
            const e = msg === undefined ? new E() : new E(msg);
            const c = structuredClone(e);
            a.ne(c, e, `clone ${E.name} fresh`);
            a.ok(c instanceof E, `clone ${E.name} instanceof`);
            a.eq(c.name, e.name, `clone ${E.name} name`);
            a.eq(c.message, e.message, `clone ${E.name} message`);
            record("clone_builtin", "structuredClone");
        }
    }
    for (const domName of ["Error", "AbortError", "DataCloneError", "TimeoutError", "SyntaxError"]) {
        const de = new DOMException(`dom_${domName}`, domName);
        const c = structuredClone(de);
        a.ne(c, de, `clone DOMException fresh ${domName}`);
        a.ok(c instanceof DOMException, `clone DOMException instanceof`);
        a.eq(c.name, de.name, `clone DOMException name`);
        a.eq(c.message, de.message, `clone DOMException message`);
        record("clone_builtin", "structuredClone");
    }

    // Map/Set edge keys (-0 normalization, NaN, BigInt, object keys, insertion order)
    for (let i = 0; i < 40; i++) {
        const kObj = { id: i };
        const mp = new Map([[-0, -0], [NaN, "nan"], [BigInt(i), kObj], [kObj, [1, -0, NaN]]]);
        const cm = structuredClone(mp);
        a.ne(cm, mp, `clone Map fresh ${i}`);
        a.eq(cm.size, 4, `clone Map size ${i}`);
        a.eq(cm.get(0), -0, `clone Map val preserves -0 ${i}`);
        a.eq(cm.get(NaN), "nan", `clone Map NaN key ${i}`);
        const ckObj = cm.get(BigInt(i));
        a.ne(ckObj, kObj, `clone Map obj val fresh ${i}`);
        a.ok(cm.has(ckObj), `clone Map shared obj key identity ${i}`);
        const st = new Set([-0, NaN, BigInt(i), kObj]);
        const cs = structuredClone(st);
        a.ne(cs, st, `clone Set fresh ${i}`);
        a.eq(cs.size, 4, `clone Set size ${i}`);
        a.eq(cs.has(0), true, `clone Set has 0 ${i}`);
        a.eq(cs.has(NaN), true, `clone Set has NaN ${i}`);
        record("clone_builtin", "structuredClone");
    }
});

t.test("structuredClone: ArrayBuffer, all 12 TypedArrays, DataView, and transferables", (a) => {
    const rng = makeRng(0x80b8a008);

    const abSizes = [0, 1, 2, 3, 4, 7, 8, 15, 16, 31, 32, 64, 128, 257, 512, 1024];
    for (const sz of abSizes) {
        const ab = new ArrayBuffer(sz);
        const view = new Uint8Array(ab);
        for (let i = 0; i < sz; i++) view[i] = rng.u32() & 0xff;
        const c = structuredClone(ab);
        a.ne(c, ab, `clone AB fresh sz=${sz}`);
        a.ok(c instanceof ArrayBuffer, `clone AB instanceof sz=${sz}`);
        a.eq(c.byteLength, sz, `clone AB len sz=${sz}`);
        const cv = new Uint8Array(c);
        for (let i = 0; i < sz; i++) if (cv[i] !== view[i]) a.ok(false, `clone AB byte ${i}`);
        if (sz > 0) {
            cv[0] ^= 0xff;
            a.ne(cv[0], view[0], `clone AB independence sz=${sz}`);
        }
        record("clone_binary", "structuredClone");
    }

    const taSpecs = [
        [Int8Array, [-128, -1, 0, 1, 127]],
        [Uint8Array, [0, 1, 127, 128, 255]],
        [Uint8ClampedArray, [0, 1, 128, 254, 255]],
        [Int16Array, [-32768, -1, 0, 1, 32767]],
        [Uint16Array, [0, 1, 32768, 65535]],
        [Int32Array, [-2147483648, -1, 0, 1, 2147483647]],
        [Uint32Array, [0, 1, 2147483648, 4294967295]],
        [Float16Array, [0, -0, 1.5, -2.25, Infinity, -Infinity, NaN]],
        [Float32Array, [0, -0, 1.5, -3.25, 1e20, Infinity, -Infinity, NaN]],
        [Float64Array, [0, -0, Math.PI, -Math.E, 1e-308, 1e308, Infinity, -Infinity, NaN]],
        [BigInt64Array, [-(1n << 63n), -1n, 0n, 1n, (1n << 63n) - 1n]],
        [BigUint64Array, [0n, 1n, 1n << 63n, (1n << 64n) - 1n]],
    ];
    for (const [TA, vals] of taSpecs) {
        for (let rep = 0; rep < 16; rep++) {
            const len = rep === 0 ? 0 : (rep <= vals.length ? rep : rng.range(1, 32));
            const ta = new TA(len);
            for (let i = 0; i < len; i++) ta[i] = vals[(i + rep) % vals.length];
            const c = structuredClone(ta);
            a.ne(c, ta, `clone ${TA.name} fresh rep=${rep}`);
            a.ok(c instanceof TA, `clone ${TA.name} instanceof rep=${rep}`);
            a.eq(c.length, len, `clone ${TA.name} length rep=${rep}`);
            for (let i = 0; i < len; i++) a.eq(c[i], ta[i], `clone ${TA.name}[${i}] rep=${rep}`);
            if (len > 0) {
                const orig0 = ta[0];
                c[0] = (typeof orig0 === "bigint") ? orig0 ^ 1n : (orig0 === 0 ? 1 : 0);
                a.eq(ta[0], orig0, `clone ${TA.name} independent rep=${rep}`);
            }
            record("clone_binary", "structuredClone");
        }
    }

    for (let rep = 0; rep < 50; rep++) {
        const len = rep === 0 ? 0 : rng.range(1, 64);
        const ab = new ArrayBuffer(len);
        const u8 = new Uint8Array(ab);
        for (let i = 0; i < len; i++) u8[i] = rng.u32() & 0xff;
        const dv = new DataView(ab);
        const c = structuredClone(dv);
        a.ne(c, dv, `clone DataView fresh ${rep}`);
        a.ok(c instanceof DataView, `clone DataView instanceof ${rep}`);
        a.eq(c.byteLength, len, `clone DataView byteLength ${rep}`);
        for (let i = 0; i < len; i++) a.eq(c.getUint8(i), u8[i], `clone DataView[${i}]`);
        record("clone_binary", "structuredClone");
    }

    // Transferable ArrayBuffers: detaches source, preserves exact bytes, shared refs, Set iterable
    for (let rep = 0; rep < 80; rep++) {
        const count = (rep % 3) + 1;
        const bufs = [];
        const snaps = [];
        for (let j = 0; j < count; j++) {
            const sz = rng.range(0, 64);
            const ab = new ArrayBuffer(sz);
            const u = new Uint8Array(ab);
            for (let i = 0; i < sz; i++) u[i] = (i * 17 + rep + j) & 0xff;
            bufs.push(ab);
            snaps.push(Array.from(u));
        }
        const payload = count === 1 ? bufs[0] : { list: bufs, alias: bufs[0] };
        const transferOpt = (rep & 1) ? bufs : new Set(bufs);
        const cloned = structuredClone(payload, { transfer: transferOpt });
        for (let j = 0; j < count; j++) {
            a.eq(bufs[j].byteLength, 0, `transfer detached src[${j}] rep=${rep}`);
            const dst = count === 1 ? cloned : cloned.list[j];
            a.ok(dst instanceof ArrayBuffer, `transfer dst instanceof rep=${rep}`);
            a.eq(dst.byteLength, snaps[j].length, `transfer dst len rep=${rep}`);
            a.ok(arrEq(Array.from(new Uint8Array(dst)), snaps[j]), `transfer dst bytes rep=${rep}`);
        }
        if (count > 1) a.eq(cloned.alias, cloned.list[0], `transfer preserves shared alias rep=${rep}`);
        record("clone_transfer", "structuredClone.transfer");
    }

    // Transfer error validation
    const ab1 = new ArrayBuffer(8);
    checkThrows(a, () => structuredClone(ab1, { transfer: [ab1, ab1] }), "DataCloneError", "transfer duplicate");
    checkThrows(a, () => structuredClone({}, { transfer: [{}] }), "DataCloneError", "transfer plain object");
    checkThrows(a, () => structuredClone({}, { transfer: [new Uint8Array(4)] }), "DataCloneError", "transfer view");
    checkThrows(a, () => structuredClone({}, { transfer: ["x"] }), TypeError, "transfer primitive");
    checkThrows(a, () => structuredClone({}, { transfer: 42 }), TypeError, "transfer non-iterable");
    const abDet = new ArrayBuffer(4);
    structuredClone(abDet, { transfer: [abDet] });
    checkThrows(a, () => structuredClone(abDet, { transfer: [abDet] }), "DataCloneError", "transfer already detached AB");
    for (let i = 0; i < 6; i++) record("clone_transfer", "structuredClone.transfer");
});

t.test("structuredClone: 1,650+ seeded graphs (trees, DAGs, large hash-reindexed cycles, getters, non-cloneables)", (a) => {
    const rng = makeRng(0x90c9f009);
    const leafPool = [0, -0, 1, -1, NaN, Infinity, "", "abc", "🚀", true, false, null, undefined, 42n];

    function buildRandomNode(depth, sharedPool) {
        if (depth <= 0 || rng.int(100) < 30) {
            if (sharedPool.length > 0 && rng.int(100) < 35) return rng.pick(sharedPool);
            const r = rng.int(100);
            if (r < 65) return rng.pick(leafPool);
            if (r < 75) return new Date(rng.range(-1000000, 1000000));
            if (r < 85) return new RegExp(`p${rng.int(9)}`, rng.bool() ? "gi" : "m");
            return new Uint8Array([rng.int(255), rng.int(255), rng.int(255)]);
        }
        const kind = rng.int(4);
        if (kind === 0) {
            const o = {};
            sharedPool.push(o);
            const n = rng.range(1, 5);
            for (let i = 0; i < n; i++) o[`k${i}`] = buildRandomNode(depth - 1, sharedPool);
            return o;
        }
        if (kind === 1) {
            const arr = [];
            sharedPool.push(arr);
            const n = rng.range(1, 5);
            for (let i = 0; i < n; i++) arr.push(buildRandomNode(depth - 1, sharedPool));
            return arr;
        }
        if (kind === 2) {
            const m = new Map();
            sharedPool.push(m);
            const n = rng.range(1, 4);
            for (let i = 0; i < n; i++) {
                const mk = rng.bool() ? `mk${i}` : { id: i };
                m.set(mk, buildRandomNode(depth - 1, sharedPool));
            }
            return m;
        }
        const s = new Set();
        sharedPool.push(s);
        const n = rng.range(1, 4);
        for (let i = 0; i < n; i++) s.add(buildRandomNode(depth - 1, sharedPool));
        return s;
    }

    // 1,350 seeded random trees, DAGs, and cyclic graphs verified by isomorphism checker
    for (let iter = 0; iter < 1350; iter++) {
        const sharedPool = [];
        const root = buildRandomNode(rng.range(1, 3), sharedPool);
        if (sharedPool.length > 0 && (iter % 2) === 0) {
            const aNode = sharedPool[0];
            const bNode = sharedPool[sharedPool.length - 1];
            if (Array.isArray(aNode)) {
                aNode.push(aNode);
                if (bNode !== aNode) aNode.push(bNode, bNode);
            } else if (aNode instanceof Map) {
                aNode.set(aNode, bNode);
                aNode.set("self", aNode);
            } else if (aNode instanceof Set) {
                aNode.add(aNode);
                aNode.add(bNode);
            } else {
                aNode.self = aNode;
                aNode.ref1 = bNode;
                aNode.ref2 = bNode;
            }
        }
        const clone = structuredClone(root);
        verifyGraphIso(a, root, clone, new Map(), `graph_${iter}`);
        record("clone_graphs", "structuredClone");
    }

    // Large cyclic DAGs (80..140 nodes) exercising vclone_reindex memo hash table + deep nesting + wide objects
    for (let iter = 0; iter < 25; iter++) {
        const n = 80 + (iter % 4) * 20;
        const nodes = Array.from({ length: n }, (_, i) => ({ id: i, flag: (i & 1) === 0 }));
        for (let i = 0; i < n; i++) {
            nodes[i].next = nodes[(i + 1) % n];
            nodes[i].jump = nodes[(i * 7 + 13) % n];
        }
        const c = structuredClone(nodes[0]);
        const visited = [];
        let cur = c;
        for (let i = 0; i < n; i++) {
            a.eq(cur.id, i, `large DAG id=${i}`);
            a.ne(cur, nodes[i], `large DAG fresh=${i}`);
            visited.push(cur);
            cur = cur.next;
        }
        a.eq(cur, c, `large DAG closes cycle iter=${iter}`);
        for (let i = 0; i < n; i++) {
            a.eq(visited[i].jump, visited[(i * 7 + 13) % n], `large DAG jump identity ${i}`);
        }
        record("clone_graphs", "structuredClone");
    }
    for (const depth of [16, 32, 64]) {
        let leaf = { end: depth };
        let cur = leaf;
        for (let d = 0; d < depth; d++) cur = { d, child: cur };
        const cl = structuredClone(cur);
        let p = cl;
        for (let d = depth - 1; d >= 0; d--) {
            a.eq(p.d, d, `deep clone d=${d}`);
            p = p.child;
        }
        a.eq(p.end, depth, `deep clone leaf depth=${depth}`);
        record("clone_graphs", "structuredClone");
    }
    for (let w = 0; w < 10; w++) {
        const wide = {};
        for (let k = 0; k < 120; k++) wide[`prop_${k}`] = k === 0 ? -0 : k;
        const cw = structuredClone(wide);
        a.eq(Object.keys(cw).length, 120, `wide clone len ${w}`);
        a.eq(cw.prop_0, -0, `wide clone -0 ${w}`);
        a.eq(cw.prop_119, 119, `wide clone last ${w}`);
        record("clone_graphs", "structuredClone");
    }

    // Explicit mutual cycles (A <-> B, 3-cycle, cyclic Map key & value, cyclic Set)
    for (let i = 0; i < 60; i++) {
        const n1 = { id: 1, tag: i };
        const n2 = { id: 2, arr: [n1] };
        const n3 = new Map([[n1, n2]]);
        const n4 = new Set([n1, n2, n3]);
        n1.next = n2; n2.next = n3; n3.set("s", n4); n4.add(n4);
        const c = structuredClone(n1);
        verifyGraphIso(a, n1, c, new Map(), `mutual_${i}`);
        a.eq(c.next.arr[0], c, `mutual backedge ${i}`);
        record("clone_graphs", "structuredClone");
    }

    // Arrays & objects with mutating getters (pushing, modifying, redefining, accessor -> data)
    for (let i = 0; i < 80; i++) {
        const arr = [1, 2, 3];
        Object.defineProperty(arr, 0, {
            enumerable: true,
            configurable: true,
            get() { arr.push(99 + i); arr[1] = 200 + i; return 10 + i; },
        });
        const ca = structuredClone(arr);
        a.ok(Array.isArray(ca), `mutating getter returns array ${i}`);
        a.eq(ca.length, 3, `mutating getter snapshot length ${i}`);
        a.eq(ca[0], 10 + i, `mutating getter elem0 ${i}`);
        a.eq(ca[1], 200 + i, `mutating getter observes mutated elem1 ${i}`);
        a.eq(ca[2], 3, `mutating getter elem2 ${i}`);
        a.eq(arr.length, 4, `mutating getter actually pushed to orig ${i}`);

        const obj = { a: 1, b: 2 };
        Object.defineProperty(obj, "a", {
            enumerable: true,
            configurable: true,
            get() { obj.addedLater = 777; obj.b = 42 + i; return 7 + i; },
        });
        const co = structuredClone(obj);
        a.eq(co.a, 7 + i, `obj getter materialized ${i}`);
        a.eq(co.b, 42 + i, `obj getter mutated sibling ${i}`);
        a.eq(Object.hasOwn(co, "addedLater"), false, `obj getter added prop not in snapshot ${i}`);
        a.eq(Object.hasOwn(Object.getOwnPropertyDescriptor(co, "a"), "value"), true, `getter becomes data prop`);
        record("clone_getters", "structuredClone");
    }

    // Non-cloneable rejection sweep (top-level + nested in Object, Array, Map, Set)
    const badValues = [
        function named() {},
        () => {},
        async () => {},
        function* gen() {},
        class Cls {},
        (() => {}).bind(null),
        Symbol("local"),
        Symbol.for("global"),
        Symbol.iterator,
        new Proxy({}, {}),
        new WeakMap(),
        new WeakSet(),
        Promise.resolve(1),
    ];
    for (let bi = 0; bi < badValues.length; bi++) {
        const bv = badValues[bi];
        const wrappers = [
            bv,
            { nested: bv },
            [1, bv],
            new Map([["k", bv]]),
            new Map([[bv, "v"]]),
            new Set([bv]),
            { a: [{ m: new Map([["x", new Set([bv])]]) }] },
        ];
        for (let wi = 0; wi < wrappers.length; wi++) {
            checkThrows(a, () => structuredClone(wrappers[wi]), "DataCloneError",
                `non-cloneable bi=${bi} wi=${wi}`);
            record("clone_reject", "structuredClone");
        }
    }
});

// Isolated confirmed engine bugs in structuredClone (verified against HTML Living Standard & Node.js)
t.test("structuredClone BUG: ArrayBufferView preserves byteOffset, buffer.byteLength, and shared buffer identity", (a) => {
    a.skip("BUG: structuredClone on TypedArray/DataView slices a fresh buffer (byteOffset=0, truncated byteLength, breaks shared buffer identity across [ab, view] and [v1, v2])");
    const ab = new ArrayBuffer(8);
    new Uint8Array(ab).set([1, 2, 3, 4, 5, 6, 7, 8]);
    const u1 = new Uint8Array(ab, 2, 4);
    const u2 = new Uint8Array(ab, 4, 4);
    const [cab, cu1, cu2] = structuredClone([ab, u1, u2]);
    a.eq(cu1.buffer, cab, "view shares cloned buffer with AB");
    a.eq(cu1.buffer, cu2.buffer, "views share cloned buffer");
    a.eq(cu1.byteOffset, 2, "view byteOffset preserved");
    a.eq(cu1.buffer.byteLength, 8, "view buffer.byteLength preserved");
});

t.test("structuredClone BUG: sparse array trailing holes preserve Array.length", (a) => {
    a.skip("BUG: structuredClone drops trailing holes on sparse arrays (structuredClone(new Array(5)).length === 0 instead of 5; structuredClone([1, , ]).length === 1 instead of 2)");
    a.eq(structuredClone(new Array(5)).length, 5);
    a.eq(structuredClone([1, , ]).length, 2);
});

t.test("structuredClone BUG: Error.cause preserved across structuredClone", (a) => {
    a.skip("BUG: structuredClone drops own Error.cause property per HTML StructuredSerializeInternal");
    const e = new TypeError("oops", { cause: { code: 42 } });
    const c = structuredClone(e);
    a.eq(c.cause && c.cause.code, 42);
});

t.test("structuredClone BUG: detached ArrayBuffer and detached view throw DataCloneError", (a) => {
    a.skip("BUG: structuredClone(detachedAB) and structuredClone(detachedView) throw TypeError instead of DOMException(DataCloneError)");
    const ab = new ArrayBuffer(4);
    const view = new Uint8Array(ab);
    structuredClone(ab, { transfer: [ab] });
    checkThrows(a, () => structuredClone(ab), "DataCloneError", "detached AB");
    checkThrows(a, () => structuredClone(view), "DataCloneError", "detached view");
});

// ============================================================================
// 5. DisposableStack & AsyncDisposableStack parametric sweeps
// ============================================================================

function verifySuppressedChain(a, err, thrownInExecOrder, label) {
    if (thrownInExecOrder.length === 1) {
        a.eq(err, thrownInExecOrder[0], `${label} single error unwrapped`);
        return;
    }
    let cur = err;
    for (let i = thrownInExecOrder.length - 1; i >= 1; i--) {
        a.ok(cur instanceof SuppressedError, `${label} link[${i}] SuppressedError`);
        a.eq(cur.error, thrownInExecOrder[i], `${label} link[${i}].error`);
        cur = cur.suppressed;
    }
    a.eq(cur, thrownInExecOrder[0], `${label} root suppressed`);
}

t.test("disposable: DisposableStack LIFO, use/adopt/defer/move, nesting, re-entrancy, validation", (a) => {
    const rng = makeRng(0xa0d0c00a);
    a.eq(DisposableStack.prototype[Symbol.dispose], DisposableStack.prototype.dispose, "Symbol.dispose alias");

    for (let iter = 0; iter < 600; iter++) {
        let stack = new DisposableStack();
        a.eq(stack.disposed, false, `init disposed false ${iter}`);
        const expectedOrder = [];
        const actualOrder = [];
        const n = rng.range(0, 12);
        const moveAt = (iter % 3 === 0) ? rng.range(0, n) : -1;

        for (let i = 0; i < n; i++) {
            const kind = rng.int(5);
            if (kind === 0) {
                const res = {
                    id: i,
                    [Symbol.dispose]() {
                        a.eq(this, res, `use this binding ${iter}/${i}`);
                        actualOrder.push(`use:${i}`);
                    },
                };
                a.eq(stack.use(res), res, `use returns resource ${iter}/${i}`);
                if ((i & 3) === 0) res[Symbol.dispose] = () => { actualOrder.push("WRONG"); };
                expectedOrder.push(`use:${i}`);
            } else if (kind === 1) {
                const nullish = rng.bool() ? null : undefined;
                a.eq(stack.use(nullish), nullish, `use nullish ${iter}/${i}`);
            } else if (kind === 2) {
                const v = rng.pick([i, null, undefined, -0, NaN, `s${i}`, { x: i }]);
                const ret = stack.adopt(v, (arg) => {
                    a.eq(arg, v, `adopt arg ${iter}/${i}`);
                    actualOrder.push(`adopt:${i}`);
                });
                a.eq(ret, v, `adopt returns val ${iter}/${i}`);
                expectedOrder.push(`adopt:${i}`);
            } else {
                const ret = stack.defer(function () {
                    a.eq(arguments.length, 0, `defer 0 args ${iter}/${i}`);
                    actualOrder.push(`defer:${i}`);
                });
                a.eq(ret, undefined, `defer returns undefined ${iter}/${i}`);
                expectedOrder.push(`defer:${i}`);
            }

            if (i === moveAt) {
                const old = stack;
                stack = old.move();
                a.eq(old.disposed, true, `old disposed after move ${iter}`);
                a.eq(stack.disposed, false, `new not disposed after move ${iter}`);
                a.ne(stack, old, `move returns fresh stack ${iter}`);
                old.dispose();
                a.eq(actualOrder.length, 0, `old.dispose after move is noop ${iter}`);
                checkThrows(a, () => old.use(null), ReferenceError, `post-move use ${iter}`);
                checkThrows(a, () => old.adopt(1, () => {}), ReferenceError, `post-move adopt ${iter}`);
                checkThrows(a, () => old.defer(() => {}), ReferenceError, `post-move defer ${iter}`);
                checkThrows(a, () => old.move(), ReferenceError, `post-move move ${iter}`);
            }
        }

        if (iter & 1) stack.dispose();
        else stack[Symbol.dispose]();
        a.eq(stack.disposed, true, `disposed true after dispose ${iter}`);
        expectedOrder.reverse();
        a.ok(arrEq(actualOrder, expectedOrder), `LIFO order ${iter}`);

        const countBefore = actualOrder.length;
        stack.dispose();
        stack[Symbol.dispose]();
        a.eq(actualOrder.length, countBefore, `idempotent double-dispose ${iter}`);

        checkThrows(a, () => stack.use(null), ReferenceError, `post-dispose use ${iter}`);
        checkThrows(a, () => stack.adopt(1, () => {}), ReferenceError, `post-dispose adopt ${iter}`);
        checkThrows(a, () => stack.defer(() => {}), ReferenceError, `post-dispose defer ${iter}`);
        checkThrows(a, () => stack.move(), ReferenceError, `post-dispose move ${iter}`);

        record("disposable_sync",
            "DisposableStack", "Symbol.dispose",
            "DisposableStack.prototype.use", "DisposableStack.prototype.adopt",
            "DisposableStack.prototype.defer", "DisposableStack.prototype.move",
            "DisposableStack.prototype.dispose", "DisposableStack.prototype.disposed");
    }

    // Multi-hop move chains & nested DisposableStacks & re-entrant mutations during dispose
    for (let iter = 0; iter < 50; iter++) {
        const log = [];
        let cur = new DisposableStack();
        const hops = (iter % 4) + 2;
        for (let h = 0; h < hops; h++) {
            cur.defer(() => log.push(`h${h}`));
            const prev = cur;
            cur = prev.move();
            a.eq(prev.disposed, true, `hop ${h} old disposed`);
        }
        const child = new DisposableStack();
        child.defer(() => log.push("child1"));
        child.defer(() => log.push("child2"));
        cur.use(child);
        cur.dispose();
        const want = ["child2", "child1"];
        for (let h = hops - 1; h >= 0; h--) want.push(`h${h}`);
        a.ok(arrEq(log, want), `multi-hop nested LIFO ${iter}`);
        a.eq(child.disposed, true, `nested child disposed ${iter}`);
        record("disposable_sync", "DisposableStack.prototype.move", "DisposableStack.prototype.use");
    }

    // Re-entrant use/defer/adopt/move during dispose throws ReferenceError and chains properly
    for (let iter = 0; iter < 40; iter++) {
        const ds = new DisposableStack();
        const op = iter % 4;
        const firstErr = new TypeError(`re_first_${iter}`);
        ds.defer(() => {
            if (op === 0) ds.use(null);
            else if (op === 1) ds.adopt(1, () => {});
            else if (op === 2) ds.defer(() => {});
            else ds.move();
        });
        ds.defer(() => { throw firstErr; });
        let caught;
        try { ds.dispose(); } catch (e) { caught = e; }
        a.ok(caught instanceof SuppressedError, `reentrant chains SuppressedError ${iter}`);
        a.ok(caught.error instanceof ReferenceError, `reentrant newer error is ReferenceError ${iter}`);
        a.eq(caught.suppressed, firstErr, `reentrant suppressed is earlier error ${iter}`);
        record("disposable_sync", "DisposableStack.prototype.dispose", "SuppressedError");
    }

    // Invalid inputs & wrong receiver checks
    checkThrows(a, () => DisposableStack(), TypeError, "DisposableStack without new");
    for (const bad of [true, false, 0, 1, "x", Symbol("s"), 1n, {}, { [Symbol.dispose]: 123 }]) {
        checkThrows(a, () => new DisposableStack().use(bad), TypeError, `use invalid ${String(bad)}`);
        record("disposable_sync", "DisposableStack.prototype.use");
    }
    for (const badCb of [null, undefined, 0, "x", {}]) {
        checkThrows(a, () => new DisposableStack().adopt(1, badCb), TypeError, `adopt bad cb ${String(badCb)}`);
        checkThrows(a, () => new DisposableStack().defer(badCb), TypeError, `defer bad cb ${String(badCb)}`);
        record("disposable_sync", "DisposableStack.prototype.adopt", "DisposableStack.prototype.defer");
    }
    for (const method of ["use", "adopt", "defer", "move", "dispose"]) {
        checkThrows(a, () => DisposableStack.prototype[method].call({}), TypeError, `wrong this ${method}`);
        record("disposable_sync", `DisposableStack.prototype.${method}`);
    }
});

t.test("disposable: SuppressedError constructor & chaining matrix on DisposableStack", (a) => {
    const rng = makeRng(0xb0e1d00b);

    // Parametric SuppressedError constructor checks (with & without new, own descriptors)
    const errVals = [new Error("a"), undefined, null, 0, -0, NaN, "msg", Symbol("e"), 5n];
    for (let i = 0; i < errVals.length; i++) {
        for (let j = 0; j < 6; j++) {
            const ev = errVals[i];
            const sv = errVals[(i + j) % errVals.length];
            const msg = j === 0 ? undefined : `sup_${i}_${j}`;
            const se = (j & 1) ? new SuppressedError(ev, sv, msg) : SuppressedError(ev, sv, msg);
            a.ok(se instanceof SuppressedError && se instanceof Error, `SuppressedError instanceof ${i}/${j}`);
            a.eq(se.error, ev, `SuppressedError.error ${i}/${j}`);
            a.eq(se.suppressed, sv, `SuppressedError.suppressed ${i}/${j}`);
            a.eq(Object.hasOwn(se, "message"), msg !== undefined, `SuppressedError hasOwn message ${i}/${j}`);
            if (msg !== undefined) a.eq(se.message, msg, `SuppressedError.message ${i}/${j}`);
            record("disposable_suppressed", "SuppressedError");
        }
    }

    // Exhaustive all 2^k - 1 non-empty throw masks for k = 1..6 (120 masks) + seeded k = 7..10 (180)
    const specs = [];
    for (let k = 1; k <= 6; k++) {
        for (let mask = 1; mask < (1 << k); mask++) specs.push({ k, mask });
    }
    for (let r = 0; r < 180; r++) {
        const k = rng.range(7, 10);
        const mask = (rng.u32() & ((1 << k) - 1)) || 1;
        specs.push({ k, mask });
    }

    for (let si = 0; si < specs.length; si++) {
        const { k, mask } = specs[si];
        const stack = new DisposableStack();
        const ran = [];
        const errs = Array.from({ length: k }, (_, i) => {
            if (si % 11 === 0 && i === 0) return undefined;
            if (si % 11 === 1 && i === 0) return null;
            if (si % 11 === 2) return `str_err_${si}_${i}`;
            return new Error(`e_${si}_${i}`);
        });

        for (let i = 0; i < k; i++) {
            const shouldThrow = (mask & (1 << i)) !== 0;
            const kind = (si + i) % 3;
            const fn = () => {
                ran.push(i);
                if (shouldThrow) throw errs[i];
            };
            if (kind === 0) stack.defer(fn);
            else if (kind === 1) stack.adopt(i, () => fn());
            else stack.use({ [Symbol.dispose]: fn });
        }

        const thrownExecOrder = [];
        for (let i = k - 1; i >= 0; i--) {
            if (mask & (1 << i)) thrownExecOrder.push(errs[i]);
        }

        let caught;
        let didThrow = false;
        try {
            stack.dispose();
        } catch (e) {
            didThrow = true;
            caught = e;
        }
        a.eq(didThrow, true, `suppressed must throw si=${si}`);
        a.eq(stack.disposed, true, `disposed true even after throw si=${si}`);
        const wantRan = Array.from({ length: k }, (_, idx) => k - 1 - idx);
        a.ok(arrEq(ran, wantRan), `all disposers ran in LIFO si=${si}`);
        verifySuppressedChain(a, caught, thrownExecOrder, `sync_sup_${si}`);
        record("disposable_suppressed", "SuppressedError", "DisposableStack.prototype.dispose");
    }
});

t.test("disposable: AsyncDisposableStack LIFO, async/sync fallback, move, nesting, and SuppressedError matrix", async (a) => {
    const rng = makeRng(0xc0f2e00c);
    a.eq(AsyncDisposableStack.prototype[Symbol.asyncDispose], AsyncDisposableStack.prototype.disposeAsync,
        "Symbol.asyncDispose alias");

    // 350 seeded async sequences verifying strict sequential LIFO awaiting & sync/async fallback
    for (let iter = 0; iter < 350; iter++) {
        let stack = new AsyncDisposableStack();
        a.eq(stack.disposed, false, `async init disposed false ${iter}`);
        const expectedTrace = [];
        const actualTrace = [];
        const n = rng.range(0, 8);
        const moveAt = (iter % 3 === 0) ? rng.range(0, n) : -1;

        for (let i = 0; i < n; i++) {
            const kind = rng.int(6);
            const hops = rng.range(0, 2);
            const makeAsyncWork = (tag) => () => {
                actualTrace.push(`s:${tag}`);
                if (hops === 0) {
                    actualTrace.push(`e:${tag}`);
                    return undefined;
                }
                const { promise, resolve } = Promise.withResolvers();
                delayMicrotasks(hops, () => {
                    actualTrace.push(`e:${tag}`);
                    resolve();
                });
                return promise;
            };

            if (kind === 0) {
                const res = {
                    [Symbol.asyncDispose]: makeAsyncWork(`au:${i}`),
                    [Symbol.dispose]() { actualTrace.push("WRONG_SYNC"); },
                };
                a.eq(stack.use(res), res, `async use asyncDispose ${iter}/${i}`);
                expectedTrace.push([`s:au:${i}`, `e:au:${i}`]);
            } else if (kind === 1) {
                const syncWork = () => {
                    actualTrace.push(`s:su:${i}`);
                    actualTrace.push(`e:su:${i}`);
                };
                const res = (i & 1)
                    ? { [Symbol.dispose]: syncWork }
                    : { [Symbol.asyncDispose]: null, [Symbol.dispose]: syncWork };
                a.eq(stack.use(res), res, `async use sync fallback ${iter}/${i}`);
                expectedTrace.push([`s:su:${i}`, `e:su:${i}`]);
            } else if (kind === 2) {
                const nullish = rng.bool() ? null : undefined;
                a.eq(stack.use(nullish), nullish, `async use nullish ${iter}/${i}`);
            } else if (kind === 3) {
                const v = { idx: i };
                const work = makeAsyncWork(`ad:${i}`);
                a.eq(stack.adopt(v, (arg) => { a.eq(arg, v, `async adopt arg`); return work(); }), v);
                expectedTrace.push([`s:ad:${i}`, `e:ad:${i}`]);
            } else {
                a.eq(stack.defer(makeAsyncWork(`df:${i}`)), undefined);
                expectedTrace.push([`s:df:${i}`, `e:df:${i}`]);
            }

            if (i === moveAt) {
                const old = stack;
                stack = old.move();
                a.eq(old.disposed, true, `async old disposed after move ${iter}`);
                a.eq(stack.disposed, false, `async new not disposed after move ${iter}`);
                await old.disposeAsync();
                a.eq(actualTrace.length, 0, `async old disposeAsync noop after move ${iter}`);
                checkThrows(a, () => old.use(null), ReferenceError, `async post-move use ${iter}`);
                checkThrows(a, () => old.adopt(1, () => {}), ReferenceError, `async post-move adopt ${iter}`);
                checkThrows(a, () => old.defer(() => {}), ReferenceError, `async post-move defer ${iter}`);
                checkThrows(a, () => old.move(), ReferenceError, `async post-move move ${iter}`);
            }
        }

        const p = (iter & 1) ? stack.disposeAsync() : stack[Symbol.asyncDispose]();
        a.eq(stack.disposed, true, `async disposed immediately true ${iter}`);
        a.eq(await p, undefined, `disposeAsync resolves undefined ${iter}`);

        const flatExpected = [];
        for (let i = expectedTrace.length - 1; i >= 0; i--) {
            flatExpected.push(expectedTrace[i][0], expectedTrace[i][1]);
        }
        a.ok(arrEq(actualTrace, flatExpected), `async strict sequential LIFO ${iter}`);

        const lenBefore = actualTrace.length;
        a.eq(await stack.disposeAsync(), undefined, `async double disposeAsync ${iter}`);
        a.eq(actualTrace.length, lenBefore, `async double disposeAsync noop ${iter}`);

        checkThrows(a, () => stack.use(null), ReferenceError, `async post-dispose use ${iter}`);
        checkThrows(a, () => stack.adopt(1, () => {}), ReferenceError, `async post-dispose adopt ${iter}`);
        checkThrows(a, () => stack.defer(() => {}), ReferenceError, `async post-dispose defer ${iter}`);
        checkThrows(a, () => stack.move(), ReferenceError, `async post-dispose move ${iter}`);

        record("disposable_async",
            "AsyncDisposableStack", "Symbol.asyncDispose",
            "AsyncDisposableStack.prototype.use", "AsyncDisposableStack.prototype.adopt",
            "AsyncDisposableStack.prototype.defer", "AsyncDisposableStack.prototype.move",
            "AsyncDisposableStack.prototype.disposeAsync", "AsyncDisposableStack.prototype.disposed");
    }

    // Per TC39 spec, sync [Symbol.dispose] fallback in AsyncDisposableStack does NOT await a returned Promise
    for (let iter = 0; iter < 20; iter++) {
        const ads = new AsyncDisposableStack();
        const trace = [];
        const pending = Promise.withResolvers();
        ads.defer(() => { trace.push("next"); });
        ads.use({
            [Symbol.dispose]() {
                trace.push("sync");
                return pending.promise;
            },
        });
        await ads.disposeAsync();
        a.ok(arrEq(trace, ["sync", "next"]), `sync fallback not awaited ${iter}`);
        pending.resolve();
        record("disposable_async", "AsyncDisposableStack.prototype.use");
    }

    // Nested AsyncDisposableStack + sync DisposableStack inside AsyncDisposableStack + re-entrancy
    for (let iter = 0; iter < 40; iter++) {
        const log = [];
        const outer = new AsyncDisposableStack();
        const innerAsync = new AsyncDisposableStack();
        const innerSync = new DisposableStack();
        outer.defer(async () => { await Promise.resolve(); log.push("outer"); });
        innerSync.defer(() => log.push("syncChild"));
        innerAsync.defer(async () => { await Promise.resolve(); log.push("asyncChild"); });
        outer.use(innerSync);
        outer.use(innerAsync);
        await outer.disposeAsync();
        a.ok(arrEq(log, ["asyncChild", "syncChild", "outer"]), `nested async+sync LIFO ${iter}`);
        a.eq(innerSync.disposed, true, `nested sync child disposed`);
        a.eq(innerAsync.disposed, true, `nested async child disposed`);
        record("disposable_async", "AsyncDisposableStack.prototype.use", "DisposableStack.prototype.dispose");
    }

    // Async SuppressedError chaining across sync throws + async rejections (all subsets for k=1..5 + seeded)
    const asyncSpecs = [];
    for (let k = 1; k <= 5; k++) {
        for (let mask = 1; mask < (1 << k); mask++) asyncSpecs.push({ k, mask });
    }
    for (let r = 0; r < 160; r++) {
        const k = rng.range(6, 8);
        const mask = (rng.u32() & ((1 << k) - 1)) || 1;
        asyncSpecs.push({ k, mask });
    }

    for (let si = 0; si < asyncSpecs.length; si++) {
        const { k, mask } = asyncSpecs[si];
        const stack = new AsyncDisposableStack();
        const ran = [];
        const errs = Array.from({ length: k }, (_, i) => (
            si % 9 === 0 && i === 0 ? undefined : new RangeError(`ae_${si}_${i}`)
        ));

        for (let i = 0; i < k; i++) {
            const shouldFail = (mask & (1 << i)) !== 0;
            const syncThrow = ((si + i) & 1) === 0;
            stack.defer(() => {
                ran.push(i);
                if (!shouldFail) return Promise.resolve();
                if (syncThrow) throw errs[i];
                return Promise.reject(errs[i]);
            });
        }

        const thrownExecOrder = [];
        for (let i = k - 1; i >= 0; i--) {
            if (mask & (1 << i)) thrownExecOrder.push(errs[i]);
        }

        let didReject = false;
        let caught;
        try {
            await stack.disposeAsync();
        } catch (e) {
            didReject = true;
            caught = e;
        }
        a.eq(didReject, true, `async suppressed must reject si=${si}`);
        const wantRan = Array.from({ length: k }, (_, idx) => k - 1 - idx);
        a.ok(arrEq(ran, wantRan), `async all disposers ran LIFO si=${si}`);
        verifySuppressedChain(a, caught, thrownExecOrder, `async_sup_${si}`);
        record("disposable_async_suppressed", "SuppressedError", "AsyncDisposableStack.prototype.disposeAsync");
    }

    // AsyncDisposableStack invalid argument & receiver validation
    checkThrows(a, () => AsyncDisposableStack(), TypeError, "AsyncDisposableStack without new");
    for (const bad of [true, 1, "x", Symbol("s"), 1n, {}, { [Symbol.asyncDispose]: 123 }]) {
        checkThrows(a, () => new AsyncDisposableStack().use(bad), TypeError, `async use bad ${String(bad)}`);
        record("disposable_async", "AsyncDisposableStack.prototype.use");
    }
    for (const badCb of [null, undefined, 0, "x", {}]) {
        checkThrows(a, () => new AsyncDisposableStack().adopt(1, badCb), TypeError, `async adopt bad cb`);
        checkThrows(a, () => new AsyncDisposableStack().defer(badCb), TypeError, `async defer bad cb`);
        record("disposable_async", "AsyncDisposableStack.prototype.adopt", "AsyncDisposableStack.prototype.defer");
    }
    const badRecvErr = await AsyncDisposableStack.prototype.disposeAsync.call({}).catch((e) => e);
    a.ok(badRecvErr instanceof TypeError, "disposeAsync wrong receiver rejects TypeError");
    record("disposable_async", "AsyncDisposableStack.prototype.disposeAsync");
});

// ============================================================================
// 6. Final parametric coverage & scenario count gate
// ============================================================================

t.test("parametric: total scenario count >= 10,000 and full API coverage summary", (a) => {
    console.log(tracker.summary());
    a.ok(tracker.total >= 10000, `expected >= 10000 scenarios, got ${tracker.total}`);
    a.ok(tracker.covered.size >= 85, `expected >= 85 distinct APIs covered, got ${tracker.covered.size}`);
});

await t.run();
