// covers: contract dyna:file.* -- function-level spec for Path, File, sync/async FS, globs, and Watcher
import {
    Path,
    File,
    FileReader,
    FileWriter,
    FileLock,
    Watcher,
    Glob,
    openAsBlob,
    lines,
    readFile,
    readBytes,
    writeFile,
    stat,
    lstat,
    exists,
    readDir,
    makeDir,
    remove,
    removeAll,
    rename,
    copyFile,
    move,
    sniffType,
    symlink,
    readLink,
    realPath,
    chmod,
    glob,
    tempDir,
    makeTempDir,
    makeTempFile,
    dataDir,
    configDir,
    cacheDir,
    dataDirSite,
    configDirSite,
    cacheDirSite,
    async as fsAsync,
} from "dyna:file";
import { describeModule, gen, TestRng, verify } from "dyna:test";

const m = describeModule("dyna:file");
const enc = new TextEncoder();
const dec = new TextDecoder();

let rootDir = null;
let seq = 0;

function subDir(tag) {
    const p = rootDir.join(`${tag}_${++seq}`);
    makeDir(p, { recursive: true });
    return p;
}

function subFile(tag) {
    return rootDir.join(`${tag}_${++seq}.bin`);
}

function bytesEqual(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) {
        if (a[i] !== b[i]) return false;
    }
    return true;
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-file-fn-spec-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

// ============================================================================
// Path class
// ============================================================================
m.cls("Path", (c) => {
    c.fn("constructor", (t) => {
        t.it("joins segments, exposes static props/factories, and rejects NUL or non-PathLike", (a) => {
            a.expect(Path.sep).toBe("/");
            a.expect(Path.delimiter).toBe(":");

            const p1 = new Path("a", "b", "c.txt");
            a.expect(Path.isPath(p1)).toBe(true);
            a.expect(Path.isPath("a/b/c.txt")).toBe(false);
            a.expect(Path.isPath(null)).toBe(false);
            a.expect(p1.toString()).toBe("a/b/c.txt");
            a.expect(p1.toJSON()).toBe("a/b/c.txt");
            a.expect(JSON.stringify(p1)).toBe('"a/b/c.txt"');

            const p2 = new Path(p1, "sub");
            a.expect(p2.toString()).toBe("a/b/c.txt/sub");

            const cwd = Path.cwd();
            a.expect(Path.isPath(cwd)).toBe(true);
            a.expect(cwd.isAbsolute).toBe(true);

            const home = Path.home();
            a.expect(Path.isPath(home)).toBe(true);
            a.expect(home.isAbsolute).toBe(true);

            const tmp = Path.temp();
            a.expect(Path.isPath(tmp)).toBe(true);
            a.expect(tmp.isAbsolute).toBe(true);
            a.expect(tmp.toString().endsWith("/") && tmp.toString() !== "/").toBe(false);

            a.expect(() => new Path()).toThrow(TypeError);
            a.expect(() => new Path("bad\0path")).toThrow(TypeError);
            a.expect(() => new Path("ok", "bad\0seg")).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new Path(x));
        });
    });

    c.fn("accessors", (t) => {
        t.it("computes dirname, basename, extname, basenameWithout, isAbsolute, and equals", (a) => {
            const rel = new Path("dir/sub/file.tar.gz");
            a.expect(rel.isAbsolute).toBe(false);
            a.expect(rel.basename).toBe("file.tar.gz");
            a.expect(rel.extname).toBe(".gz");
            a.expect(rel.basenameWithout(".gz")).toBe("file.tar");
            a.expect(rel.basenameWithout(".txt")).toBe("file.tar.gz");
            a.expect(rel.dirname.toString()).toBe("dir/sub");
            a.expect(rel.equals(new Path("dir", "sub", "file.tar.gz"))).toBe(true);
            a.expect(rel.equals("dir/sub/file.tar.gz")).toBe(false);
            a.expect(rel.equals(null)).toBe(false);

            const abs = new Path(rootDir, "alpha.txt");
            a.expect(abs.isAbsolute).toBe(true);
            a.expect(abs.basename).toBe("alpha.txt");
            a.expect(abs.extname).toBe(".txt");
            a.expect(abs.dirname.equals(rootDir)).toBe(true);

            const noExt = new Path("dir/.hidden");
            a.expect(noExt.basename).toBe(".hidden");
            a.expect(noExt.extname).toBe("");
        });
    });

    c.fn("join", (t) => {
        t.it("joins and resolves lexically with normalization properties", (a) => {
            const base = new Path("a/b");
            a.expect(base.join("c", "d").toString()).toBe("a/b/c/d");
            a.expect(base.resolve("..", "x", ".", "y").toString()).toBe("a/x/y");
            a.expect(new Path("a").resolve("../../b").toString()).toBe("../b");
            a.expect(new Path("a").resolve("..").toString()).toBe(".");
            a.expect(new Path("a").resolve("/abs/path/").toString()).toBe("/abs/path");

            a.expect(() => base.join("bad\0x")).toThrow(TypeError);
            a.expect(() => base.resolve("bad\0x")).toThrow(TypeError);

            const segGen = gen.oneOf(["alpha", "beta", "gamma", "delta", "f.txt"]);
            const arrGen = gen.array(segGen, { min: 1, max: 5 });

            verify.idempotent(a, {
                gen: arrGen,
                trials: 50,
                seed: 1001,
                fn: (segs) => {
                    const p = new Path(...segs).resolve();
                    return p.toString().split("/");
                },
            });

            const rng = new TestRng(1002);
            for (let i = 0; i < 40; i++) {
                const segs = arrGen.generate(rng);
                const p = new Path(rootDir, ...segs);
                a.ok(p.isAbsolute);
                a.eq(p.dirname.join(p.basename).toString(), p.toString());
                const rel = rootDir.relativeTo(p);
                a.eq(rel.isAbsolute, false);
                a.eq(rootDir.resolve(rel).toString(), p.toString());
            }
        });
    });

    c.fn("relativeTo", (t) => {
        t.it("computes relative paths between absolute and relative paths", (a) => {
            const d1 = new Path(rootDir, "p1", "a");
            const d2 = new Path(rootDir, "p2", "b");
            a.expect(d1.relativeTo(d2).toString()).toBe("../../p2/b");
            a.expect(d1.relativeTo(d1).toString()).toBe(".");
            a.expect(d1.resolve(d1.relativeTo(d2)).toString()).toBe(d2.toString());
            a.expect(() => d1.relativeTo("bad\0x")).toThrow(TypeError);
        });
    });
});

// ============================================================================
// File class
// ============================================================================
m.cls("File", (c) => {
    c.fn("io", (t) => {
        t.it("reads, writes, appends, stats, chmods, copies, moves, and removes", (a) => {
            const dir = subDir("file_cls");
            const p1 = dir.join("one.txt");
            const f = new File(p1);
            a.expect(Path.isPath(f.path)).toBe(true);
            a.expect(f.path.equals(p1)).toBe(true);
            a.expect(f.toString()).toBe(p1.toString());
            a.expect(f.toJSON()).toBe(p1.toString());
            a.expect(f.exists()).toBe(false);

            a.expect(f.writeText("hello")).toBe(5);
            a.expect(f.exists()).toBe(true);
            a.expect(f.readText()).toBe("hello");

            a.expect(f.append(" world")).toBe(6);
            a.expect(f.readText()).toBe("hello world");

            a.expect(f.writeBytes(new Uint8Array([1, 2, 3, 4]))).toBe(4);
            a.expect(Array.from(f.readBytes())).toEqual([1, 2, 3, 4]);
            a.expect(f.writeBytes(new Uint8Array([5, 6]), { append: true })).toBe(2);
            a.expect(Array.from(f.readBytes())).toEqual([1, 2, 3, 4, 5, 6]);

            const st = f.stat();
            a.expect(st.size).toBe(6);
            a.expect(st.isFile).toBe(true);
            a.expect(st.isDir).toBe(false);
            a.expect(st.isSymlink).toBe(false);

            const lst = f.lstat();
            a.expect(lst.ino).toBe(st.ino);

            f.chmod(0o600);
            a.expect(f.stat().mode & 0o777).toBe(0o600);
            a.expect(f.realPath().equals(p1)).toBe(true);

            const pCopy = dir.join("copy.bin");
            const fCopy = f.copyTo(pCopy);
            a.expect(fCopy instanceof File).toBe(true);
            a.expect(Array.from(fCopy.readBytes())).toEqual([1, 2, 3, 4, 5, 6]);
            a.expect(() => f.copyTo(pCopy)).toThrow();
            const fCopy2 = f.copyTo(pCopy, { overwrite: true });
            a.expect(fCopy2.stat().size).toBe(6);

            const pMoved = dir.join("moved.bin");
            const ret = f.moveTo(pMoved);
            a.expect(ret).toBe(f);
            a.expect(f.path.equals(pMoved)).toBe(true);
            a.expect(exists(p1)).toBe(false);
            a.expect(f.exists()).toBe(true);

            f.remove();
            a.expect(f.exists()).toBe(false);
            fCopy.remove();
            a.expect(fCopy.exists()).toBe(false);

            a.expect(() => new File("bad\0name")).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new File(x));
        });
    });

    c.fn("streams", (t) => {
        t.it("supports readable(), writable(), pipeTo(), abort before write, and self-pipe rejection", async (a) => {
            const dir = subDir("file_streams");
            const src = new File(dir.join("src.bin"));
            const dst = new File(dir.join("dst.bin"));
            const payload = new Uint8Array(150000);
            for (let i = 0; i < payload.length; i++) {
                payload[i] = (i * 73 + 17) & 255;
            }
            src.writeBytes(payload);

            // Fast C-level pipeTo
            await src.readable().pipeTo(dst.writable({ bufferSize: 16384 }));
            a.expect(bytesEqual(dst.readBytes(), payload)).toBe(true);

            // Append writable
            const w = dst.writable({ append: true }).getWriter();
            await w.write("TAIL");
            await w.close();
            a.expect(dst.stat().size).toBe(payload.length + 4);

            // Abort before write leaves untouched
            const untouched = new File(dir.join("untouched.txt"));
            untouched.writeText("keep");
            const wu = untouched.writable().getWriter();
            await wu.abort(new Error("cancel"));
            a.expect(untouched.readText()).toBe("keep");

            // Self-pipe throws TypeError
            await a.rejects(() => src.readable().pipeTo(src.writable()), TypeError);

            // Non-object options throws TypeError
            a.expect(() => dst.writable("not-an-object")).toThrow(TypeError);

            // BYOB reader
            const small = new File(dir.join("byob.bin"));
            small.writeBytes(new Uint8Array([10, 20, 30, 40, 50]));
            const byob = small.readable().getReader({ mode: "byob" });
            const chunks = [];
            while (true) {
                const { value, done } = await byob.read(new Uint8Array(2));
                if (done) break;
                chunks.push(...value);
            }
            a.expect(chunks).toEqual([10, 20, 30, 40, 50]);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches Uint8Array oracle across writeBytes, append, truncate-overwrite, readBytes, and FileReader/FileWriter", (a) => {
            const dir = subDir("file_sm");
            let fileIdx = 0;

            verify.stateMachine(a, {
                trials: 8,
                steps: 30,
                seed: 2026,
                create: () => {
                    const f = new File(dir.join(`sm_${++fileIdx}.bin`));
                    f.writeBytes(new Uint8Array(0));
                    return f;
                },
                model: () => ({ buf: new Uint8Array(0) }),
                commands: [
                    {
                        name: "writeBytes_truncate",
                        run(sut, model, rng, assert) {
                            const data = rng.bytes(0, 128);
                            const n = sut.writeBytes(data);
                            assert.eq(n, data.length);
                            model.buf = new Uint8Array(data);
                        },
                    },
                    {
                        name: "append",
                        run(sut, model, rng, assert) {
                            const data = rng.bytes(0, 96);
                            const n = sut.append(data);
                            assert.eq(n, data.length);
                            const next = new Uint8Array(model.buf.length + data.length);
                            next.set(model.buf, 0);
                            next.set(data, model.buf.length);
                            model.buf = next;
                        },
                    },
                    {
                        name: "writer_append",
                        run(sut, model, rng, assert) {
                            const data = rng.bytes(0, 64);
                            using w = sut.writer({ append: true, bufferSize: 4096 });
                            const n = w.write(data);
                            w.flush();
                            assert.eq(n, data.length);
                            const next = new Uint8Array(model.buf.length + data.length);
                            next.set(model.buf, 0);
                            next.set(data, model.buf.length);
                            model.buf = next;
                        },
                    },
                    {
                        name: "reader_readInto",
                        run(sut, model, rng, assert) {
                            using r = sut.reader({ bufferSize: 4096 });
                            const step = rng.int(1, 32);
                            const out = [];
                            const scratch = new Uint8Array(step);
                            while (true) {
                                const got = r.readInto(scratch);
                                if (got === 0) break;
                                for (let i = 0; i < got; i++) out.push(scratch[i]);
                            }
                            assert.eq(out.length, model.buf.length);
                            for (let i = 0; i < out.length; i++) {
                                if (out[i] !== model.buf[i]) {
                                    assert.eq(out[i], model.buf[i]);
                                    break;
                                }
                            }
                        },
                    },
                ],
                invariant(sut, model, assert) {
                    assert.eq(sut.stat().size, model.buf.length);
                    const got = sut.readBytes();
                    assert.ok(bytesEqual(got, model.buf), "file bytes match oracle");
                },
            });
        });
    });
});

// ============================================================================
// FileReader & FileWriter classes
// ============================================================================
m.cls("FileReader", (c) => {
    c.fn("methods", (t) => {
        t.it("readInto takes any non-shared ArrayBufferView as a write target and refuses shared, immutable, detached and bare-buffer targets", (a) => {
            const rawPath = subFile("fr_into");
            writeFile(rawPath, new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8]));
            const r = new FileReader(rawPath);
            try {
                const wide = new Int16Array(2);
                a.expect(r.readInto(wide)).toBe(4);
                a.expect(Array.from(new Uint8Array(wide.buffer))).toEqual([1, 2, 3, 4]);
                const backing = new Uint8Array(6);
                const dv = new DataView(backing.buffer, 2, 2);
                a.expect(r.readInto(dv)).toBe(2);
                a.expect(Array.from(backing)).toEqual([0, 0, 5, 6, 0, 0]);
                const refused = (v) => { try { r.readInto(v); return false; } catch (e) { return e instanceof TypeError; } };
                a.expect(refused(new Uint8Array(new SharedArrayBuffer(4)))).toBe(true);
                a.expect(refused(new SharedArrayBuffer(4))).toBe(true);
                a.expect(refused(new ArrayBuffer(4))).toBe(true);
                a.expect(refused({})).toBe(true);
                a.expect(refused(5)).toBe(true);
                const det = new Uint8Array(4);
                det.buffer.transfer();
                a.expect(refused(det)).toBe(true);
                const rab = new ArrayBuffer(8, { maxByteLength: 16 });
                const oob = new Uint8Array(rab, 4);
                rab.resize(2);
                a.expect(refused(oob)).toBe(true);
                const imm = new Uint8Array(new Uint8Array(4).buffer.transferToImmutable());
                a.expect(refused(imm)).toBe(true);
                a.expect(r.readInto(new Uint8Array(0))).toBe(0);
                a.expect(r.readBytes().length).toBe(2);
            } finally {
                r.close();
            }
        });

        t.it("supports read, readLine, readAll, readInto, readBytes, close, dispose, and using", (a) => {
            const p = subFile("fr");
            writeFile(p, "line1\nline2\r\nline3\nrest");

            const r = new FileReader(p, { bufferSize: 4096 });
            a.expect(r.closed).toBe(false);
            a.expect(r.readLine()).toBe("line1");
            a.expect(r.readLine()).toBe("line2");
            a.expect(r.read(6)).toBe("line3\n");
            a.expect(r.read(NaN)).toBe("");
            a.expect(r.readAll()).toBe("rest");
            a.expect(r.readLine()).toBeNull();
            a.expect(r.read(10)).toBe("");
            r.close();
            a.expect(r.closed).toBe(true);
            r.close();

            // Raw byte reads
            const rawPath = subFile("fr_raw");
            const rawData = new Uint8Array([0xff, 0xfe, 0x00, 0x01, 0x80]);
            writeFile(rawPath, rawData);
            let leakedRef;
            {
                using r2 = new FileReader(rawPath);
                leakedRef = r2;
                const firstTwo = new Uint8Array(2);
                a.expect(r2.readInto(firstTwo)).toBe(2);
                a.expect(Array.from(firstTwo)).toEqual([0xff, 0xfe]);
                const rest = r2.readBytes();
                a.expect(Array.from(rest)).toEqual([0x00, 0x01, 0x80]);
                a.expect(r2.readBytes(4).length).toBe(0);
            }
            a.expect(leakedRef.closed).toBe(true);

            const r3 = new FileReader(rawPath);
            r3.dispose();
            a.expect(r3.closed).toBe(true);

            a.expect(() => new FileReader("bad\0path")).toThrow(TypeError);
            a.expect(() => new FileReader(rawPath, { bogus: 1 })).toThrow(TypeError);
        });
    });
});

m.cls("FileWriter", (c) => {
    c.fn("methods", (t) => {
        t.it("supports write (string/TypedArray/ArrayBuffer), flush, sync, append, preallocate, close, dispose, and using", (a) => {
            const p = subFile("fw");
            let refW;
            {
                using w = new FileWriter(p, { bufferSize: 4096, preallocate: 64 });
                refW = w;
                a.expect(w.closed).toBe(false);
                a.expect(w.write("abc")).toBe(3);
                a.expect(w.write(new Uint8Array([100, 101]))).toBe(2);
                const ab = new Uint8Array([102]).buffer;
                a.expect(w.write(ab)).toBe(1);
                w.flush();
                w.sync();
            }
            a.expect(refW.closed).toBe(true);
            a.expect(readFile(p)).toBe("abcdef");

            const w2 = new FileWriter(p, { append: true });
            w2.write("gh");
            w2.dispose();
            a.expect(w2.closed).toBe(true);
            a.expect(readFile(p)).toBe("abcdefgh");

            a.expect(() => new FileWriter("bad\0path")).toThrow(TypeError);
            a.expect(() => new FileWriter(p, { bogus: 1 })).toThrow(TypeError);
        });
    });
});

// ============================================================================
// FileLock class
// ============================================================================
m.cls("FileLock", (c) => {
    c.fn("locking", (t) => {
        t.it("acquires exclusive lock, blocks second lock, supports withLock and using, validates options", (a) => {
            const p = subFile("flock");
            writeFile(p, "lock");

            const lock1 = new FileLock(p);
            a.expect(lock1.closed).toBe(false);
            a.expect(() => new FileLock(p, { retry: 0 })).toThrow();
            lock1.close();
            a.expect(lock1.closed).toBe(true);

            // withLock releases even on throw
            const lock2 = new FileLock(p);
            const res = lock2.withLock(() => 42);
            a.expect(res).toBe(42);
            a.expect(lock2.closed).toBe(true);

            const lock3 = new FileLock(p);
            a.expect(() => lock3.withLock(() => { throw new Error("boom"); })).toThrow("boom");
            a.expect(lock3.closed).toBe(true);

            // Re-acquiring after throw succeeds
            let refL;
            {
                using lock4 = new FileLock(p, { retry: 1, retryMs: 1 });
                refL = lock4;
                a.expect(lock4.closed).toBe(false);
            }
            a.expect(refL.closed).toBe(true);

            const lock5 = new FileLock(p);
            lock5.dispose();
            a.expect(lock5.closed).toBe(true);

            a.expect(() => new FileLock(p, { retry: -1 })).toThrow(RangeError);
            a.expect(() => new FileLock(p, { retryMs: NaN })).toThrow(RangeError);
            a.expect(() => new FileLock(p, { bogus: 1 })).toThrow(TypeError);
            a.expect(() => new FileLock("bad\0lock")).toThrow(TypeError);
        });
    });
});

// ============================================================================
// Watcher class
// ============================================================================
m.cls("Watcher", (c) => {
    c.fn("events", (t) => {
        t.it("watches add/change/unlink, honors ignore, stats(), start/stop/restart, async iteration, and option checks", async (a) => {
            const dir = subDir("watch");
            const w = new Watcher(dir, { recursive: true, debounceMs: 20, ignore: ["*.tmp"] });
            try {
                a.expect(w.closed).toBe(false);
                const st0 = w.stats();
                a.expect(typeof st0.entries).toBe("number");
                a.expect(typeof st0.directories).toBe("number");
                a.expect(typeof st0.events).toBe("number");
                a.expect(typeof st0.truncated).toBe("boolean");
                a.expect(st0.debounceMs).toBe(20);

                const cbEvents = [];
                w.start((ev) => {
                    cbEvents.push(ev);
                });
                // Double start throws
                a.expect(() => w.start()).toThrow();

                const target = dir.join("watched.txt");
                const ignored = dir.join("skip.tmp");
                writeFile(ignored, "ignored");
                writeFile(target, "v1");

                let tid;
                const nextEv = await Promise.race([
                    w.next(),
                    new Promise((resolve) => {
                        tid = setTimeout(() => resolve({ value: null, done: true, timedOut: true }), 4000);
                    }),
                ]);
                clearTimeout(tid);
                a.expect(nextEv.timedOut).toBeUndefined();
                a.expect(nextEv.done).toBe(false);
                a.expect(nextEv.value.path.endsWith("watched.txt")).toBe(true);
                a.expect(["add", "change"].includes(nextEv.value.kind)).toBe(true);
                a.expect(cbEvents.some((ev) => ev.path.endsWith("watched.txt"))).toBe(true);
                a.expect(cbEvents.some((ev) => ev.path.endsWith(".tmp"))).toBe(false);

                // Stop ends stream; restart works; return() stops cleanly
                w.stop();
                w.stop();
                const afterStop = await w.next();
                a.expect(afterStop.done).toBe(true);

                w.start();
                const retRes = await w.return();
                a.expect(retRes.done).toBe(true);
            } finally {
                w.close();
            }
            a.expect(w.closed).toBe(true);

            // Option validation
            a.expect(() => new Watcher(dir, "not-an-object")).toThrow(TypeError);
            a.expect(() => new Watcher(dir, { debounceMs: -1 })).toThrow(RangeError);
            a.expect(() => new Watcher(dir, { debounceMs: NaN })).toThrow(RangeError);
            a.expect(() => new Watcher(dir, { ignore: "not-array" })).toThrow(TypeError);
            a.expect(() => new Watcher(dir, { ignore: [123] })).toThrow(TypeError);
            a.expect(() => new Watcher(dir, { bogus: 1 })).toThrow(TypeError);
            a.expect(() => new Watcher("bad\0dir")).toThrow(TypeError);
        });
    });
});

// ============================================================================
// Glob class & glob() function
// ============================================================================
m.cls("Glob", (c) => {
    c.fn("matching", (t) => {
        t.it("matches, filters, expands, and validates patterns and brace limits", (a) => {
            const g = new Glob("*.{js,ts}");
            a.expect(g.pattern).toBe("*.{js,ts}");
            a.expect(g.hasWildcard).toBe(true);
            a.expect(g.matches("app.js")).toBe(true);
            a.expect(g.matches("app.ts")).toBe(true);
            a.expect(g.matches("app.py")).toBe(false);
            a.expect(Glob.match("src/a.js", "*.js")).toBe(true);
            a.expect(Glob.match(new Path("src/a.js"), "*.js")).toBe(true);
            a.expect(g.filter(["a.js", "b.py", new Path("c.ts")]).length).toBe(2);

            const lit = new Glob("exact.txt");
            a.expect(lit.hasWildcard).toBe(false);
            a.expect(lit.matches("exact.txt")).toBe(true);
            a.expect(lit.matches("other.txt")).toBe(false);

            const dir = subDir("glob_exp");
            makeDir(dir.join("sub"), { recursive: true });
            writeFile(dir.join("a.js"), "1");
            writeFile(dir.join("b.txt"), "2");
            writeFile(dir.join("sub/c.js"), "3");
            writeFile(dir.join(".dot.js"), "4");

            const expanded = new Glob("**/*.js").expand(dir);
            a.expect(expanded.map((p) => p.toString())).toEqual(["a.js", "sub/c.js"]);

            a.expect(() => new Glob("bad\0pat")).toThrow(TypeError);
            a.expect(() => g.matches("bad\0str")).toThrow(TypeError);
            // Over 4096 brace alternatives throws RangeError
            const huge = "{a,b}".repeat(13);
            a.expect(() => new Glob(huge)).toThrow(RangeError);
        });
    });
});

m.fn("glob", (t) => {
    t.it("walks filesystem with wildcards, character classes, braces, and dotfile rules", (a) => {
        const dir = subDir("glob_fn");
        makeDir(dir.join("nested/deep"), { recursive: true });
        writeFile(dir.join("a1.txt"), "1");
        writeFile(dir.join("a2.log"), "2");
        writeFile(dir.join("b1.txt"), "3");
        writeFile(dir.join(".hidden"), "4");
        writeFile(dir.join("nested/deep/z.txt"), "5");

        const r1 = glob("*.{txt,log}", { cwd: dir }).map((p) => p.toString());
        a.expect(r1).toEqual(["a1.txt", "a2.log", "b1.txt"]);

        const r2 = glob("[a-a]?.txt", { cwd: dir }).map((p) => p.toString());
        a.expect(r2).toEqual(["a1.txt"]);

        const r3 = glob("[!a]*.txt", { cwd: dir }).map((p) => p.toString());
        a.expect(r3).toEqual(["b1.txt"]);

        const r4 = glob("**/*.txt", { cwd: dir }).map((p) => p.toString());
        a.expect(r4).toEqual(["a1.txt", "b1.txt", "nested/deep/z.txt"]);

        const r5 = glob(".*", { cwd: dir }).map((p) => p.toString());
        a.expect(r5).toEqual([".hidden"]);

        a.expect(() => glob("*.txt", { cwd: "bad\0cwd" })).toThrow(TypeError);
        a.expect(() => glob("*.txt", { bogus: 1 })).toThrow(TypeError);
    });
});

// ============================================================================
// Whole-file IO, atomic writes, WTF-8, openAsBlob, lines
// ============================================================================
m.fn("writeFile", (t) => {
    t.it("roundtrips random bytes, supports atomic/fsync/append/wtf8, and rejects invalid option combos", (a) => {
        const p = subFile("rt");
        verify.roundtrip(a, {
            gen: gen.bytes({ min: 0, max: 4096 }),
            trials: 40,
            seed: 3001,
            encode: (buf) => {
                const n = writeFile(p, buf);
                a.eq(n, buf.length);
                return p;
            },
            decode: (path) => readBytes(path),
            compare: (got, want) => bytesEqual(got, want),
        });

        // Atomic write replaces with a new inode and preserves mode
        const ap = subFile("atomic");
        writeFile(ap, "old");
        chmod(ap, 0o640);
        const stBefore = stat(ap);
        writeFile(ap, "new-atomic", { atomic: true, fsync: false });
        const stAfter = stat(ap);
        a.expect(readFile(ap)).toBe("new-atomic");
        a.expect(stAfter.ino).not.toBe(stBefore.ino);
        a.expect(stAfter.mode & 0o777).toBe(0o640);

        // Atomic with fsync: true (default)
        writeFile(ap, "durable", { atomic: true, fsync: true });
        a.expect(readFile(ap)).toBe("durable");

        // Append
        writeFile(ap, "+more", { append: true });
        a.expect(readFile(ap)).toBe("durable+more");

        // WTF-8 roundtrip of lone surrogate
        const wp = subFile("wtf8");
        const lone = "A\uD800B\uDC00C";
        writeFile(wp, lone, { wtf8: true });
        a.expect(readFile(wp, { wtf8: true })).toBe(lone);
        // Without wtf8, lone surrogates become U+FFFD
        writeFile(wp, lone);
        a.expect(readFile(wp)).toBe("A\uFFFDB\uFFFDC");

        // readFile { bytes: true } matches readBytes
        a.expect(bytesEqual(readFile(ap, { bytes: true }), readBytes(ap))).toBe(true);

        // Invalid option combinations
        a.expect(() => writeFile(ap, "x", { append: true, atomic: true })).toThrow(TypeError);
        a.expect(() => writeFile(ap, "x", { fsync: false })).toThrow(TypeError);
        a.expect(() => writeFile(ap, undefined)).toThrow(TypeError);
        a.expect(() => writeFile(ap, null)).toThrow(TypeError);
        a.expect(() => readFile(ap, { bytes: true, wtf8: true })).toThrow(TypeError);
        a.expect(() => writeFile("bad\0x", "hi")).toThrow(TypeError);
        a.expect(() => readFile("bad\0x")).toThrow(TypeError);
        a.expect(() => readBytes("bad\0x")).toThrow(TypeError);
    });
});

m.fn("openAsBlob", (t) => {
    t.it("exposes a web File snapshot and fails with NotReadableError after modification", async (a) => {
        const p = subFile("blob");
        writeFile(p, "blob-content");
        const blob = openAsBlob(p.toString());
        a.expect(blob.name).toBe(p.basename);
        a.expect(blob.type).toBe("");
        a.expect(blob.size).toBe(12);
        a.expect(await blob.text()).toBe("blob-content");
        a.expect(dec.decode(await blob.arrayBuffer())).toBe("blob-content");

        // Modify file: snapshot must reject
        writeFile(p, "modified-longer-content");
        await a.rejects(() => blob.text());

        a.expect(() => openAsBlob("bad\0path")).toThrow(TypeError);
        a.expect(() => openAsBlob(rootDir.join("does-not-exist").toString())).toThrow();
    });
});

m.fn("lines", (t) => {
    t.it("splits ReadableStream and custom LineSource across arbitrary chunks with batch and break", async (a) => {
        const p = subFile("lines");
        writeFile(p, "alpha\r\nbeta\n\ngamma");

        const out1 = [];
        for await (const line of lines(new File(p).readable())) {
            out1.push(line);
        }
        a.expect(out1).toEqual(["alpha", "beta", "", "gamma"]);

        // Batch mode
        const batches = [];
        for await (const batch of lines(new File(p).readable(), { encoding: "utf-8", batch: true })) {
            a.expect(batch.length).toBeGreaterThan(0);
            batches.push(...batch);
        }
        a.expect(batches).toEqual(["alpha", "beta", "", "gamma"]);

        // Custom LineSource with 1-byte chunks and early break calling close()
        const payload = enc.encode("one\ntwo\nthree\n");
        let pos = 0;
        let closed = false;
        const src = {
            async read(buf) {
                if (pos >= payload.length) return 0;
                buf[0] = payload[pos++];
                return 1;
            },
            close() {
                closed = true;
            },
        };
        const partial = [];
        for await (const line of lines(src)) {
            partial.push(line);
            if (partial.length === 2) break;
        }
        a.expect(partial).toEqual(["one", "two"]);
        a.expect(closed).toBe(true);

        // Bad encoding
        a.expect(() => lines(new File(p).readable(), { encoding: "latin1" })).toThrow(TypeError);
        a.expect(() => lines(new File(p).readable(), { bogus: 1 })).toThrow(TypeError);

        // Bad read() count rejects with RangeError
        const badSrc = {
            async read(buf) {
                return buf.length + 1;
            },
        };
        await a.rejects(async () => {
            for await (const _ of lines(badSrc)) {
                void _;
            }
        }, RangeError);
    });
});

// ============================================================================
// Sync FS metadata, directory, link, copy/move, sniffType, temp & platform dirs
// ============================================================================
m.fn("fsOps", (t) => {
    t.it("covers stat, lstat, exists, readDir, makeDir, remove, removeAll, rename, copyFile, move, symlink, readLink, realPath, chmod, sniffType", (a) => {
        const dir = subDir("sync_ops");
        const nested = dir.join("a/b/c");
        makeDir(nested, { recursive: true, mode: 0o755 });
        a.expect(stat(nested).isDir).toBe(true);
        a.expect(exists(nested)).toBe(true);

        const f1 = dir.join("file1.txt");
        const f2 = dir.join("file2.txt");
        writeFile(f1, "payload");
        a.expect(copyFile(f1, f2)).toBe(7);
        a.expect(() => copyFile(f1, f2)).toThrow();
        a.expect(copyFile(f1, f2, { overwrite: true })).toBe(7);

        const f3 = dir.join("file3.txt");
        rename(f2, f3);
        a.expect(exists(f2)).toBe(false);
        a.expect(readFile(f3)).toBe("payload");

        const f4 = dir.join("file4.txt");
        move(f3, f4);
        a.expect(exists(f3)).toBe(false);
        a.expect(readFile(f4)).toBe("payload");
        // Moving onto itself throws TypeError
        a.expect(() => move(f4, f4)).toThrow(TypeError);

        // Symlink, readLink, lstat vs stat, realPath, dangling symlink exists()
        const link = dir.join("link1");
        symlink(f4.toString(), link);
        a.expect(readLink(link)).toBe(f4.toString());
        a.expect(lstat(link).isSymlink).toBe(true);
        a.expect(stat(link).isFile).toBe(true);
        a.expect(realPath(link).equals(realPath(f4))).toBe(true);
        a.expect(() => symlink("bad\0target", dir.join("badlink"))).toThrow(TypeError);

        const dangling = dir.join("dangling");
        symlink("nonexistent_target", dangling);
        a.expect(exists(dangling)).toBe(true);
        a.expect(lstat(dangling).isSymlink).toBe(true);

        // readDir sorted, excludes . and ..
        const entries = readDir(dir);
        const names = entries.map((e) => e.name);
        a.expect(names).toEqual([...names].sort());
        a.expect(names.includes(".")).toBe(false);
        a.expect(names.includes("..")).toBe(false);
        a.expect(entries.find((e) => e.name === "a").isDir).toBe(true);
        a.expect(entries.find((e) => e.name === "file1.txt").isFile).toBe(true);
        a.expect(entries.find((e) => e.name === "link1").isSymlink).toBe(true);

        // chmod
        chmod(f1, 0o644);
        a.expect(stat(f1).mode & 0o777).toBe(0o644);

        // sniffType on bytes and file
        const pngHeader = new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 0]);
        a.expect(sniffType(pngHeader)).toBe("image/png");
        const pngFile = dir.join("sample.dat");
        writeFile(pngFile, pngHeader);
        a.expect(sniffType(pngFile)).toBe("image/png");

        // remove & removeAll (missing is no-op)
        remove(f1);
        a.expect(exists(f1)).toBe(false);
        removeAll(dir.join("does-not-exist"));
        removeAll(dir);
        a.expect(exists(dir)).toBe(false);
    });
});

m.fn("tempAndPlatformDirs", (t) => {
    t.it("covers tempDir, makeTempDir, makeTempFile, dataDir, configDir, cacheDir, and *Site variants", (a) => {
        const td = tempDir();
        a.expect(Path.isPath(td)).toBe(true);
        a.expect(td.isAbsolute).toBe(true);

        const tmpD = makeTempDir("dyna-spec-td-");
        try {
            a.expect(stat(tmpD).isDir).toBe(true);
        } finally {
            removeAll(tmpD);
        }

        const tmpF = makeTempFile("dyna-spec-tf-");
        try {
            const st = stat(tmpF);
            a.expect(st.isFile).toBe(true);
            a.expect(st.size).toBe(0);
            a.expect(st.mode & 0o777).toBe(0o600);
        } finally {
            remove(tmpF);
        }

        // Prefix validation
        a.expect(() => makeTempDir("bad/slash")).toThrow(RangeError);
        a.expect(() => makeTempDir(".leadingdot")).toThrow(RangeError);
        a.expect(() => makeTempDir("x".repeat(201))).toThrow(RangeError);
        a.expect(() => makeTempFile("bad/slash")).toThrow(RangeError);

        for (const fn of [dataDir, configDir, cacheDir, dataDirSite, configDirSite, cacheDirSite]) {
            const base = fn();
            const app = fn("my-test-app");
            a.expect(Path.isPath(base)).toBe(true);
            a.expect(base.isAbsolute).toBe(true);
            a.expect(Path.isPath(app)).toBe(true);
            a.expect(app.toString().endsWith("my-test-app")).toBe(true);
        }
    });
});

// ============================================================================
// async namespace (20 functions + FileHandle + AsyncFileReader + AsyncFileWriter)
// ============================================================================
m.cls("async", (c) => {
    c.fn("fsOps", (t) => {
        t.it("covers all async path and whole-file operations", async (a) => {
            const dir = subDir("async_ops");
            const sub = dir.join("sub/deep");
            await fsAsync.makeDir(sub, { recursive: true, mode: 0o755 });
            a.expect(await fsAsync.exists(sub)).toBe(true);
            a.expect((await fsAsync.stat(sub)).isDir).toBe(true);

            const f1 = dir.join("f1.txt");
            const f2 = dir.join("f2.txt");
            const f3 = dir.join("f3.txt");
            const f4 = dir.join("f4.txt");

            a.expect(await fsAsync.writeFile(f1, "async-hello", { atomic: true, fsync: false })).toBe(11);
            a.expect(await fsAsync.readFile(f1)).toBe("async-hello");
            a.expect(dec.decode(await fsAsync.readBytes(f1))).toBe("async-hello");
            a.expect(dec.decode(await fsAsync.readFile(f1, { bytes: true }))).toBe("async-hello");

            a.expect(await fsAsync.copyFile(f1, f2)).toBe(11);
            await a.rejects(() => fsAsync.copyFile(f1, f2));
            a.expect(await fsAsync.copyFile(f1, f2, { overwrite: true })).toBe(11);

            await fsAsync.rename(f2, f3);
            a.expect(await fsAsync.exists(f2)).toBe(false);
            await fsAsync.move(f3, f4);
            a.expect(await fsAsync.exists(f3)).toBe(false);
            a.expect(await fsAsync.readFile(f4)).toBe("async-hello");

            await fsAsync.chmod(f4, 0o600);
            a.expect((await fsAsync.stat(f4)).mode & 0o777).toBe(0o600);

            const ln = dir.join("sym");
            await fsAsync.symlink(f4.toString(), ln);
            a.expect(await fsAsync.readLink(ln)).toBe(f4.toString());
            a.expect((await fsAsync.lstat(ln)).isSymlink).toBe(true);
            a.expect((await fsAsync.realPath(ln)).equals(await fsAsync.realPath(f4))).toBe(true);

            const entries = await fsAsync.readDir(dir);
            a.expect(entries.map((e) => e.name).includes("sym")).toBe(true);

            await fsAsync.remove(ln);
            a.expect(await fsAsync.exists(ln)).toBe(false);
            await fsAsync.removeAll(dir);
            a.expect(await fsAsync.exists(dir)).toBe(false);

            // Sync argument validation throws synchronously
            a.expect(() => fsAsync.readFile("bad\0x")).toThrow(TypeError);
            a.expect(() => fsAsync.writeFile(f1, "x", { append: true, atomic: true })).toThrow(TypeError);
        });
    });

    c.fn("FileHandle", (t) => {
        t.it("FileHandle read(view) and readInto fill any non-shared ArrayBufferView and refuse shared, immutable, detached and bare-buffer targets", async (a) => {
            const dir = subDir("async_fh_targets");
            const p = dir.join("t.bin");
            await using h = await fsAsync.open(p, { flags: "w+" });
            await h.write(new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8]));
            const wide = new Int16Array(2);
            a.expect(await h.read(wide, 0)).toBe(4);
            a.expect(Array.from(new Uint8Array(wide.buffer))).toEqual([1, 2, 3, 4]);
            const backing = new Uint8Array(6);
            a.expect(await h.read(new DataView(backing.buffer, 1, 3), 4)).toBe(3);
            a.expect(Array.from(backing)).toEqual([0, 5, 6, 7, 0, 0]);
            const refused = async (f) => { try { await f(); return false; } catch (e) { return e instanceof TypeError; } };
            for (const [l, mk] of [["SAB view", () => new Uint8Array(new SharedArrayBuffer(4))], ["SAB", () => new SharedArrayBuffer(4)], ["bare ArrayBuffer", () => new ArrayBuffer(4)], ["immutable view", () => new Uint8Array(new Uint8Array(4).buffer.transferToImmutable())], ["detached view", () => { const u = new Uint8Array(4); u.buffer.transfer(); return u; }], ["plain object", () => ({})]]) {
                a.expect(await refused(() => h.read(mk(), 0))).toBe(true);
            }
            a.expect(await h.read(new Uint8Array(0), 0)).toBe(0);
        });

        t.it("supports open flags, seek, positional/cursor read & write, sync, stat, close, asyncDispose, and oracle state machine", async (a) => {
            const dir = subDir("async_fh");
            const p = dir.join("fh.bin");

            // wx creates exclusively, second wx rejects
            {
                await using h = await fsAsync.open(p, { flags: "wx", mode: 0o600 });
                a.expect(h.closed).toBe(false);
                a.expect(await h.write("hello")).toBe(5);
                await h.sync();
                a.expect((await h.stat()).size).toBe(5);
            }
            await a.rejects(() => fsAsync.open(p, { flags: "wx" }));

            // Seeded state machine against Uint8Array + cursor oracle
            const rng = new TestRng(4040);
            const handle = await fsAsync.open(p, { flags: "w+" });
            let model = new Uint8Array(0);
            let cursor = 0;

            try {
                for (let step = 0; step < 40; step++) {
                    const op = rng.int(0, 4);
                    if (op === 0) {
                        // Cursor write
                        const data = rng.bytes(1, 32);
                        const n = await handle.write(data);
                        a.eq(n, data.length);
                        const end = cursor + data.length;
                        if (end > model.length) {
                            const next = new Uint8Array(end);
                            next.set(model, 0);
                            model = next;
                        }
                        model.set(data, cursor);
                        cursor = end;
                    } else if (op === 1) {
                        // Positional write (cursor unchanged)
                        const pos = rng.int(0, model.length + 8);
                        const data = rng.bytes(1, 24);
                        const n = await handle.write(data, pos);
                        a.eq(n, data.length);
                        const end = pos + data.length;
                        if (end > model.length) {
                            const next = new Uint8Array(end);
                            next.set(model, 0);
                            model = next;
                        }
                        model.set(data, pos);
                    } else if (op === 2) {
                        // Seek
                        const mode = rng.pick(["set", "cur", "end"]);
                        let off;
                        if (mode === "set") {
                            off = rng.int(0, model.length);
                            cursor = off;
                        } else if (mode === "cur") {
                            const minDelta = -cursor;
                            const maxDelta = model.length - cursor;
                            off = rng.int(minDelta, maxDelta);
                            cursor += off;
                        } else {
                            off = rng.int(-model.length, 0);
                            cursor = model.length + off;
                        }
                        const gotPos = handle.seek(off, mode);
                        a.eq(gotPos, cursor);
                    } else if (op === 3) {
                        // Cursor read into view
                        const wantLen = rng.int(1, 32);
                        const view = new Uint8Array(wantLen);
                        const got = await handle.read(view);
                        const avail = Math.max(0, Math.min(wantLen, model.length - cursor));
                        a.eq(got, avail);
                        a.ok(bytesEqual(view.subarray(0, got), model.subarray(cursor, cursor + avail)));
                        cursor += got;
                    } else {
                        // Positional read allocating Uint8Array
                        const pos = rng.int(0, model.length);
                        const wantLen = rng.int(0, 32);
                        const got = await handle.read(wantLen, pos);
                        const avail = Math.max(0, Math.min(wantLen, model.length - pos));
                        a.ok(bytesEqual(got, model.subarray(pos, pos + avail)));
                    }
                    a.eq((await handle.stat()).size, model.length);
                }
            } finally {
                await handle.close();
            }
            a.expect(handle.closed).toBe(true);
            // Second close resolves at once; read after close rejects
            await handle.close();
            await a.rejects(() => handle.read(4));

            // Invalid mode / flags
            a.expect(() => fsAsync.open(p, { mode: 0o10000 })).toThrow(RangeError);
            a.expect(() => fsAsync.open(p, { flags: "invalid" })).toThrow();
        });
    });

    c.fn("readerWriter", (t) => {
        t.it("covers AsyncFileWriter and AsyncFileReader including async iteration and disposal", async (a) => {
            const p = subFile("async_rw");
            {
                await using w = await fsAsync.writer(p, { bufferSize: 4096, preallocate: 32 });
                a.expect(w.closed).toBe(false);
                a.expect(await w.write("lineA\nlineB\r\n")).toBe(13);
                await w.flush();
                a.expect(await w.write("lineC\nlineD")).toBe(11);
                await w.sync();
            }
            // Append writer
            const wa = await fsAsync.writer(p, { append: true });
            await wa.write("\nlineE");
            await wa.close();
            a.expect(wa.closed).toBe(true);
            await a.rejects(() => wa.write("x"));

            {
                const wideBuf = new Int16Array(1);
                const rr = await fsAsync.reader(p, { bufferSize: 4096 });
                a.expect(await rr.readInto(wideBuf)).toBe(2);
                a.expect(Array.from(new Uint8Array(wideBuf.buffer))).toEqual([108, 105]);
                const refusedInto = async (v) => { try { await rr.readInto(v); return false; } catch (e) { return e instanceof TypeError; } };
                a.expect(await refusedInto(new Uint8Array(new SharedArrayBuffer(4)))).toBe(true);
                a.expect(await refusedInto(new ArrayBuffer(4))).toBe(true);
                a.expect(await refusedInto(new Uint8Array(new Uint8Array(4).buffer.transferToImmutable()))).toBe(true);
                a.expect(await refusedInto(5)).toBe(true);
                await rr.close();
            }
            // AsyncFileReader methods
            const r1 = await fsAsync.reader(p, { bufferSize: 4096 });
            a.expect(r1.closed).toBe(false);
            a.expect(await r1.readLine()).toBe("lineA");
            a.expect(await r1.read(6)).toBe("lineB\r");
            const buf = new Uint8Array(1);
            a.expect(await r1.readInto(buf)).toBe(1);
            a.expect(buf[0]).toBe(10);
            const raw = await r1.readBytes(6);
            a.expect(dec.decode(raw)).toBe("lineC\n");
            a.expect(await r1.readAll()).toBe("lineD\nlineE");
            a.expect(await r1.readLine()).toBeNull();
            await r1.close();
            a.expect(r1.closed).toBe(true);
            await a.rejects(() => r1.read(1));

            // Async iteration via lines() and early break calling return()
            const seen = [];
            const r2 = await fsAsync.reader(p);
            for await (const line of r2.lines()) {
                seen.push(line);
                if (seen.length === 2) break;
            }
            a.expect(seen).toEqual(["lineA", "lineB"]);
            a.expect(r2.closed).toBe(true);
        });
    });
});

// ============================================================================
// Adversarial & prototype integrity
// ============================================================================
m.fn("adversarial", (t) => {
    t.it("preserves prototype integrity across dyna:file operations", (a) => {
        const p = subFile("proto");
        verify.prototypeIntegrity(a, () => {
            writeFile(p, "proto-check");
            a.eq(readFile(p), "proto-check");
            a.ok(Path.isPath(new Path(p)));
            a.ok(Glob.match("a.js", "*.js"));
        });
    });
});

m.run();
