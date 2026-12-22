// covers: contract dyna:pty.* -- function-level spec for spawn, PtyOptions, Pty I/O, resize, kill, wait, close, dispose
import { Pty, spawn } from "dyna:pty";
import { makeTempDir, removeAll } from "dyna:file";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:pty");
const dec = new TextDecoder();
const enc = new TextEncoder();

let tmpDir = null;

async function drainText(pty) {
    let out = "";
    for await (const chunk of pty) {
        out += dec.decode(chunk, { stream: true });
    }
    out += dec.decode();
    return out;
}

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-pty-fn-spec-");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

// ============================================================================
// spawn and PtyOptions
// ============================================================================
m.fn("spawn", (t) => {
    t.it("spawns a short-lived command with args, cwd, env, term, size, and raw options", async (a) => {
        const pty = await spawn("/bin/sh", {
            args: ["-c", "printf '%s|%s|%s' \"$MY_VAR\" \"$TERM\" \"$(pwd -P)\""],
            cwd: tmpDir.toString(),
            env: { PATH: "/usr/bin:/bin", MY_VAR: "hello-pty" },
            term: "vt100",
            cols: 90,
            rows: 30,
            pixelWidth: 720,
            pixelHeight: 480,
            raw: true,
            maxBuffer: 65536,
            maxWrite: 65536,
            closeGraceMs: 50,
        });
        try {
            a.expect(pty).toBeInstanceOf(Pty);
            a.expect(Number.isInteger(pty.pid)).toBe(true);
            a.expect(pty.pid).toBeGreaterThan(0);
            a.expect(pty.closed).toBe(false);
            a.expect(pty.size).toEqual({
                cols: 90,
                rows: 30,
                pixelWidth: 720,
                pixelHeight: 480,
            });
            a.expect(pty.mode).toEqual({
                canonical: false,
                echo: false,
                signals: false,
                output: false,
            });

            const text = await drainText(pty);
            a.expect(text).toContain("hello-pty|vt100|");
            const exit = await pty.wait();
            a.expect(exit).toEqual({ code: 0, signal: null });
            a.expect(pty.exited).toBe(true);
        } finally {
            await pty.close();
        }
    });

    t.it("rejects missing executables and missing cwd with ENOENT and validates options synchronously", async (a) => {
        let missingBinErr = null;
        try {
            await spawn("/no/such/binary_xyz_pty");
        } catch (err) {
            missingBinErr = err;
        }
        a.expect(missingBinErr).toBeInstanceOf(Error);
        a.expect(missingBinErr.code).toBe("ENOENT");

        let missingCwdErr = null;
        try {
            await spawn("/bin/sh", {
                args: ["-c", "echo hi"],
                cwd: `${tmpDir.toString()}/nonexistent_subdir`,
            });
        } catch (err) {
            missingCwdErr = err;
        }
        a.expect(missingCwdErr).toBeInstanceOf(Error);
        a.expect(missingCwdErr.code).toBe("ENOENT");

        // Empty command rejects with ENOENT; invalid types/options throw synchronously.
        await a.rejects(() => spawn(""), Error);
        a.expect(() => spawn(123)).toThrow(TypeError);
        a.expect(() => spawn("/bin/sh\0bad")).toThrow(TypeError);
        a.expect(() => spawn("/bin/sh", { unknownOpt: 1 })).toThrow(TypeError);
        a.expect(() => spawn("/bin/sh", { cols: 0 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { cols: 65536 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { rows: 0 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { rows: 65536 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { pixelWidth: -1 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { pixelHeight: 65536 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { maxBuffer: 0 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { maxWrite: 0 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { closeGraceMs: -1 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { closeGraceMs: 60001 })).toThrow(RangeError);
        a.expect(() => spawn("/bin/sh", { args: ["bad\0arg"] })).toThrow(TypeError);
        a.expect(() => spawn("/bin/sh", { env: { A: "bad\0val" } })).toThrow(TypeError);

        verify.hostileArgs(a, (x) => {
            const p = spawn(x);
            if (p && typeof p.catch === "function") p.catch(() => {});
            return p;
        });
        verify.hostileArgs(a, (x) => {
            const p = spawn("/no/such/binary_hostile_check", x);
            if (p && typeof p.catch === "function") p.catch(() => {});
            return p;
        });
    });
});

// ============================================================================
// Pty class
// ============================================================================
m.cls("Pty", (c) => {
    c.fn("constructor", (t) => {
        t.it("forbids direct construction via new Pty()", (a) => {
            a.expect(() => new Pty()).toThrow(TypeError);
            verify.prototypeIntegrity(a, () => {
                a.expect(() => new Pty()).toThrow(TypeError);
            });
        });
    });

    c.fn("read_write", (t) => {
        t.it("writes string and Uint8Array input to a raw PTY and reads echoed bytes with read()", async (a) => {
            const pty = await spawn("/bin/cat", { raw: true, closeGraceMs: 50 });
            try {
                await pty.write("hello ");
                await pty.write(enc.encode("world\n"));
                // Read until we have all 12 bytes from /bin/cat.
                let got = "";
                const buf = new Uint8Array(64);
                while (got.length < 12) {
                    const n = await pty.read(buf);
                    if (n === 0) break;
                    got += dec.decode(buf.subarray(0, n));
                }
                a.expect(got).toBe("hello world\n");

                // Concurrent read must fail with TypeError.
                const pendingRead = pty.read(buf);
                const pendingCaught = pendingRead.then(
                    () => null,
                    (err) => err
                );
                await a.rejects(() => pty.read(buf), TypeError);

                // Close aborts pending read and reaps /bin/cat.
                await pty.close();
                const abortedErr = await pendingCaught;
                a.expect(abortedErr).toBeInstanceOf(Error);
            } finally {
                await pty.close();
            }
        });
    });

    c.fn("next_return_asyncIterator", (t) => {
        t.it("supports async iteration with next() and ends iteration via return() without closing", async (a) => {
            const pty = await spawn("/bin/sh", {
                args: ["-c", "echo line1; echo line2"],
                raw: true,
                closeGraceMs: 50,
            });
            try {
                a.expect(pty[Symbol.asyncIterator]()).toBe(pty);
                const first = await pty.next();
                a.expect(first.done).toBe(false);
                a.expect(first.value).toBeInstanceOf(Uint8Array);
                a.expect(first.value.length).toBeGreaterThan(0);

                // return() ends iteration without closing the PTY.
                const ret = await pty.return();
                a.expect(ret).toEqual({ value: undefined, done: true });
                a.expect(pty.closed).toBe(false);

                // Drain any remaining bytes so child can exit cleanly on macOS.
                const buf = new Uint8Array(256);
                while ((await pty.read(buf)) > 0) {
                    // draining
                }
                const exit = await pty.wait();
                a.expect(exit.code).toBe(0);
            } finally {
                await pty.close();
            }
        });
    });

    c.fn("resize", (t) => {
        t.it("updates window size via TIOCSWINSZ and validates bounds", async (a) => {
            const pty = await spawn("/bin/sh", {
                args: ["-c", "echo ok"],
                cols: 80,
                rows: 24,
                closeGraceMs: 50,
            });
            try {
                // Default cooked mode has canonical/echo/signals/output enabled.
                a.expect(pty.mode.canonical).toBe(true);
                a.expect(pty.mode.echo).toBe(true);

                pty.resize(132, 43, 1056, 688);
                a.expect(pty.size).toEqual({
                    cols: 132,
                    rows: 43,
                    pixelWidth: 1056,
                    pixelHeight: 688,
                });

                a.expect(() => pty.resize(0, 24)).toThrow(RangeError);
                a.expect(() => pty.resize(80, 0)).toThrow(RangeError);
                a.expect(() => pty.resize(65536, 24)).toThrow(RangeError);
                a.expect(() => pty.resize(80, 24, -1, 0)).toThrow(RangeError);
                a.expect(() => pty.resize(80, 24, 0, 65536)).toThrow(RangeError);

                await drainText(pty);
                await pty.wait();
            } finally {
                await pty.close();
            }
        });
    });

    c.fn("kill_and_wait", (t) => {
        t.it("signals child by name/number, shares wait() promise, and returns false after exit", async (a) => {
            const pty = await spawn("/bin/sleep", {
                args: ["10"],
                closeGraceMs: 50,
            });
            try {
                const w1 = pty.wait();
                const w2 = pty.wait();
                a.expect(w1).toBe(w2);

                a.expect(() => pty.kill(0)).toThrow(RangeError);
                a.expect(() => pty.kill(99)).toThrow(RangeError);
                a.expect(() => pty.kill("NOTASIG")).toThrow(RangeError);

                const sent = pty.kill("SIGTERM");
                a.expect(sent).toBe(true);

                // Drain to hangup then wait for reap.
                await drainText(pty);
                const exit = await w1;
                a.expect(exit.code).toBeNull();
                a.expect(exit.signal).toBe("SIGTERM");
                a.expect(pty.exited).toBe(true);
                a.expect(pty.kill("SIGTERM")).toBe(false);
            } finally {
                await pty.close();
            }
        });
    });

    c.fn("close_and_dispose", (t) => {
        t.it("closes idempotently, rejects post-close operations, and supports Symbol.dispose/asyncDispose", async (a) => {
            const pty = await spawn("/bin/sh", {
                args: ["-c", "exit 7"],
                closeGraceMs: 50,
            });
            try {
                await drainText(pty);
                const st1 = await pty.close();
                const st2 = await pty.close();
                a.expect(st1).toEqual({ code: 7, signal: null });
                a.expect(st2).toEqual({ code: 7, signal: null });
                a.expect(pty.closed).toBe(true);

                // Post-close accessors and methods throw TypeError.
                a.expect(() => pty.size).toThrow(TypeError);
                a.expect(() => pty.mode).toThrow(TypeError);
                a.expect(() => pty.resize(80, 24)).toThrow(TypeError);
                await a.rejects(() => pty.read(new Uint8Array(8)), TypeError);
                await a.rejects(() => pty.write("x"), TypeError);
            } finally {
                await pty.close();
            }

            // Symbol.asyncDispose closes and reaps cleanly.
            const ptyAsync = await spawn("/bin/sh", {
                args: ["-c", "echo bye"],
                closeGraceMs: 50,
            });
            try {
                await drainText(ptyAsync);
                const disposed = await ptyAsync[Symbol.asyncDispose]();
                a.expect(ptyAsync.closed).toBe(true);
                a.expect(disposed.code).toBe(0);
            } finally {
                await ptyAsync.close();
            }

            // Symbol.dispose closes synchronously.
            const ptySync = await spawn("/bin/sh", {
                args: ["-c", "echo sync"],
                closeGraceMs: 50,
            });
            try {
                await drainText(ptySync);
                await ptySync.wait();
                ptySync[Symbol.dispose]();
                a.expect(ptySync.closed).toBe(true);
            } finally {
                await ptySync.close();
            }
        });
    });
});

m.run();
