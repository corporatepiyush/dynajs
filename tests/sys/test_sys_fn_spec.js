// covers: contract dyna:sys.* -- function-level spec for env, process, exec/spawn, signals, and machine info
import {
    stdin,
    stdout,
    stderr,
    env,
    getEnv,
    setEnv,
    unsetEnv,
    exit,
    loopStats,
    args,
    cwd,
    chDir,
    platform,
    arch,
    uname,
    getuid,
    getgid,
    setUid,
    setGid,
    cpuUsage,
    threadCpuNow,
    parStats,
    rusage,
    pid,
    hostName,
    homeDir,
    cpuInfo,
    memInfo,
    loadAvg,
    uptime,
    diskUsage,
    memoryUsage,
    setNativeMemoryLimit,
    embeddedAsset,
    embeddedAssetText,
    embeddedAssets,
    Exec,
    Which,
    Spawn,
} from "dyna:sys";
import { makeTempDir, removeAll, realPath } from "dyna:file";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:sys");
const dec = new TextDecoder();

let rootDir = null;
const dynaBin = realPath(args()[0]).toString();

async function readAllStream(stream) {
    const reader = stream.getReader();
    const chunks = [];
    let total = 0;
    try {
        while (true) {
            const { value, done } = await reader.read();
            if (done) break;
            chunks.push(value);
            total += value.length;
        }
    } finally {
        reader.releaseLock();
    }
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return out;
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-sys-fn-spec-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

// ============================================================================
// Environment APIs: env, getEnv, setEnv, unsetEnv
// ============================================================================
m.fn("env", (t) => {
    const key = "DYNA_SYS_SPEC_TEST_VAR";
    const key2 = "DYNA_SYS_SPEC_TEST_VAR_2";
    let hadKey = false;
    let prevKey = undefined;
    let hadKey2 = false;
    let prevKey2 = undefined;

    t.beforeEach(() => {
        prevKey = getEnv(key);
        hadKey = prevKey !== undefined;
        prevKey2 = getEnv(key2);
        hadKey2 = prevKey2 !== undefined;
    });

    t.afterEach(() => {
        if (hadKey) setEnv(key, prevKey);
        else unsetEnv(key);
        if (hadKey2) setEnv(key2, prevKey2);
        else unsetEnv(key2);
    });

    t.it("gets, sets, unsets, and snapshots environment variables and rejects invalid names", (a) => {
        unsetEnv(key);
        a.expect(getEnv(key)).toBeUndefined();

        setEnv(key, "hello-env");
        a.expect(getEnv(key)).toBe("hello-env");

        const snap = env();
        a.expect(typeof snap).toBe("object");
        a.expect(snap[key]).toBe("hello-env");

        // Snapshot is isolated from subsequent mutations
        setEnv(key, "updated");
        a.expect(snap[key]).toBe("hello-env");
        a.expect(getEnv(key)).toBe("updated");

        // Empty value is preserved as empty string
        setEnv(key2, "");
        a.expect(getEnv(key2)).toBe("");

        unsetEnv(key);
        a.expect(getEnv(key)).toBeUndefined();
        // Unsetting absent variable is a no-op
        unsetEnv(key);

        // Invalid names
        a.expect(() => getEnv("BAD\0NAME")).toThrow();
        a.expect(() => setEnv("", "v")).toThrow();
        a.expect(() => setEnv("A=B", "v")).toThrow();
        a.expect(() => setEnv("A\0B", "v")).toThrow();
        a.expect(() => setEnv(key, "val\0ue")).toThrow();
        a.expect(() => unsetEnv("")).toThrow();
        a.expect(() => unsetEnv("A=B")).toThrow();
        a.expect(() => unsetEnv("A\0B")).toThrow();

        verify.hostileArgs(a, (x) => getEnv(x));
        verify.hostileArgs(a, (x) => setEnv(x, "v"));
        verify.hostileArgs(a, (x) => unsetEnv(x));
    });
});

// ============================================================================
// Process identity, cwd/chDir, args, exit, stdio streams, embedded assets
// ============================================================================
m.fn("processIdentity", (t) => {
    t.it("exposes pid, args, cwd, chDir (with restore), getuid, getgid, setUid, setGid, and exit validation", (a) => {
        a.expect(Number.isInteger(pid())).toBe(true);
        a.expect(pid()).toBeGreaterThan(0);

        const argv = args();
        a.expect(Array.isArray(argv)).toBe(true);
        a.expect(argv.length).toBeGreaterThanOrEqual(1);
        a.expect(typeof argv[0]).toBe("string");

        const origCwd = cwd();
        a.expect(typeof origCwd).toBe("string");
        a.expect(origCwd.length).toBeGreaterThan(0);

        try {
            chDir(rootDir.toString());
            a.expect(realPath(cwd()).equals(realPath(rootDir))).toBe(true);
        } finally {
            chDir(origCwd);
        }
        a.expect(cwd()).toBe(origCwd);

        a.expect(() => chDir("bad\0dir")).toThrow();
        a.expect(() => chDir(rootDir.join("no-such-dir-xyz").toString())).toThrow();

        const uid = getuid();
        const gid = getgid();
        a.expect(Number.isInteger(uid)).toBe(true);
        a.expect(uid).toBeGreaterThanOrEqual(0);
        a.expect(Number.isInteger(gid)).toBe(true);
        a.expect(gid).toBeGreaterThanOrEqual(0);

        // Invalid uid/gid values throw
        a.expect(() => setUid(-1)).toThrow();
        a.expect(() => setUid(NaN)).toThrow();
        a.expect(() => setGid(-1)).toThrow();
        a.expect(() => setGid(NaN)).toThrow();
        // Calling setUid/setGid with current real id succeeds or throws EPERM
        try {
            setUid(uid);
        } catch (err) {
            a.expect(err.code).toBe("EPERM");
        }
        try {
            setGid(gid);
        } catch (err) {
            a.expect(err.code).toBe("EPERM");
        }

        // exit() range checks throw RangeError before exiting
        a.expect(() => exit(-1)).toThrow(RangeError);
        a.expect(() => exit(256)).toThrow(RangeError);
        a.expect(() => exit(1.5)).toThrow(RangeError);
        a.expect(() => exit(NaN)).toThrow(RangeError);

        // Verify actual exit(code) in child process
        const res = Exec(dynaBin, ["-m", "-e", 'import { exit } from "dyna:sys"; exit(7);']);
        a.expect(res.code).toBe(7);
        a.expect(res.signal).toBeNull();
        a.expect(res.timedOut).toBe(false);
    });
});

m.fn("stdioAndAssets", (t) => {
    t.it("exposes stdin/stdout/stderr web streams and embedded asset queries", (a) => {
        const sIn1 = stdin();
        const sIn2 = stdin();
        a.expect(sIn1).toBe(sIn2);
        a.expect(typeof sIn1.getReader).toBe("function");

        const sOut = stdout();
        const sErr = stderr();
        a.expect(typeof sOut.getWriter).toBe("function");
        a.expect(typeof sErr.getWriter).toBe("function");

        // End-to-end stdin/stdout/stderr in child process
        const childCode = [
            'import { stdin, stdout, stderr } from "dyna:sys";',
            "const r = stdin().getReader();",
            "const wOut = stdout().getWriter();",
            "const wErr = stderr().getWriter();",
            'const chunks = [];',
            "while (true) { const { value, done } = await r.read(); if (done) break; chunks.push(value); }",
            "const dec = new TextDecoder();",
            'const msg = chunks.map((c) => dec.decode(c)).join("");',
            'await wOut.write("OUT:" + msg);',
            'await wErr.write("ERR:" + msg);',
            "await wOut.close();",
            "await wErr.close();",
        ].join(" ");
        const res = Exec(dynaBin, ["-m", "-e", childCode], { input: "ping" });
        a.expect(res.code).toBe(0);
        a.expect(res.stdout).toBe("OUT:ping");
        a.expect(res.stderr).toBe("ERR:ping");

        // Embedded assets in non-compiled execution
        a.expect(embeddedAssets()).toEqual([]);
        a.expect(embeddedAsset("missing")).toBeNull();
        a.expect(embeddedAssetText("missing")).toBeNull();
    });
});

// ============================================================================
// Machine, OS, CPU, memory, disk, loopStats, rusage, parStats, native limit
// ============================================================================
m.fn("machineInfo", (t) => {
    t.it("reports platform, arch, uname, hostName, homeDir, cpuInfo, memInfo, loadAvg, uptime, diskUsage", (a) => {
        const plat = platform();
        a.expect(typeof plat).toBe("string");
        a.expect(plat.length).toBeGreaterThan(0);

        const ar = arch();
        a.expect(typeof ar).toBe("string");
        a.expect(ar.length).toBeGreaterThan(0);

        const un = uname();
        a.expect(typeof un.sysname).toBe("string");
        a.expect(typeof un.nodename).toBe("string");
        a.expect(typeof un.release).toBe("string");
        a.expect(typeof un.version).toBe("string");
        a.expect(typeof un.machine).toBe("string");
        a.expect(un.nodename).toBe(hostName());

        a.expect(typeof homeDir()).toBe("string");
        a.expect(homeDir().length).toBeGreaterThan(0);

        const ci = cpuInfo();
        a.expect(typeof ci.model).toBe("string");
        a.expect(ci.threads).toBeGreaterThan(0);
        a.expect(Array.isArray(ci.features)).toBe(true);

        const mi = memInfo();
        a.expect(mi.total).toBeGreaterThan(0);
        a.expect(mi.free).toBeGreaterThanOrEqual(0);
        a.expect(mi.available).toBeGreaterThanOrEqual(0);

        const la = loadAvg();
        a.expect(Array.isArray(la)).toBe(true);
        a.expect(la.length).toBe(3);
        for (const v of la) {
            a.expect(Number.isFinite(v)).toBe(true);
            a.expect(v).toBeGreaterThanOrEqual(0);
        }

        a.expect(uptime()).toBeGreaterThan(0);

        const du = diskUsage(rootDir.toString());
        a.expect(du.total).toBeGreaterThan(0);
        a.expect(du.free).toBeGreaterThanOrEqual(0);
        a.expect(du.available).toBeGreaterThanOrEqual(0);
        a.expect(() => diskUsage("bad\0path")).toThrow();
    });
});

m.fn("runtimeStats", (t) => {
    t.it("reports cpuUsage, threadCpuNow, rusage, parStats, loopStats, memoryUsage, and setNativeMemoryLimit", (a) => {
        const cu = cpuUsage();
        a.expect(Number.isFinite(cu.user)).toBe(true);
        a.expect(Number.isFinite(cu.system)).toBe(true);
        a.expect(cu.user).toBeGreaterThanOrEqual(0);
        a.expect(cu.system).toBeGreaterThanOrEqual(0);

        const t0 = threadCpuNow();
        let acc = 0;
        for (let i = 0; i < 5000; i++) acc += i;
        a.expect(acc).toBeGreaterThan(0);
        const t1 = threadCpuNow();
        a.expect(Number.isFinite(t0)).toBe(true);
        a.expect(t1).toBeGreaterThanOrEqual(t0);

        const ru = rusage();
        a.expect(ru.user).toBeGreaterThanOrEqual(0);
        a.expect(ru.system).toBeGreaterThanOrEqual(0);
        a.expect(ru.maxrss).toBeGreaterThan(0);
        a.expect(typeof ru.minflt).toBe("number");
        a.expect(typeof ru.majflt).toBe("number");
        a.expect(typeof ru.nvcsw).toBe("number");
        a.expect(typeof ru.nivcsw).toBe("number");

        const ps = parStats();
        a.expect(ps.runs).toBeGreaterThanOrEqual(0);
        a.expect(ps.serialRuns).toBeGreaterThanOrEqual(0);
        a.expect(ps.spawned).toBeGreaterThanOrEqual(0);
        a.expect(ps.spawnFailures).toBeGreaterThanOrEqual(0);
        a.expect(ps.live).toBeGreaterThanOrEqual(0);
        a.expect(ps.peak).toBeGreaterThanOrEqual(0);
        a.expect(ps.budget).toBeGreaterThanOrEqual(0);

        const ls = loopStats();
        a.expect(typeof ls.waits).toBe("number");
        a.expect(typeof ls.timers).toBe("number");
        a.expect(typeof ls.fdEvents).toBe("number");
        a.expect(typeof ls.messages).toBe("number");
        a.expect(typeof ls.posts).toBe("number");
        a.expect(typeof ls.signals).toBe("number");
        a.expect(typeof ls.watched).toBe("number");
        a.expect(typeof ls.ioWaits).toBe("number");
        a.expect(typeof ls.ioChanges).toBe("number");

        const mu = memoryUsage();
        a.expect(mu.mallocCount).toBeGreaterThan(0);
        a.expect(mu.mallocSize).toBeGreaterThan(0);
        a.expect(mu.objCount).toBeGreaterThan(0);
        a.expect(mu.peakRss).toBeGreaterThan(0);
        a.expect(mu.nativeSize).toBeGreaterThanOrEqual(0);
        a.expect(mu.nativeLimit).toBeGreaterThanOrEqual(0);

        // Test setNativeMemoryLimit in isolated child process
        const child = Exec(dynaBin, [
            "-m",
            "-e",
            'import { setNativeMemoryLimit, memoryUsage } from "dyna:sys"; setNativeMemoryLimit(64 * 1024 * 1024); print(memoryUsage().nativeLimit); setNativeMemoryLimit(0); print(memoryUsage().nativeLimit);',
        ]);
        a.expect(child.code).toBe(0);
        const linesOut = child.stdout.trim().split("\n");
        a.expect(linesOut).toEqual([String(64 * 1024 * 1024), "0"]);

        a.expect(() => setNativeMemoryLimit(-1)).toThrow();
        a.expect(() => setNativeMemoryLimit(NaN)).toThrow();
    });
});

// ============================================================================
// Which & Exec
// ============================================================================
m.fn("Which", (t) => {
    t.it("resolves executable names on PATH, returns null when absent, and rejects NUL", (a) => {
        const sh = Which("sh");
        a.expect(typeof sh).toBe("string");
        a.expect(sh.endsWith("/sh")).toBe(true);
        a.expect(Which("dyna_nonexistent_cmd_987654")).toBeNull();
        a.expect(() => Which("sh\0bad")).toThrow();
        verify.hostileArgs(a, (x) => Which(x));
    });
});

m.fn("Exec", (t) => {
    t.it("runs subprocesses with cwd, env, extendEnv, input, encoding, timeoutMs, maxBuffer, and option validation", (a) => {
        // Basic utf8 capture
        const r1 = Exec(dynaBin, ["-e", 'print("hello-exec")']);
        a.expect(r1.code).toBe(0);
        a.expect(r1.signal).toBeNull();
        a.expect(r1.timedOut).toBe(false);
        a.expect(r1.stdout).toBe("hello-exec\n");
        a.expect(r1.stderr).toBe("");

        // Bytes encoding
        const rBytes = Exec(dynaBin, ["-e", 'print("abc")'], { encoding: "bytes" });
        a.expect(rBytes.stdout instanceof Uint8Array).toBe(true);
        a.expect(rBytes.stderr instanceof Uint8Array).toBe(true);
        a.expect(dec.decode(rBytes.stdout)).toBe("abc\n");

        // cwd option
        const rCwd = Exec(dynaBin, ["-m", "-e", 'import { cwd } from "dyna:sys"; print(cwd());'], {
            cwd: rootDir.toString(),
        });
        a.expect(rCwd.code).toBe(0);
        a.expect(realPath(rCwd.stdout.trim()).equals(realPath(rootDir))).toBe(true);

        // env replacement vs extendEnv
        const rEnvReplace = Exec(
            dynaBin,
            ["-m", "-e", 'import { env } from "dyna:sys"; print(JSON.stringify(env()));'],
            { env: { ONLY_KEY: "1" }, extendEnv: false }
        );
        a.expect(rEnvReplace.code).toBe(0);
        const parsedReplace = JSON.parse(rEnvReplace.stdout);
        a.expect(parsedReplace.ONLY_KEY).toBe("1");
        a.expect(parsedReplace.PATH).toBeUndefined();

        const rEnvExtend = Exec(
            dynaBin,
            ["-m", "-e", 'import { getEnv } from "dyna:sys"; print(getEnv("ADDED_KEY") + ":" + (getEnv("PATH") ? "hasPath" : "noPath"));'],
            { env: { ADDED_KEY: "yes" }, extendEnv: true }
        );
        a.expect(rEnvExtend.code).toBe(0);
        a.expect(rEnvExtend.stdout.trim()).toBe("yes:hasPath");

        // stdout/stderr ignore
        const rIgn = Exec(dynaBin, ["-e", 'print("hidden"); console.error("err");'], {
            stdout: "ignore",
            stderr: "ignore",
        });
        a.expect(rIgn.code).toBe(0);
        a.expect(rIgn.stdout).toBe("");
        a.expect(rIgn.stderr).toBe("");

        // maxBuffer exceeded throws RangeError
        a.expect(() => Exec(dynaBin, ["-e", 'print("x".repeat(4096))'], { maxBuffer: 100 })).toThrow(RangeError);

        // timeoutMs fires
        const rTimeout = Exec(dynaBin, ["-e", "await sleep(5000);"], { timeoutMs: 80 });
        a.expect(rTimeout.timedOut).toBe(true);
        a.expect(rTimeout.code).toBeNull();

        // Option validation
        a.expect(() => Exec(dynaBin, ["-e", "1"], { input: "x", stdin: "ignore" })).toThrow(TypeError);
        a.expect(() => Exec(dynaBin, ["-e", "1"], { extendEnv: "yes" })).toThrow(TypeError);
        a.expect(() => Exec(dynaBin, ["-e", "1"], { timeoutMs: -1 })).toThrow(RangeError);
        a.expect(() => Exec(dynaBin, ["-e", "1"], { uid: -1 })).toThrow(RangeError);
        a.expect(() => Exec(dynaBin, ["-e", "1"], { gid: -1 })).toThrow(RangeError);
        a.expect(() => Exec(dynaBin, ["-e", "1"], { stdin: 999999 })).toThrow(RangeError);
        a.expect(() => Exec("bad\0cmd")).toThrow();
        a.expect(() => Exec(dynaBin, ["bad\0arg"])).toThrow();
    });
});

// ============================================================================
// Spawn class
// ============================================================================
m.cls("Spawn", (c) => {
    c.fn("streaming", (t) => {
        t.it("streams stdin/stdout/stderr, replays wait(), supports input, cwd, env/extendEnv, and using disposal", async (a) => {
            const echoCode = [
                'import { stdin, stdout, stderr } from "dyna:sys";',
                "const r = stdin().getReader();",
                "const wOut = stdout().getWriter();",
                "const wErr = stderr().getWriter();",
                "while (true) { const { value, done } = await r.read(); if (done) break; await wOut.write(value); }",
                'await wErr.write("done-err");',
                "await wOut.close();",
                "await wErr.close();",
            ].join(" ");

            const p = new Spawn(dynaBin, ["-m", "-e", echoCode], {
                stdin: "pipe",
                stdout: "pipe",
                stderr: "pipe",
                maxPipe: 65536,
            });
            try {
                a.expect(p.pid).toBeGreaterThan(0);
                a.expect(p.closed).toBe(false);

                const writer = p.stdin.getWriter();
                const outP = readAllStream(p.stdout);
                const errP = readAllStream(p.stderr);

                await writer.write("chunk-1:");
                await writer.write(new Uint8Array([65, 66, 67]));
                await writer.close();

                const [outBytes, errBytes, res1] = await Promise.all([outP, errP, p.wait()]);
                a.expect(dec.decode(outBytes)).toBe("chunk-1:ABC");
                a.expect(dec.decode(errBytes)).toBe("done-err");
                a.expect(res1).toEqual({ code: 0, signal: null, timedOut: false });
                a.expect(p.exited).toBe(true);

                // wait() replays after exit
                const res2 = await p.wait();
                a.expect(res2).toEqual(res1);
            } finally {
                p.close();
            }
            a.expect(p.closed).toBe(true);
            a.expect(p.pid).toBe(-1);

            // Spawn with input option + cwd + extendEnv + using
            let disposedRef;
            {
                using p2 = new Spawn(
                    dynaBin,
                    ["-m", "-e", 'import { stdin, cwd, getEnv } from "dyna:sys"; const r = stdin().getReader(); const { value } = await r.read(); print(new TextDecoder().decode(value) + "|" + getEnv("SPAWN_TAG") + "|" + cwd());'],
                    {
                        input: "in-opt",
                        cwd: rootDir.toString(),
                        env: { SPAWN_TAG: "ok" },
                        extendEnv: true,
                        allowPathCwd: false,
                    }
                );
                disposedRef = p2;
                const [bytes, wres] = await Promise.all([readAllStream(p2.stdout), p2.wait()]);
                a.expect(wres.code).toBe(0);
                const parts = dec.decode(bytes).trim().split("|");
                a.expect(parts[0]).toBe("in-opt");
                a.expect(parts[1]).toBe("ok");
                a.expect(realPath(parts[2]).equals(realPath(rootDir))).toBe(true);
            }
            a.expect(disposedRef.closed).toBe(true);
        });
    });

    c.fn("killAndTimeout", (t) => {
        t.it("kills running child by signal name/number, enforces timeoutMs, and validates options", async (a) => {
            // Explicit kill("SIGTERM")
            const p1 = new Spawn(dynaBin, ["-e", "await sleep(5000);"]);
            try {
                const killed = p1.kill("SIGTERM");
                a.expect(killed).toBe(true);
                const r1 = await p1.wait();
                a.expect(r1.code).toBeNull();
                a.expect(r1.signal).toBe("SIGTERM");
                a.expect(r1.timedOut).toBe(false);
                a.expect(p1.kill("SIGKILL")).toBe(false);
            } finally {
                p1.dispose();
            }
            a.expect(p1.closed).toBe(true);

            // Timeout
            const p2 = new Spawn(dynaBin, ["-e", "await sleep(5000);"], { timeoutMs: 80 });
            try {
                const r2 = await p2.wait();
                a.expect(r2.timedOut).toBe(true);
                a.expect(r2.code).toBeNull();
            } finally {
                p2.close();
            }

            // Option validation
            a.expect(() => new Spawn(dynaBin, ["-e", "1"], { input: "x", stdin: "ignore" })).toThrow(TypeError);
            a.expect(() => new Spawn(dynaBin, ["-e", "1"], { timeoutMs: -1 })).toThrow(RangeError);
            a.expect(() => new Spawn(dynaBin, ["-e", "1"], { stdin: 999999 })).toThrow(RangeError);
            a.expect(() => new Spawn("bad\0cmd")).toThrow();
            a.expect(() => new Spawn(dynaBin, ["bad\0arg"])).toThrow();
        });
    });
});

// ============================================================================
// Prototype integrity
// ============================================================================
m.fn("adversarial", (t) => {
    t.it("preserves prototype integrity across dyna:sys operations", (a) => {
        verify.prototypeIntegrity(a, () => {
            a.ok(pid() > 0);
            a.ok(platform().length > 0);
            a.ok(typeof uname().sysname === "string");
            a.ok(Array.isArray(loadAvg()));
        });
    });
});

m.run();
