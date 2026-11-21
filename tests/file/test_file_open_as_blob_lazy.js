// flags: --test-hooks
// covers: dyna:file.openAsBlob
// file.openAsBlob returns a File backed by the file itself: nothing is read or mapped at open time, every read (slice bytes, text(),
// arrayBuffer(), stream() chunks, FileReader) preads just the bytes it needs from the path resolved at open time. Streaming a large
// file therefore keeps peak RSS near one 64 KiB chunk instead of the file size (the old mmap made every streamed page resident: a
// 46 MB file peaked at 51 MB). The File API snapshot rule holds: when the file's identity, size or mtime differ from the snapshot
// taken at open, reads fail with a NotReadableError DOMException (stream() errors, text() rejects, FileReader fires error) instead of
// returning the new bytes (or, with the old mmap, SIGBUS on truncation).
import { suite } from "../lib/kit.js";
import { memoryUsage } from "dyna:sys";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { Exec } from "dyna:sys";
import * as posix from "dyna:posix";
import { removeQuiet, readDirNames } from "../lib/sysio.js";

const t = suite("open_as_blob_lazy");
const dir = sys.getEnv("TMPDIR") || ".";
let seq = 0;
const byteAt = (i, seed) => (i * 31 + (i >>> 16) * 101 + seed) & 255;
function makeFile(n, seed) {
    const path = `${dir}/oab_${sys.pid()}_${seq++}.bin`;
    const f = new file.FileWriter(path);
    const chunk = new Uint8Array(1 << 20);
    for (let off = 0; off < n; off += chunk.length) {
        const m = Math.min(chunk.length, n - off);
        const hi = ((off >>> 16) * 101 + seed) & 255;
        for (let i = 0; i < m; i++) chunk[i] = (off + i) * 31 + hi + (((off + i) >>> 16) - (off >>> 16)) * 101 & 255;
        f.write(chunk.subarray(0, m));
    }
    f.close();
    return path;
}

t.test("streaming a 48 MiB file through one BYOB buffer keeps peak RSS flat (allocator-independent: no per-chunk buffers for a sanitizer to quarantine)", async (a) => {
    const N = 48 << 20, path = makeFile(N, 3);
    try {
        gc();
        const before = memoryUsage().peakRss;
        const b = file.openAsBlob(path);
        const r = b.stream().getReader({ mode: "byob" });
        let total = 0, bad = 0, view = new Uint8Array(1 << 16);
        for (;;) {
            const { value, done } = await r.read(view);
            if (done) break;
            if (value[0] !== byteAt(total, 3)) bad++;
            total += value.length;
            view = new Uint8Array(value.buffer);
        }
        const grew = memoryUsage().peakRss - before;
        a.eq(total, N);
        a.eq(bad, 0);
        a.ok(grew < (16 << 20), `peak RSS grew ${(grew / 1048576).toFixed(1)} MB while streaming 48 MB`);
    } finally {
        removeQuiet(path);
    }
});

t.test("default-reader stream chunks carry the right bytes", async (a) => {
    const path = makeFile(1 << 20, 4);
    try {
        const r = file.openAsBlob(path).stream().getReader();
        let total = 0, bad = 0, chunks = 0;
        for (;;) {
            const { value, done } = await r.read();
            if (done) break;
            for (let i = 0; i < value.length; i += 4093) if (value[i] !== byteAt(total + i, 4)) bad++;
            total += value.length;
            chunks++;
        }
        a.eq([total, bad, chunks].join(","), [1 << 20, 0, 16].join(","));
    } finally {
        removeQuiet(path);
    }
});

t.test("slices, text, arrayBuffer, bytes and BYOB read the right bytes", async (a) => {
    const path = makeFile(300000, 7);
    try {
        const b = file.openAsBlob(path, { type: "text/plain" });
        const s = await b.slice(123456, 123466).bytes();
        a.eq(Array.from(s).join(","), Array.from({ length: 10 }, (_, i) => byteAt(123456 + i, 7)).join(","));
        a.eq((await b.arrayBuffer()).byteLength, 300000);
        a.eq((await b.text()).length > 0, true);
        const mixed = new Blob(["ab", b.slice(5, 9), "cd"]);
        a.eq(Array.from(await mixed.bytes()).join(","), [97, 98, byteAt(5, 7), byteAt(6, 7), byteAt(7, 7), byteAt(8, 7), 99, 100].join(","));
        const rd = b.slice(1000, 1100).stream().getReader({ mode: "byob" });
        const { value } = await rd.read(new Uint8Array(64));
        a.eq(value[0], byteAt(1000, 7));
    } finally {
        removeQuiet(path);
    }
});

t.test("a file modified after openAsBlob fails reads with NotReadableError", async (a) => {
    const path = makeFile(200000, 1);
    const b = file.openAsBlob(path);
    { const fd = posix.open(path, posix.O_WRONLY | posix.O_APPEND); posix.write(fd, new Uint8Array(10)); posix.close(fd); }
    try {
        let e1 = null;
        await b.text().catch((e) => { e1 = e; });
        a.ok(e1 instanceof DOMException && e1.name === "NotReadableError", `text(): ${e1}`);
        let e2 = null;
        await b.stream().getReader().read().catch((e) => { e2 = e; });
        a.ok(e2 instanceof DOMException && e2.name === "NotReadableError", `stream(): ${e2}`);
        const fr = new FileReader();
        const ev = await new Promise((res) => { fr.onerror = () => res("error"); fr.onload = () => res("load"); fr.readAsArrayBuffer(b); });
        a.eq(ev, "error");
        a.eq(fr.error.name, "NotReadableError");
    } finally {
        removeQuiet(path);
    }
});

t.test("a file replaced (new inode, same size) after openAsBlob fails reads", async (a) => {
    const path = makeFile(5000, 2);
    const b = file.openAsBlob(path);
    removeQuiet(path);
    const p2 = makeFile(5000, 2);
    file.rename(p2, path);
    try {
        let e = null;
        await b.bytes().catch((x) => { e = x; });
        a.ok(e && e.name === "NotReadableError", `bytes(): ${e}`);
    } finally {
        removeQuiet(path);
    }
});

t.test("the path is resolved at open: a later chdir does not change what is read", async (a) => {
    const path = makeFile(1000, 5);
    const cwd = sys.cwd();
    const base = path.slice(path.lastIndexOf("/") + 1), d = path.slice(0, path.lastIndexOf("/"));
    sys.chDir(d);
    let b;
    try {
        b = file.openAsBlob(base);
    } finally {
        sys.chDir(cwd);
    }
    try {
        sys.chDir("/");
        const v = await b.slice(10, 11).bytes();
        a.eq(v[0], byteAt(10, 5));
    } finally {
        sys.chDir(cwd);
        removeQuiet(path);
    }
});

t.test("small reads use a per-thread 64 KiB block cache: boundary straddles read the right bytes, and a modification still fails the next read", async (a) => {
    const path = makeFile(200000, 9);
    try {
        const b = file.openAsBlob(path);
        let bad = 0;
        for (const off of [0, 65530, 65535, 65536, 131070, 131072 - 3, 199990]) {
            const v = await b.slice(off, off + 10).bytes();
            for (let i = 0; i < v.length; i++) if (v[i] !== byteAt(off + i, 9)) bad++;
        }
        for (let i = 0; i < 2000; i++) {
            const off = (i * 997) % 199000;
            const v = await b.slice(off, off + 64).bytes();
            if (v[0] !== byteAt(off, 9) || v[63] !== byteAt(off + 63, 9)) bad++;
        }
        a.eq(bad, 0);
        const g = posix.open(path, posix.O_RDWR);
        posix.write(g, new Uint8Array([1, 2, 3]), 0, 3, 100);
        posix.close(g);
        const t5 = new Date(Date.now() + 5000), z = (v) => String(v).padStart(2, "0");
        Exec("/usr/bin/touch", ["-m", "-t", t5.getFullYear() + z(t5.getMonth() + 1) + z(t5.getDate()) + z(t5.getHours()) + z(t5.getMinutes()) + "." + z(t5.getSeconds()), path]);
        let e = null;
        await b.slice(10, 20).bytes().catch((x) => { e = x; });
        a.ok(e && e.name === "NotReadableError", `cached block after modification: ${e}`);
    } finally {
        removeQuiet(path);
    }
});

t.test("the shared small-read block is keyed by file: interleaved small reads of two files at the same offsets return each file's own bytes", async (a) => {
    const p1 = makeFile(150000, 3), p2 = makeFile(150000, 4);
    try {
        const b1 = file.openAsBlob(p1), b2 = file.openAsBlob(p2);
        let bad = 0;
        for (let i = 0; i < 400; i++) {
            const off = (i * 613) % 149000, b = i & 1 ? b2 : b1, seed = i & 1 ? 4 : 3;
            const v = await b.slice(off, off + 32).bytes();
            if (v[0] !== byteAt(off, seed) || v[31] !== byteAt(off + 31, seed)) bad++;
        }
        a.eq(bad, 0);
    } finally {
        removeQuiet(p1);
        removeQuiet(p2);
    }
});

t.test("more read blobs than the cached-fd cap still read correctly and release their fds", async (a) => {
    const fds = () => readDirNames("/dev/fd").length;
    const path = makeFile(70000, 6);
    gc();
    const f0 = fds();
    try {
        let blobs = [];
        for (let i = 0; i < 150; i++) blobs.push(file.openAsBlob(path));
        let bad = 0;
        for (let i = 0; i < blobs.length; i++) {
            const v = await blobs[i].slice(i * 7, i * 7 + 3).bytes();
            if (v[0] !== byteAt(i * 7, 6)) bad++;
        }
        a.eq(bad, 0);
        a.ok(fds() - f0 <= 64, `cached fds are capped: ${fds() - f0}`);
        blobs = null;
        gc();
        a.eq(fds(), f0, "every cached fd closes when its blob store is freed");
        const again = file.openAsBlob(path);
        a.eq((await again.slice(5, 6).bytes())[0], byteAt(5, 6));
        a.eq(fds() - f0, 1, "after the cap was exceeded and released, a new File caches its fd again");
    } finally {
        removeQuiet(path);
    }
});

t.test("the path is resolved from the open file: relative paths survive chdir, a symlink keeps its target", async (a) => {
    const sub = `${dir}/oab_dir_${sys.pid()}`;
    file.makeDir(sub);
    const p1 = makeFile(5000, 3), p2 = makeFile(5000, 9);
    const want1 = new Uint8Array(await file.openAsBlob(p1).arrayBuffer());
    const want2 = new Uint8Array(await file.openAsBlob(p2).arrayBuffer());
    const link = `${sub}/ln.bin`;
    file.symlink(p1, link);
    const cwd = sys.cwd();
    try {
        sys.chDir(sub);
        const rel = file.openAsBlob("ln.bin");
        sys.chDir("/");
        a.eq(rel.size, 5000);
        const got = new Uint8Array(await rel.arrayBuffer());
        a.eq(got.length === want1.length && got.every((v, i) => v === want1[i]), true);
        const viaLink = file.openAsBlob(link);
        removeQuiet(link);
        file.symlink(p2, link);
        const again = new Uint8Array(await viaLink.arrayBuffer());
        a.eq(again.every((v, i) => v === want1[i]), true);
        a.eq(want1.some((v, i) => v !== want2[i]), true);
    } finally {
        sys.chDir(cwd);
        removeQuiet(link);
        removeQuiet(sub);
        removeQuiet(p1);
        removeQuiet(p2);
    }
});

await t.run();
