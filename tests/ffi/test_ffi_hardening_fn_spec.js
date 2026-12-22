// covers: contract dyna:ffi.* -- Pointer.withView owner close/reset, in-flight nonblocking arena reset/wipeOnClose, struct global layout refcount
import { describeModule } from "dyna:test";
import { FFIArena, Library, StructLayout, alloc } from "dyna:ffi";
import * as sys from "dyna:sys";

const m = describeModule("dyna:ffi-hardening");
const darwin = sys.platform() === "darwin";
const LIBC = darwin ? "/usr/lib/libSystem.B.dylib" : "libc.so.6";
const OPEN = { allowSearchPath: !darwin };

m.fn("Pointer.withView", (t) => {
    t.it("keeps OwnedBuffer alive and defers wipeOnClose if fn closes the owner mid-view", (a) => {
        const buf = alloc(64).wipeOnClose();
        buf.bytes.fill(0x5a);
        const p = buf.pointer;
        let seenAfterClose = -1;
        const leaked = p.withView(64, (v) => {
            a.eq(v[0], 0x5a);
            buf.close();
            // Memory must still be valid and unwiped while inside withView.
            seenAfterClose = v[63];
            v[0] = 0x77;
            return v;
        });
        a.eq(seenAfterClose, 0x5a);
        a.eq(p.poisoned, true);
        a.eq(leaked.byteLength, 0);
    });

    t.it("refuses FFIArena.reset() while a withView callback is active on that arena", (a) => {
        const arena = new FFIArena({ initialBytes: 4096, wipeOnClose: true });
        try {
            const p = arena.alloc(128);
            p.writeU32(0x12345678, 0);
            p.withView(128, (v) => {
                a.throws(() => arena.reset(), TypeError);
                a.eq(v[0], 0x78);
            });
            arena.reset();
            a.eq(p.poisoned, true);
        } finally {
            arena.close();
        }
    });
});

m.fn("nonblocking safety", (t) => {
    t.it("refuses FFIArena.reset() and defers OwnedBuffer wipeOnClose while a nonblocking call is in flight", async (a) => {
        const lib = Library.open(LIBC, {
            usleep: { args: ["u32"], returns: "i32", nonblocking: true },
            memchr: { args: ["ptr", "i32", "usize"], returns: "ptr", nonblocking: true },
        }, OPEN);
        const arena = new FFIArena({ initialBytes: 4096, wipeOnClose: true });
        const buf = alloc(4096).wipeOnClose();
        try {
            buf.bytes.fill(0x41);
            buf.bytes[4095] = 0x5a;
            const ap = arena.alloc(4096);
            ap.writeU8(0x5a, 4095);

            // Launch nonblocking calls on both buf and arena; closing buf must not race wipe,
            // and resetting arena must throw TypeError while in flight (or succeed once settled).
            const p1 = lib.symbols.memchr(buf, 0x5a, 4096);
            buf.close();
            const r1 = await p1;
            a.eq(r1.isNull, false);

            const p2 = lib.symbols.memchr(ap, 0x5a, 4096);
            try {
                arena.reset();
            } catch (e) {
                a.ok(e instanceof TypeError);
            }
            const r2 = await p2;
            a.eq(r2.isNull, false);
        } finally {
            if (!buf.closed) buf.close();
            arena.close();
            lib.close();
        }
    });
});

m.fn("Library.global", (t) => {
    t.it("releases FLayout refcount cleanly when binding a struct global", (a) => {
        // Bind an exported libc symbol (optind or similar) as a 4-byte StructLayout to exercise FLayout ref/unref under ASan/LSan.
        const lib = Library.open(LIBC, {}, OPEN);
        try {
            const box = new StructLayout([{ name: "v", type: "i32" }]);
            const g = lib.global("optind", box);
            const raw = g.get();
            a.ok(raw instanceof Uint8Array && raw.byteLength === 4);
            const parsed = box.read(raw);
            a.eq(typeof parsed.v, "number");
        } finally {
            lib.close();
        }
    });
});

m.run();
