// covers: contract dyna:ffi.* -- pointers, owned memory, layouts, register-only calls, callbacks, the unsafe gate, hostile inputs
import { describeModule } from "dyna:test";
import { Pointer, OwnedBuffer, OwnedPointer, FFIArena, StructLayout, UnionLayout, Callback, Library, alloc, cstring, sizeof, alignof, copy, lastErrno, SUFFIX, unsafe } from "dyna:ffi";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile } from "dyna:file";

const m = describeModule("dyna:ffi");
const err = (f) => { try { f(); } catch (e) { return e.constructor.name; } return "no throw"; };
const errAsync = async (f) => { try { await f(); } catch (e) { return e.constructor.name; } return "no throw"; };
const darwin = sys.platform() === "darwin";
const LIBC = darwin ? "/usr/lib/libSystem.B.dylib" : "libc.so.6";
const LIBM = darwin ? LIBC : "libm.so.6";
const OPEN = { allowSearchPath: !darwin };
const open = (path, syms) => Library.open(path, syms, path === LIBC || path === LIBM ? OPEN : undefined);

m.fn("sizeof, alignof and layouts", (t) => {
    t.it("reports primitive sizes and alignments", (a) => {
        const sizes = { bool: 1, i8: 1, u8: 1, i16: 2, u16: 2, i32: 4, u32: 4, f32: 4, i64: 8, u64: 8, f64: 8, usize: 8, isize: 8, ptr: 8, mutptr: 8, cstring: 8 };
        for (const [k, v] of Object.entries(sizes)) { a.expect(sizeof(k)).toBe(v); a.expect(alignof(k)).toBe(v); }
        a.expect(err(() => sizeof("void"))).toBe("TypeError");
        a.expect(err(() => sizeof("nope"))).toBe("TypeError");
        a.expect(err(() => sizeof())).toBe("TypeError");
        a.expect(err(() => sizeof(5))).toBe("TypeError");
        a.expect(err(() => sizeof("i32\0"))).toBe("TypeError");
        a.expect(err(() => new StructLayout([{ name: "a", type: "u8\0x" }]))).toBe("TypeError");
        a.expect(SUFFIX).toBe(darwin ? ".dylib" : ".so");
    });
    t.it("lays a struct out with C padding", (a) => {
        const s = new StructLayout([{ name: "a", type: "u8" }, { name: "b", type: "i32" }, { name: "c", type: "u8" }, { name: "d", type: "f64" }]);
        a.expect(s.size).toBe(24);
        a.expect(s.align).toBe(8);
        a.expect(s.fields.map((f) => f.offset)).toEqual([0, 4, 8, 16]);
        a.expect(s.offsetOf("d")).toBe(16);
        a.expect(sizeof(s)).toBe(24);
        a.expect(alignof(s)).toBe(8);
        const p = new StructLayout([{ name: "a", type: "u8" }, { name: "b", type: "i32" }], { packed: true });
        a.expect(p.size).toBe(5);
        a.expect(p.align).toBe(1);
    });
    t.it("handles arrays, nested layouts and unions", (a) => {
        const inner = new StructLayout([{ name: "x", type: "i16" }, { name: "y", type: "i16" }]);
        const s = new StructLayout([{ name: "key", type: "u8", length: 4 }, { name: "pt", type: inner }, { name: "v", type: "i32", length: 2 }]);
        a.expect(s.size).toBe(16);
        const buf = s.alloc();
        s.write(buf, { key: new Uint8Array([1, 2, 3, 4]), pt: new Uint8Array([5, 0, 6, 0]), v: [7, -8] });
        const r = s.read(buf);
        a.expect(Array.from(r.key)).toEqual([1, 2, 3, 4]);
        a.expect(Array.from(r.pt)).toEqual([5, 0, 6, 0]);
        a.expect(r.v).toEqual([7, -8]);
        a.expect(inner.read(r.pt)).toEqual({ x: 5, y: 6 });
        const u = new UnionLayout([{ name: "i", type: "i32" }, { name: "f", type: "f32" }, { name: "b", type: "u8", length: 8 }]);
        a.expect(u.size).toBe(8);
        a.expect(u.align).toBe(4);
        const ub = u.alloc();
        u.writeField(ub, "f", 1.0);
        a.expect(u.readField(ub, "i")).toBe(0x3f800000);
        a.expect(Array.from(u.readField(ub, "b")).slice(0, 4)).toEqual([0, 0, 0x80, 0x3f]);
        ub.close();
        buf.close();
    });
    t.it("round-trips every field type and refuses bad values", (a) => {
        const s = new StructLayout([{ name: "b", type: "bool" }, { name: "i8", type: "i8" }, { name: "u16", type: "u16" }, { name: "i32", type: "i32" }, { name: "u64", type: "u64" },
            { name: "f32", type: "f32" }, { name: "f64", type: "f64" }, { name: "p", type: "ptr" }]);
        const buf = s.alloc();
        const vals = { b: true, i8: -128, u16: 65535, i32: -2147483648, u64: 18446744073709551615n, f32: 0.5, f64: -1.25e300, p: null };
        s.write(buf, vals);
        const r = s.read(buf);
        a.expect(r.b).toBe(true);
        a.expect(r.i8).toBe(-128);
        a.expect(r.u16).toBe(65535);
        a.expect(r.i32).toBe(-2147483648);
        a.expect(r.u64).toBe(18446744073709551615n);
        a.expect(r.f32).toBe(0.5);
        a.expect(r.f64).toBe(-1.25e300);
        a.expect(r.p.isNull).toBe(true);
        for (const bad of [{ i8: 128 }, { i8: 1.5 }, { u16: -1 }, { i32: 2147483648 }, { u64: -1n }, { u64: 2n ** 64n }, { b: 1 }, { f64: "1" }, { nope: 1 }, { i8: "5" }])
            a.expect(err(() => s.write(buf, bad)) !== "no throw").toBe(true);
        a.expect(s.read(buf).i8).toBe(-128);
        buf.close();
    });
    t.it("refuses malformed layouts", (a) => {
        const bad = [undefined, [], 5, [{}], [{ name: "a" }], [{ name: "a", type: "void" }], [{ name: "a", type: "nope" }], [{ name: "", type: "u8" }], [{ name: "a\0b", type: "u8" }],
            [{ name: "a", type: "u8" }, { name: "a", type: "u8" }], [{ name: "a", type: "u8", length: 0 }], [{ name: "a", type: "u8", length: 65537 }], [{ name: "a", type: "u8", length: 1.5 }],
            [{ name: "n".repeat(257), type: "u8" }], [5], [{ name: "a", type: "u8", length: 65536 }].concat(Array.from({ length: 5000 }, (_, i) => ({ name: "f" + i, type: "u8" })))];
        for (const b of bad) a.expect(err(() => new StructLayout(b)) !== "no throw").toBe(true);
        a.expect(err(() => new StructLayout([{ name: "a", type: "u8" }], { packed: 1 }))).toBe("TypeError");
        a.expect(err(() => new StructLayout([{ name: "a", type: "u8" }], { nope: 1 }))).toBe("TypeError");
        a.expect(err(() => new UnionLayout([{ name: "a", type: "u8" }], { packed: true }))).toBe("TypeError");
        a.expect(err(() => new StructLayout([{ name: "a", type: "u8", extra: 1 }]))).toBe("no throw");
        const huge = new StructLayout([{ name: "a", type: "u8", length: 65536 }]);
        a.expect(err(() => new StructLayout([{ name: "x", type: huge, length: 65536 }, { name: "y", type: huge, length: 65536 }]))).toBe("RangeError");
        a.expect(err(() => huge.alloc(1 << 20))).toBe("RangeError");
    });
    t.it("survives hostile field specs and sources", (a) => {
        let hits = 0;
        const spec = [{ get name() { hits++; throw new Error("g"); }, type: "u8" }];
        a.expect(err(() => new StructLayout(spec))).toBe("Error");
        a.expect(err(() => new StructLayout(new Proxy([], { get() { throw new Error("trap"); } })))).toBe("Error");
        const s = new StructLayout([{ name: "a", type: "i32" }]);
        a.expect(err(() => s.read(new Uint8Array(3)))).toBe("RangeError");
        a.expect(err(() => s.read(null))).toBe("TypeError");
        a.expect(err(() => s.read({}))).toBe("TypeError");
        a.expect(err(() => s.write(new Uint8Array(8), { get a() { throw new Error("v"); } }))).toBe("Error");
        a.expect(err(() => s.offsetOf({ toString() { return "a"; } }))).toBe("TypeError");
        a.expect(err(() => s.offsetOf("zz"))).toBe("TypeError");
        a.expect(hits).toBe(1);
        const view = new Uint8Array(8);
        s.write(view, { a: 7 }, 4);
        a.expect(Array.from(view)).toEqual([0, 0, 0, 0, 7, 0, 0, 0]);
        a.expect(s.read(view, 4).a).toBe(7);
        a.expect(err(() => s.read(view, 5))).toBe("RangeError");
        a.expect(err(() => s.read(view, -1))).toBe("RangeError");
    });
});

m.fn("Pointer, OwnedBuffer and arenas", (t) => {
    t.it("cannot be constructed by hand", (a) => {
        a.expect(err(() => new Pointer())).toBe("TypeError");
        a.expect(err(() => new OwnedBuffer())).toBe("TypeError");
        a.expect(Pointer.NULL.isNull).toBe(true);
        a.expect(Pointer.NULL.address).toBe(0n);
        a.expect(Pointer.NULL.byteLength).toBe(null);
        a.expect(String(Pointer.NULL)).toBe("Pointer(0x0)");
        a.expect(err(() => Pointer.NULL.readU8())).toBe("TypeError");
    });
    t.it("reads and writes typed values inside its bounds", (a) => {
        const b = alloc(64);
        const p = b.pointer;
        a.expect(p.byteLength).toBe(64);
        a.expect(p.isNull).toBe(false);
        p.writeI8(-1, 0); p.writeU8(200, 1); p.writeI16(-2, 2); p.writeU16(65000, 4); p.writeI32(-5, 8); p.writeU32(4000000000, 12);
        p.writeI64(-9n, 16); p.writeU64(2n ** 63n, 24); p.writeF32(1.5, 32); p.writeF64(-2.5, 40); p.writePtr(p, 48);
        a.expect([p.readI8(0), p.readU8(1), p.readI16(2), p.readU16(4), p.readI32(8), p.readU32(12)]).toEqual([-1, 200, -2, 65000, -5, 4000000000]);
        a.expect([p.readI64(16), p.readU64(24), p.readF32(32), p.readF64(40)]).toEqual([-9n, 2n ** 63n, 1.5, -2.5]);
        a.expect(p.readPtr(48).equals(p)).toBe(true);
        a.expect(p.readI32() === p.readI32(0)).toBe(true);
        a.expect(err(() => p.readU8(64))).toBe("RangeError");
        a.expect(err(() => p.readU64(57))).toBe("RangeError");
        a.expect(err(() => p.writeU32(1, 61))).toBe("RangeError");
        a.expect(err(() => p.readU8(-1))).toBe("RangeError");
        a.expect(err(() => p.readU8(1.5))).toBe("RangeError");
        a.expect(err(() => p.readU8("1"))).toBe("TypeError");
        a.expect(err(() => p.writeU8(256))).toBe("RangeError");
        a.expect(err(() => p.writeU8())).toBe("TypeError");
        a.expect(err(() => p.writeI64(2n ** 63n))).toBe("RangeError");
        a.expect(err(() => p.writeU64(-1))).toBe("RangeError");
        a.expect(err(() => p.writeU64(2 ** 53))).toBe("RangeError");
        a.expect(err(() => p.writePtr(5))).toBe("TypeError");
        b.close();
    });
    t.it("offsets within bounds and keeps the narrowed span", (a) => {
        const b = alloc(16);
        const q = b.pointer.offset(8);
        a.expect(q.byteLength).toBe(8);
        q.writeU32(0xdeadbeef);
        a.expect(b.pointer.readU32(8)).toBe(0xdeadbeef);
        a.expect(b.pointer.offset(16n).byteLength).toBe(0);
        a.expect(err(() => b.pointer.offset(17))).toBe("RangeError");
        a.expect(err(() => b.pointer.offset(-1))).toBe("RangeError");
        a.expect(err(() => b.pointer.offset())).toBe("TypeError");
        a.expect(err(() => q.readU32(8))).toBe("RangeError");
        a.expect(b.pointer.equals(b.pointer.offset(0))).toBe(true);
        a.expect(b.pointer.equals(q)).toBe(false);
        a.expect(err(() => b.pointer.equals({}))).toBe("TypeError");
        b.close();
    });
    t.it("poisons every pointer when its owner closes", (a) => {
        const b = alloc(8);
        const p = b.pointer;
        const q = p.offset(4);
        a.expect(p.poisoned).toBe(false);
        b.close();
        a.expect(p.poisoned).toBe(true);
        a.expect(q.poisoned).toBe(true);
        a.expect(err(() => p.readU8())).toBe("TypeError");
        a.expect(err(() => q.writeU8(1))).toBe("TypeError");
        a.expect(err(() => b.pointer)).toBe("TypeError");
        a.expect(b.closed).toBe(true);
        b.close();
    });
    t.it("exposes bytes that detach on close and never outlive their memory", (a) => {
        const b = alloc(8);
        const v = b.bytes;
        a.expect(b.bytes === v).toBe(true);
        v[0] = 9;
        a.expect(b.pointer.readU8()).toBe(9);
        a.expect(v.byteLength).toBe(8);
        b.close();
        a.expect(v.byteLength).toBe(0);
        const keep = alloc(4).bytes;
        keep[3] = 7;
        a.expect(keep[3]).toBe(7);
    });
    t.it("allocates with alignment, zeroing and limits", (a) => {
        for (const al of [1, 2, 16, 64, 4096]) {
            const b = alloc(10, { align: al });
            a.expect(b.pointer.address % BigInt(al)).toBe(0n);
            b.close();
        }
        a.expect(Array.from(alloc(16).bytes)).toEqual(new Array(16).fill(0));
        a.expect(alloc(0).byteLength).toBe(0);
        for (const bad of [[-1], [1.5], [2 ** 31], ["8"], [8, { align: 3 }], [8, { align: 0 }], [8, { align: 65537 }], [8, { zero: 1 }], [8, 5]])
            a.expect(err(() => alloc(...bad)) !== "no throw").toBe(true);
        a.expect(err(() => alloc())).toBe("TypeError");
        a.expect(err(() => alloc(2 ** 30 + 1))).toBe("RangeError");
    });
    t.it("copies, views and wipes", (a) => {
        const b = alloc(8);
        b.bytes.set([1, 2, 3, 4, 5, 6, 7, 8]);
        const p = b.pointer;
        a.expect(Array.from(p.copyBytes(3, 2))).toEqual([3, 4, 5]);
        const dst = new Uint8Array(4);
        a.expect(p.copyInto(dst, 4)).toBe(4);
        a.expect(Array.from(dst)).toEqual([5, 6, 7, 8]);
        a.expect(err(() => p.copyInto(new Uint8Array(4), 6))).toBe("RangeError");
        a.expect(err(() => p.copyInto(new ArrayBuffer(4)))).toBe("TypeError");
        a.expect(err(() => p.copyBytes(9))).toBe("RangeError");
        let kept;
        const r = p.withView(4, (v) => { kept = v; v[0] = 42; return v.byteLength; }, 4);
        a.expect(r).toBe(4);
        a.expect(p.readU8(4)).toBe(42);
        a.expect(kept.byteLength).toBe(0);
        p.withView(4, (v) => {
            a.expect(err(() => v.buffer.transfer())).toBe("TypeError");
            a.expect(err(() => v.buffer.transfer(8))).toBe("TypeError");
            a.expect(err(() => v.buffer.transfer(0))).toBe("TypeError");
            a.expect(err(() => v.buffer.transferToImmutable())).toBe("TypeError");
        }, 4);
        a.expect(err(() => p.withView(2, () => { throw new Error("inside"); }))).toBe("Error");
        a.expect(err(() => p.withView(9, () => 1))).toBe("RangeError");
        a.expect(err(() => p.withView(2, 5))).toBe("TypeError");
        const w = alloc(4).wipeOnClose();
        a.expect(w instanceof OwnedBuffer).toBe(true);
        w.bytes.fill(0xff);
        w.close();
        const x = alloc(4, { wipeOnClose: true });
        x.close();
        const src = alloc(4);
        src.bytes.set([9, 9, 9, 9]);
        const dstb = alloc(4);
        copy(dstb, src, 4);
        a.expect(Array.from(dstb.bytes)).toEqual([9, 9, 9, 9]);
        copy(dstb, new Uint8Array([1, 2]), 2);
        a.expect(Array.from(dstb.bytes)).toEqual([1, 2, 9, 9]);
        a.expect(err(() => copy(dstb, src, 5))).toBe("RangeError");
        a.expect(err(() => copy(new ArrayBuffer(4), src, 1))).toBe("TypeError");
        a.expect(err(() => copy(dstb, src))).toBe("TypeError");
        src.close(); dstb.close(); b.close();
    });
    t.it("makes C strings", (a) => {
        const c = cstring("héllo");
        a.expect(c.byteLength).toBe(7);
        a.expect(c.pointer.readCString()).toBe("héllo");
        a.expect(c.pointer.readCString(0, 7)).toBe("héllo");
        a.expect(err(() => c.pointer.readCString(0, 3))).toBe("RangeError");
        a.expect(err(() => c.pointer.readCString(100))).toBe("RangeError");
        a.expect(err(() => cstring("a\0b"))).toBe("TypeError");
        a.expect(err(() => cstring({ toString() { return "x"; } }))).toBe("TypeError");
        a.expect(err(() => cstring())).toBe("TypeError");
        a.expect(cstring("").pointer.readCString()).toBe("");
        c.close();
    });
    t.it("hands out arena memory and poisons it on reset and close", (a) => {
        const ar = new FFIArena({ initialBytes: 1024, maxBytes: 4096 });
        const p = ar.alloc(100);
        a.expect(p.byteLength).toBe(100);
        a.expect(p.readU8(99)).toBe(0);
        const s = ar.cstring("abc");
        a.expect(s.readCString()).toBe("abc");
        const c = ar.copy(new Uint8Array([1, 2, 3]));
        a.expect(Array.from(c.copyBytes(3))).toEqual([1, 2, 3]);
        const al = ar.alloc(8, { align: 64 });
        a.expect(al.address % 64n).toBe(0n);
        a.expect(ar.usedBytes >= 100 + 4 + 3 + 8).toBe(true);
        a.expect(ar.capacityBytes >= 1024).toBe(true);
        for (let i = 0; i < 3; i++) ar.alloc(900);
        a.expect(err(() => ar.alloc(4096))).toBe("RangeError");
        ar.reset();
        a.expect(p.poisoned).toBe(true);
        a.expect(s.poisoned).toBe(true);
        a.expect(err(() => p.readU8())).toBe("TypeError");
        a.expect(ar.usedBytes).toBe(0);
        const fresh = ar.alloc(10);
        a.expect(fresh.poisoned).toBe(false);
        ar.close();
        a.expect(fresh.poisoned).toBe(true);
        a.expect(err(() => ar.alloc(1))).toBe("TypeError");
    });
    t.it("validates arena options", (a) => {
        for (const bad of [5, { initialBytes: 10 }, { maxBytes: 2 ** 27 }, { initialBytes: 4096, maxBytes: 2048 }, { initialBytes: "x" }, { nope: 1 }, { wipeOnClose: 1 }])
            a.expect(err(() => new FFIArena(bad)) !== "no throw").toBe(true);
        const ar = new FFIArena({ wipeOnClose: true });
        a.expect(err(() => ar.alloc(-1))).toBe("RangeError");
        a.expect(err(() => ar.alloc(8, { align: 5 }))).toBe("RangeError");
        a.expect(err(() => ar.cstring("a\0"))).toBe("TypeError");
        a.expect(err(() => ar.copy(5))).toBe("TypeError");
        a.expect(err(() => ar.copy())).toBe("TypeError");
        a.expect(ar.copy(new Uint8Array(0)).byteLength).toBe(0);
        ar.close();
    });
    t.it("runs an OwnedPointer destructor once, or not at all when released", (a) => {
        const b = alloc(8);
        const seen = [];
        const o = new OwnedPointer(b.pointer, (p) => seen.push(p.address));
        a.expect(o.pointer.equals(b.pointer)).toBe(true);
        o.close();
        o.close();
        a.expect(seen).toEqual([b.pointer.address]);
        const o2 = new OwnedPointer(b.pointer, () => seen.push("never"));
        const raw = o2.release();
        a.expect(raw.equals(b.pointer)).toBe(true);
        a.expect(err(() => o2.release())).toBe("TypeError");
        o2.close();
        a.expect(seen.length).toBe(1);
        const o3 = new OwnedPointer(b.pointer, () => { throw new Error("dtor"); });
        a.expect(err(() => o3.close())).toBe("Error");
        a.expect(o3.closed).toBe(true);
        a.expect(err(() => new OwnedPointer(5, () => 1))).toBe("TypeError");
        a.expect(err(() => new OwnedPointer(b.pointer, 5))).toBe("TypeError");
        a.expect(err(() => new OwnedPointer(b.pointer))).toBe("TypeError");
        b.close();
        a.expect(err(() => new OwnedPointer(b.pointer, () => 1))).toBe("TypeError");
    });
});

m.fn("Library calls", (t) => {
    const need = (a) => { try { return open(LIBC, { getpid: { args: [], returns: "i32" } }); } catch (e) { a.skip("no libc: " + e.message); } };
    t.it("opens a library and calls integer, string and float functions", (a) => {
        const libc = need(a);
        if (!libc) return;
        libc.close();
        const L = open(LIBC, { strlen: { args: ["cstring"], returns: "usize" }, abs: { args: ["i32"], returns: "i32" }, toupper: { args: ["i32"], returns: "i32" },
            atoi: { args: ["cstring"], returns: "i32" }, labs: { args: ["i64"], returns: "i64" }, getpid: { args: [], returns: "i32" } });
        a.expect(L.symbols.strlen("hello")).toBe(5n);
        a.expect(L.symbols.strlen(cstring("abc"))).toBe(3n);
        a.expect(L.symbols.strlen(cstring("abc").pointer)).toBe(3n);
        a.expect(L.symbols.strlen(new TextEncoder().encode("héllo"))).toBe(6n);
        a.expect(L.symbols.abs(-7)).toBe(7);
        a.expect(L.symbols.toupper(97)).toBe(65);
        a.expect(L.symbols.atoi("123")).toBe(123);
        a.expect(L.symbols.labs(-5n)).toBe(5n);
        a.expect(L.symbols.labs(-5)).toBe(5n);
        a.expect(L.symbols.getpid()).toBe(sys.pid());
        a.expect(L.symbols.strlen.name).toBe("strlen");
        a.expect(L.symbol("strlen") instanceof Pointer).toBe(true);
        a.expect(L.symbol("no_such_symbol_xyz")).toBe(null);
        L.close();
        a.expect(L.closed).toBe(true);
        a.expect(err(() => L.symbols)).toBe("TypeError");
    });
    t.it("reads a returned string before the argument copies are freed", (a) => {
        const L = open(LIBC, { strchr: { args: ["cstring", "i32"], returns: "cstring" }, strstr: { args: ["cstring", "cstring"], returns: "cstring" } });
        a.expect(L.symbols.strchr("hello world", 119)).toBe("world");
        a.expect(L.symbols.strstr("hello world", "lo w")).toBe("lo world");
        a.expect(L.symbols.strchr("abc", 122)).toBe(null);
        L.close();
    });
    t.it("refuses an unknown key in an allocation option bag", (a) => {
        a.expect(err(() => alloc(8, { __bogus: 1 }))).toBe("TypeError");
        a.expect(err(() => cstring("x", { __bogus: 1 }))).toBe("TypeError");
        a.expect(err(() => cstring("x", 5))).toBe("TypeError");
        const ar = new FFIArena();
        a.expect(err(() => ar.alloc(8, { __bogus: 1 }))).toBe("TypeError");
        a.expect(err(() => ar.alloc(8, { wipeOnClose: true }))).toBe("TypeError");
        ar.close();
        a.expect(alloc(8, { zero: true, align: 8, wipeOnClose: true }).byteLength).toBe(8);
    });
    t.it("passes and returns floats in the right registers", (a) => {
        const M = open(LIBM, { sqrt: { args: ["f64"], returns: "f64" }, sqrtf: { args: ["f32"], returns: "f32" }, pow: { args: ["f64", "f64"], returns: "f64" }, fabsf: { args: ["f32"], returns: "f32" },
            ldexp: { args: ["f64", "i32"], returns: "f64" } });
        a.expect(M.symbols.sqrt(2)).toBe(Math.SQRT2);
        a.expect(M.symbols.sqrtf(4)).toBe(2);
        a.expect(M.symbols.pow(2, 10)).toBe(1024);
        a.expect(M.symbols.fabsf(-1.5)).toBe(1.5);
        a.expect(M.symbols.ldexp(1.5, 4)).toBe(24);
        a.expect(Number.isNaN(M.symbols.sqrt(-1))).toBe(true);
        a.expect(err(() => M.symbols.sqrt("2"))).toBe("TypeError");
        a.expect(err(() => M.symbols.ldexp(1, 2 ** 31))).toBe("RangeError");
        M.close();
    });
    t.it("writes through a mutable pointer and refuses borrowed or immutable sources where it must", (a) => {
        const L = open(LIBC, { memset: { args: ["mutptr", "i32", "usize"], returns: "ptr" }, memcmp: { args: ["ptr", "ptr", "usize"], returns: "i32" }, strlen: { args: ["cstring"], returns: "usize" } });
        const b = alloc(8);
        const r = L.symbols.memset(b, 0x41, 8);
        a.expect(r.address).toBe(b.pointer.address);
        a.expect(Array.from(b.bytes)).toEqual(new Array(8).fill(0x41));
        const view = new Uint8Array(8);
        L.symbols.memset(view, 7, 8);
        a.expect(Array.from(view)).toEqual(new Array(8).fill(7));
        a.expect(err(() => L.symbols.memset(new ArrayBuffer(8), 1, 8))).toBe("TypeError");
        a.expect(err(() => L.symbols.memset(new Uint8Array(new SharedArrayBuffer(8)), 1, 8))).toBe("TypeError");
        a.expect(L.symbols.memcmp(new Uint8Array([1, 2]), new Uint8Array([1, 2]), 2)).toBe(0);
        a.expect(L.symbols.memcmp(new ArrayBuffer(2), b, 2) !== 0).toBe(true);
        a.expect(L.symbols.memset(null, 0, 0).isNull).toBe(true);
        a.expect(err(() => L.symbols.memset(5, 1, 1))).toBe("TypeError");
        b.close();
        a.expect(err(() => L.symbols.memset(b, 1, 1))).toBe("TypeError");
        a.expect(err(() => L.symbols.strlen("a\0b"))).toBe("TypeError");
        a.expect(err(() => L.symbols.strlen(5))).toBe("TypeError");
        L.close();
    });
    t.it("checks argument counts and register limits", (a) => {
        const L = open(LIBC, { abs: { args: ["i32"], returns: "i32" } });
        a.expect(err(() => L.symbols.abs())).toBe("TypeError");
        a.expect(err(() => L.symbols.abs(1, 2))).toBe("TypeError");
        L.close();
        const bad = (spec) => err(() => open(LIBC, { abs: spec }));
        a.expect(bad({ args: ["i32", "i32", "i32", "i32", "i32", "i32", "i32"], returns: "i32" })).toBe("RangeError");
        a.expect(bad({ args: new Array(9).fill("f64"), returns: "i32" })).toBe("RangeError");
        a.expect(bad({ args: new Array(15).fill("f64"), returns: "i32" })).toBe("RangeError");
        a.expect(bad({ args: [new StructLayout([{ name: "a", type: "u8" }])], returns: "i32" })).toBe("TypeError");
        a.expect(bad({ args: ["i32"], returns: new StructLayout([{ name: "a", type: "u8" }]) })).toBe("TypeError");
        a.expect(bad({ args: ["void"], returns: "i32" })).toBe("TypeError");
        a.expect(bad({ args: ["i32"] })).toBe("TypeError");
        a.expect(bad({ returns: "i32" })).toBe("TypeError");
        a.expect(bad({ args: ["i32"], returns: "i32", nope: 1 })).toBe("TypeError");
        a.expect(bad({ args: ["i32"], returns: "i32", nonblocking: "yes" })).toBe("TypeError");
        a.expect(bad({ args: ["i32"], returns: "i32", errno: 1 })).toBe("TypeError");
        a.expect(bad({ args: ["i32"], returns: "i32", fixedArgs: 2 })).toBe("RangeError");
        a.expect(bad(5)).toBe("TypeError");
        a.expect(err(() => open(LIBC, { no_such_symbol_xyz: { args: [], returns: "void" } }))).toBe("TypeError");
        a.expect(err(() => open(LIBC, 5))).toBe("TypeError");
    });
    t.it("captures errno only when asked", (a) => {
        const L = open(LIBC, { strtol: { args: ["cstring", "ptr", "i32"], returns: "i64", errno: true }, atoi: { args: ["cstring"], returns: "i32" } });
        a.expect(L.symbols.strtol("99999999999999999999999", null, 10)).toBe(9223372036854775807n);
        a.expect(lastErrno()).toBe(34);
        L.symbols.strtol("12", null, 10);
        a.expect(lastErrno()).toBe(0);
        L.close();
    });
    t.it("handles a variadic function where the platform allows it", (a) => {
        const spec = { snprintf: { args: ["mutptr", "usize", "cstring", "i32", "f64"], returns: "i32", fixedArgs: 3 } };
        if (darwin && sys.arch() === "arm64") {
            a.expect(err(() => open(LIBC, spec))).toBe("TypeError");
            return;
        }
        const L = open(LIBC, spec);
        const b = alloc(64);
        const n = L.symbols.snprintf(b, 64n, "%d|%.2f", 42, 2.5);
        a.expect(n).toBe(7);
        a.expect(b.pointer.readCString()).toBe("42|2.50");
        b.close();
        L.close();
    });
    t.it("reads and writes an exported global", (a) => {
        const L = open(LIBC, { getpid: { args: [], returns: "i32" } });
        const g = L.global("optind", "i32");
        const old = g.get();
        g.set(old + 1);
        a.expect(g.get()).toBe(old + 1);
        g.set(old);
        a.expect(err(() => g.set(2 ** 31))).toBe("RangeError");
        a.expect(err(() => g.set())).toBe("TypeError");
        a.expect(err(() => L.global("no_such_global_xyz", "i32"))).toBe("TypeError");
        a.expect(err(() => L.global("optind", "void"))).toBe("TypeError");
        a.expect(err(() => L.global("optind"))).toBe("TypeError");
        L.close();
        a.expect(err(() => g.get())).toBe("TypeError");
    });
    t.it("runs a nonblocking call off the JS thread and refuses a close while it is in flight", async (a) => {
        const L = open(LIBC, { usleep: { args: ["u32"], returns: "i32", nonblocking: true }, getpid: { args: [], returns: "i32", nonblocking: true }, strlen: { args: ["cstring"], returns: "usize", nonblocking: true } });
        a.expect(await L.symbols.getpid()).toBe(sys.pid());
        a.expect(await L.symbols.strlen("abcd")).toBe(4n);
        a.expect(err(() => L.symbols.strlen(new Uint8Array(4)))).toBe("TypeError");
        const keep = cstring("owned");
        a.expect(await L.symbols.strlen(keep)).toBe(5n);
        let ticks = 0;
        const iv = setInterval(() => ticks++, 5);
        const p = L.symbols.usleep(150000);
        a.expect(err(() => L.close())).toBe("TypeError");
        await p;
        clearInterval(iv);
        a.expect(ticks > 3).toBe(true);
        L.close();
        keep.close();
    });
    t.it("keeps an owned buffer alive for a nonblocking call after it is closed", async (a) => {
        const L = open(LIBC, { usleep: { args: ["u32"], returns: "i32", nonblocking: true }, memset: { args: ["mutptr", "i32", "usize"], returns: "ptr", nonblocking: true } });
        const b = alloc(1024);
        const p = L.symbols.memset(b, 1, 1024);
        b.close();
        a.expect((await p).byteLength).toBe(null);
        L.close();
    });
    t.it("validates Library.open", (a) => {
        a.expect(err(() => Library.open("relative.so", {}))).toBe("TypeError");
        a.expect(err(() => Library.open("", {}))).toBe("TypeError");
        a.expect(err(() => Library.open("/x\0y", {}))).toBe("TypeError");
        a.expect(err(() => Library.open(5, {}))).toBe("TypeError");
        a.expect(err(() => Library.open({}, {}))).toBe("TypeError");
        a.expect(err(() => Library.open(undefined, {}))).toBe("TypeError");
        a.expect(err(() => Library.open("/nonexistent/lib.so", {}))).toBe("Error");
        a.expect(err(() => Library.open("/nonexistent/lib.so"))).toBe("TypeError");
        a.expect(err(() => Library.open(LIBC, {}, { nope: 1 }))).toBe("TypeError");
        a.expect(err(() => Library.open(LIBC, {}, { lazy: 1 }))).toBe("TypeError");
        a.expect(err(() => Library.open(LIBC, {}, { sha256: 5 }))).toBe("TypeError");
        a.expect(err(() => Library.open(LIBC, {}, { sha256: "zz" }))).toBe("TypeError");
        a.expect(err(() => Library.open("libc", {}, { allowSearchPath: true, sha256: "a".repeat(64) }))).toBe("TypeError");
        a.expect(err(() => Library.open(null, {}))).toBe("Error");
        a.expect(err(() => new Library())).toBe("TypeError");
        let hits = 0;
        a.expect(err(() => Library.open(LIBC, { get x() { hits++; throw new Error("g"); } }, OPEN))).toBe("Error");
        a.expect(hits).toBe(1);
    });
    t.it("pins the file's sha256 before it opens it", (a) => {
        const dir = makeTempDir("ffi_");
        try {
            const f = `${String(dir)}/not-a-library.so`;
            writeFile(f, "just text");
            a.expect(err(() => Library.open(f, {}, { sha256: "0".repeat(64) }))).toBe("Error");
            let msg = "";
            try { Library.open(f, {}, { sha256: "0".repeat(64) }); } catch (e) { msg = e.message; }
            a.expect(msg.includes("does not match")).toBe(true);
            a.expect(err(() => Library.open(f, {}, { sha256: "A".repeat(64) }))).toBe("TypeError");
            a.expect(err(() => Library.open(f, {}, { sha256: "0".repeat(63) }))).toBe("TypeError");
            a.expect(err(() => Library.open(f, {}))).toBe("Error");
        } finally { removeAll(dir); }
    });
});

m.fn("Callback", (t) => {
    t.it("lets C call back into JS (qsort comparator)", (a) => {
        const L = open(LIBC, { qsort: { args: ["mutptr", "usize", "usize", "ptr"], returns: "void" } });
        const cmp = new Callback({ args: ["ptr", "ptr"], returns: "i32" }, (x, y) => x.readI32() - y.readI32());
        a.expect(cmp.pointer.isNull).toBe(false);
        const b = alloc(5 * 4);
        const vals = [5, 3, 9, -1, 4];
        vals.forEach((v, i) => b.pointer.writeI32(v, i * 4));
        L.symbols.qsort(b, 5, 4, cmp.pointer);
        a.expect(vals.map((_, i) => b.pointer.readI32(i * 4))).toEqual([-1, 3, 4, 5, 9]);
        b.close();
        cmp.close();
        L.close();
    });
    t.it("returns zero and reports to onError when the function throws", (a) => {
        const L = open(LIBC, { qsort: { args: ["mutptr", "usize", "usize", "ptr"], returns: "void" } });
        const errs = [];
        const cmp = new Callback({ args: ["ptr", "ptr"], returns: "i32", onError: (e) => errs.push(e.message) }, () => { throw new Error("boom"); });
        const b = alloc(12);
        L.symbols.qsort(b, 3, 4, cmp.pointer);
        a.expect(errs.length > 0 && errs.every((m) => m === "boom")).toBe(true);
        const quiet = new Callback({ args: ["ptr", "ptr"], returns: "i32" }, () => { throw new Error("silent"); });
        L.symbols.qsort(b, 3, 4, quiet.pointer);
        const weird = new Callback({ args: ["ptr", "ptr"], returns: "i32" }, () => "not a number");
        L.symbols.qsort(b, 3, 4, weird.pointer);
        b.close(); cmp.close(); quiet.close(); weird.close();
        L.close();
    });
    t.it("poisons its pointer on close and frees its trampoline", (a) => {
        const cb = new Callback({ args: [], returns: "void" }, () => {});
        const p = cb.pointer;
        a.expect(p.poisoned).toBe(false);
        cb.close();
        a.expect(p.poisoned).toBe(true);
        const live = [];
        for (let i = 0; i < 32; i++) live.push(new Callback({ args: ["i32"], returns: "i32" }, (x) => x));
        a.expect(err(() => new Callback({ args: ["i32"], returns: "i32" }, (x) => x))).toBe("RangeError");
        const other = new Callback({ args: [], returns: "f64" }, () => 1.5);
        other.close();
        live[0].close();
        const again = new Callback({ args: ["i32"], returns: "i32" }, (x) => x);
        again.close();
        for (const c of live.slice(1)) c.close();
    });
    t.it("validates its spec", (a) => {
        const f = () => 0;
        a.expect(err(() => new Callback())).toBe("TypeError");
        a.expect(err(() => new Callback({ args: [], returns: "i32" }))).toBe("TypeError");
        a.expect(err(() => new Callback({ args: [], returns: "i32" }, 5))).toBe("TypeError");
        a.expect(err(() => new Callback({ args: [], returns: "i32", threadsafe: true }, f))).toBe("TypeError");
        a.expect(err(() => new Callback({ args: [], returns: "i32", onError: 5 }, f))).toBe("TypeError");
        a.expect(err(() => new Callback({ args: [], returns: "i32", nope: 1 }, f))).toBe("TypeError");
        a.expect(err(() => new Callback({ args: ["void"], returns: "i32" }, f))).toBe("TypeError");
        a.expect(err(() => new Callback({ args: new Array(7).fill("i32"), returns: "i32" }, f))).toBe("RangeError");
        a.expect(err(() => new Callback({ args: [new StructLayout([{ name: "a", type: "u8" }])], returns: "i32" }, f))).toBe("TypeError");
        a.expect(err(() => new Callback({ args: [], returns: "nope" }, f))).toBe("TypeError");
    });
});

// The unsafe functions need --ffi-allow-unsafe, so the enabled cases run in a throwaway child process.
function unsafeChild(body) {
    const dir = makeTempDir("ffiu_");
    try {
        const real = String(dir);
        writeFile(`${real}/child.js`, [`import * as ffi from "dyna:ffi";`, `const out = [];`,
            `const t = (n, f) => { try { out.push(n + ":" + f()); } catch (e) { out.push(n + ":" + e.constructor.name + "(" + e.message + ")"); } };`, body, `print(out.join("\\n"));`, ""].join("\n"));
        const r = sys.exec(String(sys.args()[0]), ["--ffi-allow-unsafe", `${real}/child.js`], { timeoutMs: 30000, stdin: "ignore" });
        return { code: r.code, out: String(r.stdout).trim().split("\n"), err: String(r.stderr).trim() };
    } finally { removeAll(dir); }
}

m.fn("unsafe", (t) => {
    t.it("refuses every unsafe function without the flag", (a) => {
        a.expect(err(() => unsafe.pointerFromAddress(1n))).toBe("Error");
        a.expect(err(() => unsafe.pointerOf(new Uint8Array(1)))).toBe("Error");
        a.expect(err(() => unsafe.bindFunction(Pointer.NULL, { args: [], returns: "void" }))).toBe("Error");
        let msg = "";
        try { unsafe.pointerFromAddress(1n); } catch (e) { msg = e.message; }
        a.expect(msg).toBe("dyna:ffi: requires --ffi-allow-unsafe");
        a.expect(err(() => Library.open(null, {}))).toBe("Error");
    });
    t.it("works under --ffi-allow-unsafe", (a) => {
        const r = unsafeChild(`
const b = ffi.alloc(8);
t("from", () => ffi.unsafe.pointerFromAddress(b.pointer.address).readU8());
t("badtype", () => ffi.unsafe.pointerFromAddress(5));
t("neg", () => ffi.unsafe.pointerFromAddress(-1n));
t("of", () => { const u = new Uint8Array([4, 5, 6]); const p = ffi.unsafe.pointerOf(u, 1); return p.readU8() + "," + p.byteLength; });
t("ofrange", () => ffi.unsafe.pointerOf(new Uint8Array(2), 3));
const libc = ffi.Library.open(null, { abs: { args: ["i32"], returns: "i32" } });
t("self", () => libc.symbols.abs(-3));
const abs = ffi.unsafe.bindFunction(libc.symbol("abs"), { args: ["i32"], returns: "i32" });
t("bind", () => abs(-9));
t("bindnull", () => ffi.unsafe.bindFunction(ffi.Pointer.NULL, { args: [], returns: "void" }));
const dcb = new ffi.Callback({ args: ["f64", "f64"], returns: "f64" }, (x, y) => x * y);
t("f64cb", () => ffi.unsafe.bindFunction(dcb.pointer, { args: ["f64", "f64"], returns: "f64" })(1.5, 4));
const fcb = new ffi.Callback({ args: ["f32", "i32"], returns: "f32" }, (x, n) => x + n);
t("f32cb", () => ffi.unsafe.bindFunction(fcb.pointer, { args: ["f32", "i32"], returns: "f32" })(0.5, 2));
const icb = new ffi.Callback({ args: ["i8", "u16", "i64", "bool"], returns: "u8" }, (a, b, c, d) => (d ? 1 : 0) + Number(c) + b + a);
t("intcb", () => ffi.unsafe.bindFunction(icb.pointer, { args: ["i8", "u16", "i64", "bool"], returns: "u8" })(-1, 2, 3n, true));
`);
        a.expect(r.err).toBe("");
        const o = Object.fromEntries(r.out.map((l) => [l.split(":")[0], l.slice(l.indexOf(":") + 1)]));
        a.expect(o.from).toBe("0");
        a.expect(o.badtype.startsWith("TypeError")).toBe(true);
        a.expect(o.neg.startsWith("RangeError")).toBe(true);
        a.expect(o.of).toBe("5,2");
        a.expect(o.ofrange.startsWith("RangeError")).toBe(true);
        a.expect(o.self).toBe("3");
        a.expect(o.bind).toBe("9");
        a.expect(o.bindnull.startsWith("TypeError")).toBe(true);
        a.expect(o.f64cb).toBe("6");
        a.expect(o.f32cb).toBe("2.5");
        a.expect(o.intcb).toBe("5");
    });
});

m.fn("edges and hostile callers", (t) => {
    t.it("handles every 64-bit and 32-bit boundary value", (a) => {
        const b = alloc(32);
        const p = b.pointer;
        for (const v of [0n, 1n, 2n ** 63n - 1n, 2n ** 64n - 1n]) { p.writeU64(v); a.expect(p.readU64()).toBe(v); }
        for (const v of [0n, -1n, 2n ** 63n - 1n, -(2n ** 63n)]) { p.writeI64(v); a.expect(p.readI64()).toBe(v); }
        a.expect(err(() => p.writeI64(-(2n ** 63n) - 1n))).toBe("RangeError");
        a.expect(err(() => p.writeU64(2n ** 64n))).toBe("RangeError");
        p.writeU64(2 ** 53 - 1);
        a.expect(p.readU64()).toBe(BigInt(2 ** 53 - 1));
        a.expect(err(() => p.writeU64(2 ** 53 + 2))).toBe("RangeError");
        for (const v of [-2147483648, 2147483647]) { p.writeI32(v); a.expect(p.readI32()).toBe(v); }
        for (const v of [0, 4294967295]) { p.writeU32(v); a.expect(p.readU32()).toBe(v); }
        a.expect(err(() => p.writeI32(2147483648))).toBe("RangeError");
        a.expect(err(() => p.writeU32(-1))).toBe("RangeError");
        a.expect(err(() => p.writeI16(32768))).toBe("RangeError");
        a.expect(err(() => p.writeU16(65536))).toBe("RangeError");
        a.expect(err(() => p.writeI8(-129))).toBe("RangeError");
        p.writeF64(-0);
        a.expect(Object.is(p.readF64(), -0)).toBe(true);
        p.writeF64(NaN);
        a.expect(Number.isNaN(p.readF64())).toBe(true);
        p.writeF32(16777217);
        a.expect(p.readF32()).toBe(16777216);
        b.close();
    });
    t.it("treats the last byte and the one past it exactly", (a) => {
        const b = alloc(8);
        const p = b.pointer;
        p.writeU8(7, 7);
        a.expect(p.readU8(7)).toBe(7);
        a.expect(err(() => p.readU8(8))).toBe("RangeError");
        a.expect(p.readU64(0)).toBe(0x0700000000000000n);
        a.expect(err(() => p.readU64(1))).toBe("RangeError");
        a.expect(p.offset(8).byteLength).toBe(0);
        a.expect(err(() => p.offset(8).readU8())).toBe("RangeError");
        a.expect(p.copyBytes(0, 8).length).toBe(0);
        a.expect(err(() => p.copyBytes(1, 8))).toBe("RangeError");
        const c = cstring("abc");
        a.expect(c.pointer.readCString(0, 4)).toBe("abc");
        a.expect(err(() => c.pointer.readCString(0, 3))).toBe("RangeError");
        a.expect(c.pointer.readCString(3)).toBe("");
        b.close(); c.close();
    });
    t.it("accepts six integer and eight float arguments and refuses one more", (a) => {
        const six = new Array(6).fill("i32");
        const eight = new Array(8).fill("f64");
        const open1 = (args) => open(LIBC, { abs: { args, returns: "i32" } });
        open1(six).close();
        open1(eight).close();
        open1([...six, ...eight]).close();
        a.expect(err(() => open1([...six, "i32"]))).toBe("RangeError");
        a.expect(err(() => open1([...eight, "f32"]))).toBe("RangeError");
        a.expect(err(() => open1([...six, ...eight, "i32"]))).toBe("RangeError");
    });
    t.it("passes strings, pointers and 64-bit values in the right slots", (a) => {
        const L = open(LIBC, { strncmp: { args: ["cstring", "cstring", "usize"], returns: "i32" }, memcmp: { args: ["ptr", "ptr", "usize"], returns: "i32" },
            strtoull: { args: ["cstring", "ptr", "i32"], returns: "u64" }, strtoll: { args: ["cstring", "ptr", "i32"], returns: "i64" } });
        a.expect(L.symbols.strncmp("abcd", "abcf", 3)).toBe(0);
        a.expect(L.symbols.strncmp("abcd", "abcf", 4) < 0).toBe(true);
        a.expect(L.symbols.strtoull("18446744073709551615", null, 10)).toBe(18446744073709551615n);
        a.expect(L.symbols.strtoll("-9223372036854775808", null, 10)).toBe(-9223372036854775808n);
        a.expect(L.symbols.strtoll("ff", null, 16)).toBe(255n);
        const x = alloc(4), y = alloc(4);
        a.expect(L.symbols.memcmp(x, y, 4)).toBe(0);
        y.bytes[3] = 9;
        a.expect(L.symbols.memcmp(x, y, 4) < 0).toBe(true);
        x.close(); y.close();
        L.close();
    });
    t.it("hands a callback exactly the values C passed, and survives odd returns", (a) => {
        const L = open(LIBC, { qsort: { args: ["mutptr", "usize", "usize", "ptr"], returns: "void" } });
        const seen = [];
        const cmp = new Callback({ args: ["ptr", "ptr"], returns: "i32" }, (x, y) => { seen.push(typeof x.address); return Number(x.readU8() - y.readU8()); });
        const b = alloc(4);
        b.bytes.set([3, 1, 2, 0]);
        L.symbols.qsort(b, 4, 1, cmp.pointer);
        a.expect(Array.from(b.bytes)).toEqual([0, 1, 2, 3]);
        a.expect(seen.every((s) => s === "bigint")).toBe(true);
        for (const ret of [undefined, null, "x", 1.5, 2 ** 40, {}, -1n]) {
            const odd = new Callback({ args: ["ptr", "ptr"], returns: "i32" }, () => ret);
            b.bytes.set([3, 1, 2, 0]);
            L.symbols.qsort(b, 4, 1, odd.pointer);
            a.expect(b.bytes.length).toBe(4);
            odd.close();
        }
        const nested = new Callback({ args: ["ptr", "ptr"], returns: "i32" }, (x, y) => { L.symbols.qsort(b, 0, 1, cmp.pointer); return 0; });
        L.symbols.qsort(b, 4, 1, nested.pointer);
        b.close(); cmp.close(); nested.close();
        L.close();
    });
    t.it("keeps memory alive for a pointer after its OwnedBuffer object is collected, until close", (a) => {
        let keep;
        { const b = alloc(16); b.pointer.writeU32(0xabcd1234); keep = b.pointer; }
        for (let i = 0; i < 200; i++) alloc(1024).close();
        a.expect(keep.poisoned).toBe(false);
        a.expect(keep.readU32()).toBe(0xabcd1234);
        const owned = alloc(8);
        const view = owned.bytes;
        const ptr = owned.pointer;
        owned.close();
        a.expect(ptr.poisoned).toBe(true);
        a.expect(view.length).toBe(0);
        a.expect(err(() => ptr.readU8())).toBe("TypeError");
    });
    t.it("refuses hostile objects where a pointer, number or string is needed", (a) => {
        const L = open(LIBC, { abs: { args: ["i32"], returns: "i32" }, strlen: { args: ["cstring"], returns: "usize" }, memset: { args: ["mutptr", "i32", "usize"], returns: "ptr" } });
        a.expect(err(() => L.symbols.abs({ valueOf() { return 5; } }))).toBe("TypeError");
        a.expect(err(() => L.symbols.abs(new Proxy({}, {})))).toBe("TypeError");
        a.expect(err(() => L.symbols.strlen({ toString() { return "x"; } }))).toBe("TypeError");
        a.expect(err(() => L.symbols.strlen(new Proxy(new Uint8Array(4), { get() { throw new Error("trap"); } })))).not.toBe("no throw");
        a.expect(err(() => L.symbols.memset({ address: 1n }, 0, 1))).toBe("TypeError");
        a.expect(err(() => L.symbols.memset(Pointer.NULL, 0, 0))).toBe("no throw");
        a.expect(err(() => Pointer.NULL.readU8())).toBe("TypeError");
        a.expect(err(() => new Uint8Array(0).buffer.transfer && L.symbols.memset(new Uint8Array(0), 0, 0))).toBe("no throw");
        L.close();
    });
    t.it("sizes an arena to its cap exactly", (a) => {
        const ar = new FFIArena({ initialBytes: 1024, maxBytes: 2048 });
        ar.alloc(1024, { align: 1 });
        ar.alloc(1024, { align: 1 });
        a.expect(ar.capacityBytes).toBe(2048);
        a.expect(err(() => ar.alloc(1, { align: 1 }))).toBe("RangeError");
        ar.reset();
        ar.alloc(1024, { align: 1 });
        ar.alloc(1024, { align: 1 });
        a.expect(err(() => ar.alloc(1, { align: 1 }))).toBe("RangeError");
        ar.close();
    });
    t.it("lays out unions and packed structs at the byte", (a) => {
        const u = new UnionLayout([{ name: "a", type: "u8", length: 3 }, { name: "b", type: "u32" }]);
        a.expect([u.size, u.align]).toEqual([4, 4]);
        const s = new StructLayout([{ name: "x", type: "u8" }, { name: "y", type: "u64" }]);
        a.expect([s.size, s.offsetOf("y")]).toEqual([16, 8]);
        const p = new StructLayout([{ name: "x", type: "u8" }, { name: "y", type: "u64" }], { packed: true });
        a.expect([p.size, p.offsetOf("y")]).toEqual([9, 1]);
        const tail = new StructLayout([{ name: "d", type: "f64" }, { name: "c", type: "u8" }]);
        a.expect(tail.size).toBe(16);
        const nested = new StructLayout([{ name: "in", type: tail, length: 2 }]);
        a.expect(nested.size).toBe(32);
    });
});

m.fn("call argument ranges", (t) => {
    t.it("checks every integer width at its own edge when it is a call argument", (a) => {
        const sp = (ty) => open(LIBC, { labs: { args: [ty], returns: "i64" } });
        const edge = { i8: [-128, 127], u8: [0, 255], i16: [-32768, 32767], u16: [0, 65535], i32: [-2147483648, 2147483647], u32: [0, 4294967295] };
        for (const [ty, [lo, hi]] of Object.entries(edge)) {
            const L = sp(ty);
            const f = L.symbols.labs;
            a.expect(err(() => f(lo))).toBe("no throw");
            a.expect(err(() => f(hi))).toBe("no throw");
            a.expect(err(() => f(lo - 1))).toBe("RangeError");
            a.expect(err(() => f(hi + 1))).toBe("RangeError");
            a.expect(err(() => f(0.5))).toBe("RangeError");
            a.expect(err(() => f("1"))).toBe("TypeError");
            L.close();
        }
        const L = sp("bool");
        a.expect(err(() => L.symbols.labs(1))).toBe("TypeError");
        a.expect(err(() => L.symbols.labs(true))).toBe("no throw");
        L.close();
        const wide = sp("i64");
        a.expect(wide.symbols.labs(-(2n ** 63n) + 1n)).toBe(2n ** 63n - 1n);
        a.expect(err(() => wide.symbols.labs(2n ** 63n))).toBe("RangeError");
        a.expect(err(() => wide.symbols.labs(2 ** 53))).toBe("RangeError");
        wide.close();
    });
});

m.fn("library lifetime", (t) => {
    t.it("poisons a symbol pointer when its library closes, so it cannot be called afterwards", (a) => {
        const L = open(LIBC, { abs: { args: ["i32"], returns: "i32" } });
        const sym = L.symbol("free");
        a.expect(sym.poisoned).toBe(false);
        L.close();
        a.expect(sym.poisoned).toBe(true);
        const b = alloc(8);
        const o = new OwnedPointer(b.pointer, sym);
        a.expect(err(() => o.close())).toBe("TypeError");
        b.close();
    });
});

m.run();
