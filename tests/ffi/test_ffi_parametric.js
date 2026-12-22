// covers: contract dyna:ffi.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as FFI from "dyna:ffi";
import * as Sys from "dyna:sys";

const t = suite("ffi-parametric");
const tr = createTracker("ffi");

t.test("SUFFIX, sizeof, alignof, Pointer read/write all types, OwnedBuffer, OwnedPointer, FFIArena, copy", async (a) => {
    a.ok(FFI.SUFFIX === ".dylib" || FFI.SUFFIX === ".so");
    a.eq(FFI.Pointer.NULL.isNull, true);
    a.eq(FFI.Pointer.NULL.address, 0n);
    a.eq(FFI.Pointer.NULL.equals(FFI.Pointer.NULL), true);
    a.throws(() => FFI.Pointer.NULL.readU8(), TypeError);

    for (const [tp, sz] of [["i8", 1], ["u8", 1], ["i16", 2], ["u16", 2], ["i32", 4], ["u32", 4], ["i64", 8], ["u64", 8], ["f32", 4], ["f64", 8]]) {
        a.eq(FFI.sizeof(tp), sz);
        a.ok(FFI.alignof(tp) >= 1 && FFI.alignof(tp) <= sz);
        tr.hit("edge", `sizeof.${tp}`);
    }
    a.ok(FFI.sizeof("ptr") === 8 && FFI.alignof("ptr") === 8);

    const ob = FFI.alloc(64, { zero: true, align: 16, wipeOnClose: true });
    a.eq(ob.byteLength, 64);
    a.eq(ob.closed, false);
    a.eq(ob.pointer.isNull, false);
    a.eq(ob.pointer.byteLength, 64);
    a.eq(ob.pointer.poisoned, false);
    a.eq(ob.wipeOnClose(), ob);

    const p = ob.pointer;
    p.writeI8(-120, 0); a.eq(p.readI8(0), -120);
    p.writeU8(240, 1); a.eq(p.readU8(1), 240);
    p.writeI16(-30000, 2); a.eq(p.readI16(2), -30000);
    p.writeU16(60000, 4); a.eq(p.readU16(4), 60000);
    p.writeI32(-1000000, 8); a.eq(p.readI32(8), -1000000);
    p.writeU32(3000000000, 12); a.eq(p.readU32(12), 3000000000);
    p.writeI64(-9007199254740993n, 16); a.eq(p.readI64(16), -9007199254740993n);
    p.writeU64(18000000000000000000n, 24); a.eq(p.readU64(24), 18000000000000000000n);
    p.writeF32(1.5, 32); a.eq(p.readF32(32), 1.5);
    p.writeF64(Math.PI, 40); a.eq(p.readF64(40), Math.PI);
    p.writePtr(FFI.Pointer.NULL, 48); a.eq(p.readPtr(48).isNull, true);

    const shifted = p.offset(8);
    a.eq(shifted.readI32(0), -1000000);
    a.eq(shifted.byteLength, 56);
    a.throws(() => p.offset(65), RangeError);
    a.throws(() => p.readU8(64), RangeError);

    const copied = p.copyBytes(4, 8);
    a.eq(copied.length, 4);
    const dst = new Uint8Array(8);
    a.eq(p.copyInto(dst, 8), 8);
    const seenLen = p.withView(8, (view) => view.length, 0);
    a.eq(seenLen, 8);
    a.eq(typeof p.toString(), "string");

    const cs = FFI.cstring("hello ffi", { wipeOnClose: true });
    a.eq(cs.pointer.readCString(), "hello ffi");
    const dst2 = FFI.alloc(16);
    FFI.copy(dst2, cs, 10);
    a.eq(dst2.pointer.readCString(), "hello ffi");
    cs.close();
    dst2.close();

    let destroyed = false;
    const op = new FFI.OwnedPointer(p, () => { destroyed = true; });
    a.eq(op.closed, false);
    const released = op.release();
    a.eq(released.equals(p), true);
    op.close();
    a.eq(destroyed, false, "release prevents destructor");

    const op2 = new FFI.OwnedPointer(p, () => { destroyed = true; });
    await op2[Symbol.asyncDispose]();
    a.eq(destroyed, true);
    a.eq(op2.closed, true);

    ob.close();
    a.eq(ob.closed, true);
    a.eq(p.poisoned, true);
    a.throws(() => p.readU8(0), TypeError);
    tr.hitN("roundtrip", 26, "Pointer/OwnedBuffer");

    const arena = new FFI.FFIArena({ initialBytes: 4096, maxBytes: 65536, wipeOnClose: true });
    const ap1 = arena.alloc(32, { zero: true, align: 8 });
    const ap2 = arena.cstring("arena-text");
    const ap3 = arena.copy(new Uint8Array([10, 20, 30, 40]));
    a.eq(ap2.readCString(), "arena-text");
    a.eq(ap3.readU8(2), 30);
    a.ok(arena.usedBytes > 0 && arena.capacityBytes >= 4096);
    arena.reset();
    a.eq(ap1.poisoned, true);
    a.throws(() => ap1.readU8(0), TypeError);
    arena.close();
    a.eq(arena.closed, true);
    tr.hitN("edge", 8, "FFIArena");
});

t.test("StructLayout, UnionLayout, Callback, Library.open (libc), lastErrno, and unsafe gate", async (a) => {
    const inner = new FFI.StructLayout([{ name: "x", type: "i32" }, { name: "y", type: "i32" }]);
    const st = new FFI.StructLayout([
        { name: "tag", type: "u8" },
        { name: "val", type: "i64" },
        { name: "flt", type: "f64" },
        { name: "arr", type: "u8", length: 4 },
        { name: "pt", type: inner },
    ]);
    a.ok(st.size >= 25 && st.align >= 8);
    a.eq(st.offsetOf("tag"), 0);
    a.ok(st.offsetOf("val") % 8 === 0);
    a.eq(st.fields.length, 5);

    const packed = new FFI.StructLayout([{ name: "a", type: "u8" }, { name: "b", type: "u32" }], { packed: true });
    a.eq(packed.size, 5);
    a.eq(packed.offsetOf("b"), 1);

    const sbuf = st.alloc(2);
    st.write(sbuf, { tag: 7, val: 1234567890123n, flt: 2.5, arr: new Uint8Array([1, 2, 3, 4]) });
    const sread = st.read(sbuf);
    a.eq(sread.tag, 7);
    a.eq(sread.val, 1234567890123n);
    a.eq(sread.flt, 2.5);
    a.deep(Array.from(sread.arr), [1, 2, 3, 4]);
    a.throws(() => st.write(sbuf, { noSuchField: 1 }), TypeError);
    sbuf.close();

    const uni = new FFI.UnionLayout([{ name: "u32", type: "u32" }, { name: "f32", type: "f32" }, { name: "bytes", type: "u8", length: 4 }]);
    a.eq(uni.size, 4);
    a.eq(uni.align, 4);
    const ubuf = uni.alloc();
    uni.writeField(ubuf, "u32", 0x3f800000);
    a.eq(uni.readField(ubuf, "f32"), 1.0);
    ubuf.close();
    tr.hitN("roundtrip", 12, "Struct/UnionLayout");

    const libcName = Sys.platform() === "darwin" ? "/usr/lib/libSystem.B.dylib" : "libc.so.6";
    const lib = FFI.Library.open(libcName, {
        strlen: { args: ["cstring"], returns: "usize" },
        strnlen: { args: ["cstring", "usize"], returns: "usize", nonblocking: true },
        abs: { args: ["i32"], returns: "i32" },
        memcmp: { args: ["ptr", "ptr", "usize"], returns: "i32" },
        qsort: { args: ["mutptr", "usize", "usize", "ptr"], returns: "void" },
        close: { args: ["i32"], returns: "i32", errno: true },
    }, { allowSearchPath: Sys.platform() !== "darwin" });

    a.eq(lib.closed, false);
    a.ok(lib.symbol("strlen") !== null);
    a.eq(lib.symbol("definitely_nonexistent_c_symbol_xyz"), null);
    a.eq(lib.symbols.strlen("hello"), 5n);
    a.eq(await lib.symbols.strnlen("hello world", 5n), 5n);
    a.eq(lib.symbols.abs(-42), 42);
    a.eq(lib.symbols.memcmp(new Uint8Array([1, 2, 3]), new Uint8Array([1, 2, 3]), 3n), 0);

    a.eq(lib.symbols.close(-999), -1);
    a.ok(FFI.lastErrno() > 0);

    const cb = new FFI.Callback({ args: ["ptr", "ptr"], returns: "i32" }, (pa, pb) => {
        const va = pa.readI32(0), vb = pb.readI32(0);
        return va < vb ? -1 : va > vb ? 1 : 0;
    });
    const nums = new Int32Array([50, 10, 40, 20, 30]);
    lib.symbols.qsort(nums, 5n, 4n, cb.pointer);
    a.deep(Array.from(nums), [10, 20, 30, 40, 50]);
    cb.close();
    a.eq(cb.closed, true);

    a.throws(() => FFI.unsafe.pointerFromAddress(0n), Error);
    a.throws(() => FFI.unsafe.pointerOf(new Uint8Array(4)), Error);

    const rng = makeRng(4301);
    const iters = sanScale(220, 80);
    const workBuf = FFI.alloc(64);
    for (let i = 0; i < iters; i++) {
        const v32 = rng.range(-1000000, 1000000);
        const vf = Math.fround((rng.float() - 0.5) * 1000);
        workBuf.pointer.writeI32(v32, 0);
        workBuf.pointer.writeF32(vf, 4);
        a.eq(workBuf.pointer.readI32(0), v32);
        a.eq(workBuf.pointer.readF32(4), vf);
        a.eq(lib.symbols.abs(v32), Math.abs(v32));
        tr.hitN("random", 2, "ffi.readWriteCall");
    }
    workBuf.close();
    lib.close();
    a.eq(lib.closed, true);
    tr.hitN("roundtrip", 10, "Library/Callback");

    const unsafeRes = Sys.exec(Sys.args()[0], ["--ffi-allow-unsafe", "-m", "-e", 'import * as F from "dyna:ffi"; const u = new Uint8Array([9,8,7,6]); const p = F.unsafe.pointerOf(u); const p2 = F.unsafe.pointerFromAddress(p.address); console.log(p.readU8(0), p2.address === p.address);']);
    a.eq(unsafeRes.code, 0);
    a.eq(unsafeRes.stdout.trim(), "9 true");
    tr.hit("edge", "ffi.unsafe");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
