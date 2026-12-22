// covers: c:src/builtins/builtin-typed-array.c
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_immutable_writers");

import { tempDir } from "dyna:file";
import * as file from "dyna:file";
import { removeQuiet } from "../lib/sysio.js";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";

// Natives that write into a caller's buffer must refuse one backed by an immutable ArrayBuffer
// (JS_CheckWritableBuffer). The dyna:* writers are swept by sigfuzz; these globals are not.
let pass = 0, fail = 0;
function ok(c, m) { if (c) pass++; else { fail++; print("FAIL: " + m); } }
function frozen(n) {
    const src = new Uint8Array(n);
    for (let i = 0; i < n; i++) src[i] = (i * 37 + 11) & 255;
    return src.buffer.transferToImmutable();
}
function sum(ab) { let h = 0; for (const b of new Uint8Array(ab)) h = (h * 31 + b) >>> 0; return h; }
function refuses(label, ab, fn) {
    const before = sum(ab);
    let err = null;
    try { fn(); } catch (e) { err = e; }
    ok(err instanceof TypeError && /immutable ArrayBuffer/.test(err.message), label + " refuses (got " + err + ")");
    ok(sum(ab) === before, label + " left the bytes unchanged");
}

__kitS.section("control: encodeInto into a mutable buffer writes", () => {
    const ab = frozen(16);
    refuses("TextEncoder.encodeInto", ab, () => new TextEncoder().encodeInto("hello", new Uint8Array(ab)));
    const r = new TextEncoder().encodeInto("hi", new Uint8Array(4));
    ok(r.written === 2, "control: encodeInto into a mutable buffer writes");
});
__kitS.section("posix.read", () => {
    const path = String(tempDir()).replace(/\/+$/, "") + "/.imm_writers_" + sys.pid() + ".tmp";
    file.writeFile(path, "0123456789abcdef");
    const ab = frozen(16);
    const fd = posix.open(path, posix.O_RDONLY);
    refuses("posix.read", ab, () => posix.read(fd, ab, 0, 16));
    ok(posix.read(fd, new ArrayBuffer(8), 0, 8) === 8, "control: posix.read into a mutable buffer reads");
    posix.close(fd);
    removeQuiet(path);
});
__kitS.end();

print("test_immutable_writers: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error("test_immutable_writers: " + fail + " failures");
