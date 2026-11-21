// covers: dyna:structures.Deque dyna:structures.RingBuffer dyna:structures.List dyna:structures.Heap dyna:structures.MinMaxHeap dyna:structures.IndexedHeap dyna:structures.XArray dyna:structures.LRU
// Every batch/fused/protocol method against a plain JS reference model on random op sequences; state compared after each op.
import { sections as __kitSections, SAN } from "../lib/kit.js";
import { Deque, RingBuffer, List, Heap, MinMaxHeap, IndexedHeap, XArray, LRU } from "dyna:structures";
const __kitS = __kitSections("test_structures_ds1a_model");

let checks = 0, fails = 0;
const J = x => JSON.stringify(x, (k, v) => typeof v === "bigint" ? "big:" + v : ArrayBuffer.isView(v) ? Array.from(v) : v === undefined ? "<u>" : Number.isNaN(v) ? "<nan>" : v);
function eq(got, want, m) { checks++; const a = J(got), b = J(want); if (a !== b) { fails++; print("FAIL " + m + "\n  got:  " + a.slice(0, 400) + "\n  want: " + b.slice(0, 400)); } }
let seed = 0x9e3779b9;
function rnd() { seed ^= seed << 13; seed >>>= 0; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0; return seed / 4294967296; }
const ri = n => Math.floor(rnd() * n);
// SAN (kit): the ASan+UBSan engine runs a third of the ops per sequence (same seeds and op mix) to stay well inside the 120 s bound.
const OPS = SAN ? 400 : 1200;
const SEEDS = [1, 7, 0xdeadbeef, 12345];
function randArr(n, mk) { const a = []; for (let i = 0; i < n; i++) a.push(mk()); return a; }
function maybeTyped(a) { const t = ri(4); if (t === 0) return Float64Array.from(a); if (t === 1 && a.every(v => Number.isInteger(v) && v >= -128 && v < 128)) return Int8Array.from(a); if (t === 2) return { [Symbol.iterator]: function* () { yield* a; } }; return a; }
function rotModel(a, k) { const n = a.length; if (!n) return a; k = ((k % n) + n) % n; return a.slice(n - k).concat(a.slice(0, n - k)); }

function seqTests(name, mk, model, extra) {
    __kitS.section(name + " random ops vs JS model", () => {
        for (const s of SEEDS) {
            seed = s;
            const d = mk(), m = model();
            for (let op = 0; op < OPS; op++) {
                const r = extra(d, m, ri(100));
                const tag = name + " seed " + s + " op " + op + " " + r.op;
                eq(r.got, r.want, tag);
                eq(d.toArray(), m.a, tag + " state");
                if (fails > 20) return;
            }
        }
    });
}

seqTests("Deque", () => new Deque(), () => ({ a: [] }), (d, m, p) => {
    const v = ri(200) - 100;
    if (p < 15) return { op: "pushBack", got: d.pushBack(v), want: m.a.push(v) };
    if (p < 25) return { op: "pushFront", got: d.pushFront(v), want: (m.a.unshift(v), m.a.length) };
    if (p < 32) return { op: "popFront", got: d.popFront(), want: m.a.shift() };
    if (p < 38) return { op: "popBack", got: d.popBack(), want: m.a.pop() };
    if (p < 46) { const a = randArr(ri(20), () => ri(200) - 100); return { op: "pushBackMany", got: d.pushBackMany(maybeTyped(a)), want: (m.a.push(...a), m.a.length) }; }
    if (p < 52) { const a = randArr(ri(20), () => ri(200) - 100); return { op: "pushFrontMany", got: d.pushFrontMany(maybeTyped(a)), want: (a.forEach(x => m.a.unshift(x)), m.a.length) }; }
    if (p < 58) { const n = ri(12); return { op: "shiftMany", got: d.shiftMany(n), want: m.a.splice(0, n) }; }
    if (p < 63) { const n = ri(12); const w = []; for (let i = 0; i < n && m.a.length; i++) w.push(m.a.pop()); return { op: "popMany", got: d.popMany(n), want: w }; }
    if (p < 68) { const s = ri(m.a.length + 3), c = ri(10); return { op: "peekMany", got: d.peekMany(s, c), want: m.a.slice(s, s + c) }; }
    if (p < 74) { const k = ri(40) - 20; d.rotate(k); m.a = rotModel(m.a, k); return { op: "rotate", got: d.length, want: m.a.length }; }
    if (p < 78) { const t = new Float64Array(ri(10)); const n = Math.min(t.length, m.a.length); const w = m.a.splice(0, n); return { op: "drainInto", got: [d.drainInto(t), Array.from(t).slice(0, n)], want: [n, w] }; }
    if (p < 80) { d.clear(); m.a = []; return { op: "clear", got: d.size, want: 0 }; }
    if (p < 84) { const c = d.clone(); return { op: "clone/equals", got: [c.equals(d), d.equals(c), c.toArray(), c !== d], want: [true, true, m.a, true] }; }
    if (p < 88) return { op: "iter", got: [[...d], [...d.values()], [...d.rvalues()]], want: [m.a, m.a, m.a.slice().reverse()] };
    if (p < 90) return { op: "from", got: Deque.from(maybeTyped(m.a)).toArray(), want: m.a };
    if (p < 92) return { op: "shrinkToFit", got: [d.shrinkToFit() === d, d.size], want: [true, m.a.length] };
    if (p < 95) { const i = ri(m.a.length + 2); return { op: "get", got: d.get(i), want: m.a[i] }; }
    return { op: "size", got: [d.size, d.length, d.bytes > 0], want: [m.a.length, m.a.length, true] };
});

seqTests("RingBuffer", () => new RingBuffer(37), () => ({ a: [], cap: 37 }), (d, m, p) => {
    const v = ri(200) - 100, push = x => { if (m.a.length === m.cap) m.a.shift(); m.a.push(x); };
    if (p < 20) return { op: "push", got: d.push(v), want: (push(v), m.a.length) };
    if (p < 32) { const a = randArr(ri(50), () => ri(200) - 100); return { op: "pushMany", got: d.pushMany(maybeTyped(a)), want: (a.forEach(push), m.a.length) }; }
    if (p < 40) return { op: "shift", got: d.shift(), want: m.a.shift() };
    if (p < 46) return { op: "pop", got: d.pop(), want: m.a.pop() };
    if (p < 52) { const n = ri(12); return { op: "shiftMany", got: d.shiftMany(n), want: m.a.splice(0, n) }; }
    if (p < 57) { const n = ri(12); const w = []; for (let i = 0; i < n && m.a.length; i++) w.push(m.a.pop()); return { op: "popMany", got: d.popMany(n), want: w }; }
    if (p < 63) { const s = ri(m.a.length + 3), c = ri(10); return { op: "peekMany", got: d.peekMany(s, c), want: m.a.slice(s, s + c) }; }
    if (p < 70) { const k = ri(90) - 45; d.rotate(k); m.a = rotModel(m.a, k); return { op: "rotate", got: [d.length, d.full], want: [m.a.length, m.a.length === m.cap] }; }
    if (p < 74) { const t = new Int32Array(ri(10)); const n = Math.min(t.length, m.a.length); const w = m.a.splice(0, n); return { op: "drainInto", got: [d.drainInto(t), Array.from(t).slice(0, n)], want: [n, w] }; }
    if (p < 76) { d.clear(); m.a = []; return { op: "clear", got: d.size, want: 0 }; }
    if (p < 80) { const c = d.clone(); return { op: "clone/equals", got: [c.equals(d), c.capacity, c.toArray()], want: [true, m.cap, m.a] }; }
    if (p < 84) return { op: "iter", got: [[...d], [...d.values()], [...d.rvalues()]], want: [m.a, m.a, m.a.slice().reverse()] };
    if (p < 87) { const f = RingBuffer.from(m.a, m.cap); return { op: "from", got: [f.toArray(), f.capacity, f.equals(d)], want: [m.a, m.cap, true] }; }
    if (p < 90) { const i = ri(m.a.length + 2); return { op: "get", got: d.get(i), want: m.a[i] }; }
    return { op: "size", got: [d.size, d.length, d.full, d.shrinkToFit() === d], want: [m.a.length, m.a.length, m.a.length === m.cap, true] };
});

seqTests("List", () => new List(), () => ({ a: [] }), (d, m, p) => {
    const v = ri(200) - 100;
    if (p < 14) return { op: "pushBack", got: d.pushBack(v), want: m.a.push(v) };
    if (p < 24) return { op: "pushFront", got: d.pushFront(v), want: (m.a.unshift(v), m.a.length) };
    if (p < 32) { const a = randArr(ri(20), () => ri(200) - 100); return { op: "pushBackMany", got: d.pushBackMany(maybeTyped(a)), want: (m.a.push(...a), m.a.length) }; }
    if (p < 40) { const a = randArr(ri(20), () => ri(200) - 100); return { op: "pushFrontMany", got: d.pushFrontMany(maybeTyped(a)), want: (a.forEach(x => m.a.unshift(x)), m.a.length) }; }
    if (p < 48) { const n = ri(12); return { op: "popFrontMany", got: d.popFrontMany(n), want: m.a.splice(0, n) }; }
    if (p < 55) { const n = ri(12); const w = []; for (let i = 0; i < n && m.a.length; i++) w.push(m.a.pop()); return { op: "popBackMany", got: d.popBackMany(n), want: w }; }
    if (p < 60) return { op: "popFront", got: d.popFront(), want: m.a.shift() };
    if (p < 64) return { op: "popBack", got: d.popBack(), want: m.a.pop() };
    if (p < 70) { d.reverse(); m.a.reverse(); return { op: "reverse", got: [d.front(), d.back()], want: [m.a[0], m.a[m.a.length - 1]] }; }
    if (p < 74) { const t = new Float64Array(ri(10)); const n = Math.min(t.length, m.a.length); const w = m.a.splice(0, n); return { op: "drainInto", got: [d.drainInto(t), Array.from(t).slice(0, n)], want: [n, w] }; }
    if (p < 76) { d.clear(); m.a = []; return { op: "clear", got: d.size, want: 0 }; }
    if (p < 81) { const c = d.clone(); c.pushBack(999); return { op: "clone/equals", got: [c.equals(d), (c.popBack(), c.equals(d)), c.toArray()], want: [false, true, m.a] }; }
    if (p < 86) return { op: "iter", got: [[...d], [...d.values()], [...d.rvalues()]], want: [m.a, m.a, m.a.slice().reverse()] };
    if (p < 89) return { op: "from", got: List.from(maybeTyped(m.a)).toArray(), want: m.a };
    return { op: "size", got: [d.size, d.length, d.bytes >= 0, d.shrinkToFit() === d], want: [m.a.length, m.a.length, true, true] };
});

function heapModel(cmp) {
    const m = { a: [], cmp };
    m.sorted = () => m.a.slice().sort(cmp);
    m.pop = () => { if (!m.a.length) return undefined; const s = m.sorted(); const t = s[0]; m.a.splice(m.a.indexOf(t), 1); return t; };
    m.top = () => m.a.length ? m.sorted()[0] : undefined;
    return m;
}
function heapSeq(name, mk, cmp) {
    __kitS.section(name + " random ops vs JS model", () => {
        for (const s of SEEDS) {
            seed = s;
            const h = mk(), m = heapModel(cmp);
            for (let op = 0; op < OPS; op++) {
                const p = ri(100), v = ri(300) - 150;
                let r;
                if (p < 18) r = { op: "push", got: h.push(v), want: (m.a.push(v), m.a.length) };
                else if (p < 28) { const a = randArr(ri(40), () => ri(300) - 150); r = { op: "pushMany", got: h.pushMany(cmp === NAT ? maybeTyped(a) : a), want: (m.a.push(...a), m.a.length) }; }
                else if (p < 36) r = { op: "pop", got: h.pop(), want: m.pop() };
                else if (p < 42) { const n = ri(15); const w = []; for (let i = 0; i < n && m.a.length; i++) w.push(m.pop()); r = { op: "popMany", got: h.popMany(n), want: w }; }
                else if (p < 48) { const t = m.top(); let w; if (t === undefined || cmp(v, t) <= 0) w = v; else { w = m.pop(); m.a.push(v); } r = { op: "pushPop", got: h.pushPop(v), want: w }; }
                else if (p < 54) { const w = m.pop(); m.a.push(v); r = { op: "replace", got: h.replace(v), want: w }; }
                else if (p < 60) { const k = ri(20); r = { op: "topN", got: h.topN(k), want: m.sorted().slice(0, k) }; }
                else if (p < 64) r = { op: "toSortedArray", got: [h.toSortedArray(), h.toSortedArray(true)], want: [m.sorted(), m.sorted().reverse()] };
                else if (p < 68) { const t = new Float64Array(ri(12)); const n = Math.min(t.length, m.a.length); const w = []; for (let i = 0; i < n; i++) w.push(m.pop()); r = { op: "drainInto", got: [h.drainInto(t), Array.from(t).slice(0, n)], want: [n, w] }; }
                else if (p < 72) r = { op: "iter", got: [[...h].sort(cmp), [...h.values()].sort(cmp)], want: [m.sorted(), m.sorted()] };
                else if (p < 76) { const c = h.clone(); r = { op: "clone/equals", got: [c.equals(h), h.equals(c), c.toSortedArray()], want: [true, true, m.sorted()] }; }
                else if (p < 79) { const f = cmp === NAT ? Heap.from(m.a) : Heap.from(m.a, cmp); r = { op: "from", got: [f.toSortedArray(), f.equals(h)], want: [m.sorted(), true] }; }
                else if (p < 81) { h.clear(); m.a = []; r = { op: "clear", got: h.size, want: 0 }; }
                else if (p < 85) r = { op: "peek", got: h.peek(), want: m.top() };
                else r = { op: "size", got: [h.size, h.length, h.shrinkToFit() === h, h.bytes >= 0], want: [m.a.length, m.a.length, true, true] };
                const tag = name + " seed " + s + " op " + op + " " + r.op;
                eq(r.got, r.want, tag);
                eq(h.size, m.a.length, tag + " size");
                if (fails > 20) return;
            }
        }
    });
}
const NAT = (a, b) => a - b;
heapSeq("Heap natural", () => new Heap(), NAT);
heapSeq("Heap comparator max", () => new Heap((a, b) => b - a), (a, b) => b - a);

__kitS.section("MinMaxHeap random ops vs JS model", () => {
    for (const s of SEEDS) {
        seed = s;
        const h = new MinMaxHeap(), m = [];
        let uniq = 0;
        const fresh = () => ri(1000) + (++uniq) / 1e6;
        const sorted = () => m.slice().sort((a, b) => a[0] - b[0]);
        const take = (max) => { if (!m.length) return undefined; const s2 = sorted(); const e = max ? s2[s2.length - 1] : s2[0]; m.splice(m.indexOf(e), 1); return e; };
        for (let op = 0; op < OPS; op++) {
            const p = ri(100);
            let r;
            if (p < 20) { const k = fresh(); r = { op: "push", got: h.push(k, "v" + k) === h, want: (m.push([k, "v" + k]), true) }; }
            else if (p < 30) { const ks = randArr(ri(30), fresh); const typed = ri(2) ? Float64Array.from(ks) : ks; r = { op: "pushMany", got: h.pushMany(typed, ks.map(k => "v" + k)), want: (ks.forEach(k => m.push([k, "v" + k])), m.length) }; }
            else if (p < 36) { const n = ri(10); const w = []; for (let i = 0; i < n && m.length; i++) w.push(take(false)[1]); r = { op: "popMinMany", got: h.popMinMany(n), want: w }; }
            else if (p < 42) { const n = ri(10); const w = []; for (let i = 0; i < n && m.length; i++) w.push(take(true)[1]); r = { op: "popMaxMany", got: h.popMaxMany(n), want: w }; }
            else if (p < 47) { const e = take(false); r = { op: "popMin", got: h.popMin(), want: e && e[1] }; }
            else if (p < 52) { const e = take(true); r = { op: "popMax", got: h.popMax(), want: e && e[1] }; }
            else if (p < 56) { const t = new Float64Array(ri(8)); const n = Math.min(t.length, m.length); const w = []; for (let i = 0; i < n; i++) w.push(take(false)[0]); r = { op: "drainMinInto", got: [h.drainMinInto(t), Array.from(t).slice(0, n)], want: [n, w] }; }
            else if (p < 60) { const t = new Float64Array(ri(8)); const n = Math.min(t.length, m.length); const w = []; for (let i = 0; i < n; i++) w.push(take(true)[0]); r = { op: "drainMaxInto", got: [h.drainMaxInto(t), Array.from(t).slice(0, n)], want: [n, w] }; }
            else if (p < 65) { const s2 = sorted(); r = { op: "peek", got: [h.peekMin(), h.peekMax(), h.peekMinPriority(), h.peekMaxPriority()], want: m.length ? [s2[0][1], s2[s2.length - 1][1], s2[0][0], s2[s2.length - 1][0]] : [undefined, undefined, undefined, undefined] }; }
            else if (p < 70) r = { op: "toSortedArray", got: [h.toSortedArray(), h.toSortedArray(true)], want: [sorted().map(e => e[1]), sorted().reverse().map(e => e[1])] };
            else if (p < 75) r = { op: "iter", got: [[...h.entries()].sort((a, b) => a[0] - b[0]), [...h].sort(), [...h.values()].sort()], want: [sorted(), m.map(e => e[1]).sort(), m.map(e => e[1]).sort()] };
            else if (p < 79) { const c = h.clone(); r = { op: "clone/equals", got: [c.equals(h), h.equals(c), c.toSortedArray()], want: [true, true, sorted().map(e => e[1])] }; }
            else if (p < 82) { const f = MinMaxHeap.from(m.map(e => e[0]), m.map(e => e[1])); r = { op: "from", got: [f.equals(h), f.size], want: [true, m.length] }; }
            else if (p < 84) { h.clear(); m.length = 0; r = { op: "clear", got: h.size, want: 0 }; }
            else r = { op: "size", got: [h.size, h.shrinkToFit() === h, h.bytes >= 0], want: [m.length, true, true] };
            const tag = "MinMaxHeap seed " + s + " op " + op + " " + r.op;
            eq(r.got, r.want, tag);
            eq(h.size, m.length, tag + " size");
            if (fails > 20) return;
        }
    }
});

function ihSeq(isMax) {
    __kitS.section("IndexedHeap " + (isMax ? "max" : "min") + " random ops vs JS model", () => {
        for (const s of SEEDS) {
            seed = s;
            const h = new IndexedHeap({ max: isMax }), m = new Map();
            const better = (a, b) => isMax ? a > b : a < b;
            const order = () => [...m].sort((x, y) => x[1] === y[1] ? x[0] - y[0] : (isMax ? y[1] - x[1] : x[1] - y[1]));
            const take = () => { const o = order(); if (!o.length) return undefined; m.delete(o[0][0]); return o[0]; };
            const rid = () => ri(150), rp = () => ri(60) - 30;
            for (let op = 0; op < OPS; op++) {
                const p = ri(100);
                let r;
                if (p < 15) { const id = rid(), pr = rp(); h.push(id, pr); m.set(id, pr); r = { op: "push", got: h.size, want: m.size }; }
                else if (p < 23) { const ids = randArr(ri(30), rid), ps = ids.map(rp); h.pushMany(ri(2) ? Uint32Array.from(ids) : ids, ri(2) ? Float64Array.from(ps) : ps); ids.forEach((id, i) => m.set(id, ps[i])); r = { op: "pushMany", got: h.size, want: m.size }; }
                else if (p < 31) { const ids = randArr(ri(30), rid), ps = ids.map(rp); let c = 0; ids.forEach((id, i) => { if (m.has(id) && m.get(id) !== ps[i]) { m.set(id, ps[i]); c++; } }); r = { op: "updateMany", got: h.updateMany(ids, ps), want: c }; }
                else if (p < 39) { const ids = randArr(ri(30), rid), ps = ids.map(rp); let c = 0; ids.forEach((id, i) => { if (!m.has(id) || better(ps[i], m.get(id))) { m.set(id, ps[i]); c++; } }); r = { op: "decreaseKeyMany", got: h.decreaseKeyMany(Uint32Array.from(ids), Float64Array.from(ps)), want: c }; }
                else if (p < 44) { const ids = randArr(ri(20), rid); r = { op: "hasMany/priorityMany", got: [h.hasMany(ids), h.priorityMany(ids)], want: [Uint8Array.from(ids.map(i => m.has(i) ? 1 : 0)), Float64Array.from(ids.map(i => m.has(i) ? m.get(i) : NaN))] }; }
                else if (p < 49) { const ids = randArr(ri(20), rid); let c = 0; ids.forEach(i => { if (m.delete(i)) c++; }); r = { op: "deleteMany", got: h.deleteMany(ids), want: c }; }
                else if (p < 55) { const n = ri(12); const w = []; for (let i = 0; i < n && m.size; i++) w.push(take()[0]); r = { op: "popMany", got: Array.from(h.popMany(n)), want: w }; }
                else if (p < 60) { const n = ri(12); const ids = new Uint32Array(n), ps = new Float64Array(n); const k = Math.min(n, m.size); const w = []; for (let i = 0; i < k; i++) w.push(take()); r = { op: "drainInto", got: [h.drainInto(ids, ps), Array.from(ids).slice(0, k), Array.from(ps).slice(0, k)], want: [k, w.map(e => e[0]), w.map(e => e[1])] }; }
                else if (p < 66) { const k = ri(20); r = { op: "topN", got: Array.from(h.topN(k)), want: order().slice(0, k).map(e => e[0]) }; }
                else if (p < 70) { const e = take(); r = { op: "popEntry", got: h.popEntry(), want: e }; }
                else if (p < 75) { const srt = a => a.slice().sort((x, y) => x[0] - y[0]); r = { op: "iter", got: [srt([...h]), srt([...h.entries()]), [...h.keys()].sort((a, b) => a - b), [...h.values()].sort((a, b) => a - b)], want: [srt([...m]), srt([...m]), [...m.keys()].sort((a, b) => a - b), [...m.values()].sort((a, b) => a - b)] }; }
                else if (p < 80) { const c = h.clone(); r = { op: "clone/equals", got: [c.equals(h), h.equals(c), c.isMax, Array.from(c.topN(1e9))], want: [true, true, isMax, order().map(e => e[0])] }; }
                else if (p < 83) { const o = [...m]; const f = IndexedHeap.from(o.map(e => e[0]), o.map(e => e[1]), { max: isMax }); r = { op: "from", got: [f.equals(h), f.size], want: [true, m.size] }; }
                else if (p < 85) { h.clear(); m.clear(); r = { op: "clear", got: h.size, want: 0 }; }
                else if (p < 90) { const o = order(); r = { op: "peek", got: [h.peek(), h.peekPriority()], want: o.length ? o[0] : [undefined, undefined] }; }
                else r = { op: "size", got: [h.size, h.shrinkToFit() === h, h.bytes >= 0], want: [m.size, true, true] };
                const tag = "IndexedHeap seed " + s + " op " + op + " " + r.op;
                eq(r.got, r.want, tag);
                eq(h.size, m.size, tag + " size");
                if (fails > 20) return;
            }
        }
    });
}
ihSeq(false);
ihSeq(true);

__kitS.section("XArray random ops vs JS model", () => {
    for (const s of SEEDS) {
        seed = s;
        const x = new XArray(), m = new Map(), marks = [new Set(), new Set(), new Set()];
        const idx = () => ri(10) === 0 ? 2 ** 32 + ri(50) : ri(300);
        const keys = () => [...m.keys()].sort((a, b) => a - b);
        const del = i => { const h = m.delete(i); marks.forEach(s2 => s2.delete(i)); return h; };
        for (let op = 0; op < OPS; op++) {
            const p = ri(100);
            let r;
            if (p < 15) { const i = idx(), v = "v" + ri(1000); x.set(i, v); m.set(i, v); r = { op: "set", got: x.get(i), want: v }; }
            else if (p < 25) { const is = randArr(ri(30), idx), vs = is.map(i => "w" + i); x.setMany(ri(2) ? is : Float64Array.from(is), vs); is.forEach((i, k) => m.set(i, vs[k])); r = { op: "setMany", got: x.size, want: m.size }; }
            else if (p < 32) { const is = randArr(ri(30), idx); r = { op: "getMany/hasMany", got: [x.getMany(is), x.hasMany(is)], want: [is.map(i => m.get(i)), Uint8Array.from(is.map(i => m.has(i) ? 1 : 0))] }; }
            else if (p < 38) { const is = randArr(ri(20), idx); let c = 0; is.forEach(i => { if (del(i)) c++; }); r = { op: "deleteMany", got: x.deleteMany(is), want: c }; }
            else if (p < 43) { const a = ri(300), b = a + ri(80); let c = 0; keys().forEach(i => { if (i >= a && i <= b) { del(i); c++; } }); r = { op: "eraseRange", got: x.eraseRange(a, b), want: c }; }
            else if (p < 52) { const k = keys(); if (!k.length) { r = { op: "mark-none", got: 0, want: 0 }; } else { const i = k[ri(k.length)], mk = ri(3), on = ri(3) !== 0; x.mark(i, mk, on); if (on) marks[mk].add(i); else marks[mk].delete(i); r = { op: "mark", got: x.isMarked(i, mk), want: on }; } }
            else if (p < 58) { const mk = ri(3), a = ri(2) ? 0 : ri(300), b = ri(2) ? 2 ** 40 : a + ri(200), lim = ri(3) ? undefined : ri(5); let w = [...marks[mk]].filter(i => i >= a && i <= b).sort((u, v) => u - v); if (lim !== undefined) w = w.slice(0, lim); r = { op: "findMarked", got: Array.from(x.findMarked(mk, a, b, lim)), want: w }; }
            else if (p < 62) { const mk = ri(3), d = ri(2) ? new Float64Array(ri(6)) : new BigUint64Array(ri(6)); const w = [...marks[mk]].sort((u, v) => u - v).slice(0, d.length); const n = x.findMarkedInto(mk, d); r = { op: "findMarkedInto", got: [n, Array.from(d).slice(0, n).map(Number)], want: [w.length, w] }; }
            else if (p < 70) { const k = keys(); r = { op: "iter", got: [[...x.keys()], [...x.values()], [...x.rkeys()], [...x.rvalues()], [...x], [...x.rentries()], x.entries()], want: [k, k.map(i => m.get(i)), k.slice().reverse(), k.slice().reverse().map(i => m.get(i)), k.map(i => [i, m.get(i)]), k.slice().reverse().map(i => [i, m.get(i)]), k.map(i => [i, m.get(i)])] }; }
            else if (p < 75) { const c = x.clone(); const k = keys(); r = { op: "clone/equals", got: [c.equals(x), x.equals(c), [...c.keys()], [0, 1, 2].map(mk => Array.from(c.findMarked(mk)))], want: [true, true, k, marks.map(s2 => [...s2].sort((u, v) => u - v))] }; }
            else if (p < 78) { const f = XArray.from(keys().map(i => [i, m.get(i)])); r = { op: "from", got: [[...f.keys()], f.size], want: [keys(), m.size] }; }
            else if (p < 80) { x.clear(); m.clear(); marks.forEach(s2 => s2.clear()); r = { op: "clear", got: x.size, want: 0 }; }
            else if (p < 85) { const i = idx(); r = { op: "delete", got: x.delete(i), want: del(i) }; }
            else r = { op: "size", got: [x.size, x.shrinkToFit() === x, x.bytes >= 0], want: [m.size, true, true] };
            const tag = "XArray seed " + s + " op " + op + " " + r.op;
            eq(r.got, r.want, tag);
            eq(x.size, m.size, tag + " size");
            if (fails > 20) return;
        }
    }
});

function lruSeq(useMax) {
    __kitS.section("LRU " + (useMax ? "maxSize" : "count") + " random ops vs JS model", () => {
        for (const s of SEEDS) {
            seed = s;
            const cap = 23, maxSize = 60;
            const ev = [];
            const c = useMax ? new LRU(cap, { maxSize, sizeCalculation: v => v.length, onEvict: (k, v) => ev.push([k, v]) }) : new LRU(cap, { onEvict: (k, v) => ev.push([k, v]) });
            const m = new Map(), mev = [];
            let hits = 0, misses = 0, evictions = 0;
            const norm = k => typeof k === "number" ? "n:" + (Number.isNaN(k) ? "NaN" : Object.is(k, -0) ? "0" : String(k)) : typeof k === "bigint" ? "b:" + k : "s:" + k;
            const rkey = () => { const t = ri(10); const b = ri(40); if (t < 4) return String(b); if (t < 7) return b; if (t < 8) return BigInt(b) - 20n; if (t < 9) return ri(2) ? -0 : NaN; return "k\0" + b; };
            const size = v => v.length;
            const total = () => { let t = 0; for (const e of m.values()) t += size(e.v); return t; };
            const set = (k, v) => {
                const n = norm(k);
                if (useMax && size(v) > maxSize) { m.delete(n); return; }
                m.delete(n); m.set(n, { k: Object.is(k, -0) ? 0 : k, v });
                for (;;) {
                    if (!(m.size > cap || (useMax && total() > maxSize))) break;
                    const [ok, oe] = m.entries().next().value;
                    if (ok === n) break;
                    m.delete(ok); mev.push([oe.k, oe.v]); evictions++;
                }
            };
            const get = k => { const n = norm(k); const e = m.get(n); if (!e) { misses++; return undefined; } hits++; m.delete(n); m.set(n, e); return e.v; };
            const keysMru = () => [...m.values()].reverse().map(e => e.k);
            for (let op = 0; op < OPS; op++) {
                const p = ri(100);
                let r;
                const val = () => "x".repeat(1 + ri(useMax ? 20 : 3)) + ri(1000);
                if (p < 22) { const k = rkey(), v = val(); c.set(k, v); set(k, v); r = { op: "set", got: c.size, want: m.size }; }
                else if (p < 37) { const k = rkey(); r = { op: "get", got: c.get(k), want: get(k) }; }
                else if (p < 42) { const k = rkey(); const e = m.get(norm(k)); r = { op: "peek/has", got: [c.peek(k), c.has(k)], want: [e && e.v, !!e] }; }
                else if (p < 47) { const k = rkey(); r = { op: "delete", got: c.delete(k), want: m.delete(norm(k)) }; }
                else if (p < 54) { const ks = randArr(ri(15), rkey); r = { op: "getMany", got: c.getMany(ks), want: ks.map(get) }; }
                else if (p < 60) { const ks = randArr(ri(15), rkey), vs = ks.map(val); c.setMany(ks, vs); ks.forEach((k, i) => set(k, vs[i])); r = { op: "setMany", got: c.size, want: m.size }; }
                else if (p < 64) { const ks = randArr(ri(15), rkey); r = { op: "hasMany", got: c.hasMany(ks), want: Uint8Array.from(ks.map(k => m.has(norm(k)) ? 1 : 0)) }; }
                else if (p < 68) { const ks = randArr(ri(15), rkey); let n = 0; ks.forEach(k => { if (m.delete(norm(k))) n++; }); r = { op: "deleteMany", got: c.deleteMany(ks), want: n }; }
                else if (p < 75) { const k = keysMru(); r = { op: "iter", got: [[...c.keys()], [...c.values()], [...c], c.entries(), [...c.rkeys()], [...c.rvalues()], [...c.rentries()]], want: [k, k.map(x => m.get(norm(x)).v), k.map(x => [x, m.get(norm(x)).v]), k.map(x => [x, m.get(norm(x)).v]), k.slice().reverse(), k.slice().reverse().map(x => m.get(norm(x)).v), k.slice().reverse().map(x => [x, m.get(norm(x)).v])] }; }
                else if (p < 80) { const cl = c.clone(); r = { op: "clone/equals", got: [cl.equals(c), c.equals(cl), [...cl.keys()], cl.capacity, cl.maxSize], want: [true, true, keysMru(), cap, useMax ? maxSize : 0] }; }
                else if (p < 83) { const f = LRU.from([...c.rentries()], cap, useMax ? { maxSize, sizeCalculation: v => v.length } : undefined); r = { op: "from", got: [f.equals(c), f.size], want: [true, m.size] }; }
                else if (p < 85) { c.clear(); m.clear(); r = { op: "clear", got: c.size, want: 0 }; }
                else if (p < 88) { const b = LRU.deserialize(c.serialize()); r = { op: "serialize", got: [[...b.entries()], b.capacity], want: [c.entries(), cap] }; }
                else r = { op: "size", got: [c.size, useMax ? c.calculatedSize : 0, c.shrinkToFit() === c, c.bytes > 0], want: [m.size, useMax ? total() : 0, true, true] };
                const tag = "LRU seed " + s + " op " + op + " " + r.op;
                eq(r.got, r.want, tag);
                eq([c.stats.hits, c.stats.misses, c.stats.evictions, c.size], [hits, misses, evictions, m.size], tag + " stats");
                eq(ev, mev, tag + " onEvict");
                if (fails > 20) return;
            }
        }
    });
}
lruSeq(false);
lruSeq(true);

__kitS.end();
print("test_structures_ds1a_model: " + checks + " checks, " + fails + " failures");
if (fails) throw new Error(fails + " failures");
