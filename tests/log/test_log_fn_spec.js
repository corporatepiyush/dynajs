// covers: contract dyna:log.* -- function-level spec for structured Logger, levels, rollover, sinks, and debug
import { describeModule, verify } from "dyna:test";
import { Logger, debug } from "dyna:log";
import { Path, makeTempDir, removeAll, readFile, exists, readDir, stat, lstat, symlink, writeFile } from "dyna:file";
import { exec, args, getEnv, setEnv, unsetEnv } from "dyna:sys";

const m = describeModule("dyna:log");

const LEVELS = ["trace", "debug", "info", "warn", "error", "fatal", "silent"];

// Run before Logger file-sink tests start background dyn_pool threads so fork() in exec() stays single-threaded under macOS ASan.
m.fn("debug", (t) => {
    t.it("returns a callable namespace printer respecting $DEBUG wildcard and negation rules", (a) => {
        const prev = getEnv("DEBUG");
        try {
            setEnv("DEBUG", "");
            const dOff = debug("app:http");
            a.expect(typeof dOff).toBe("function");
            a.expect(dOff("silent message", { k: 1 })).toBeUndefined();

            setEnv("DEBUG", "app:*,-app:secret");
            const dNeg = debug("app:secret");
            a.expect(typeof dNeg).toBe("function");
            a.expect(dNeg("negated")).toBeUndefined();

            setEnv("DEBUG", "-app:*,app:exact");
            const dOff2 = debug("app:other");
            a.expect(dOff2("still off")).toBeUndefined();

            const bin = args()[0] || "./dynajs";
            const active = exec(bin, [
                "-m",
                "-e",
                'import { debug } from "dyna:log"; debug("app:http")("hello-debug"); debug("app:secret")("hidden-debug");',
            ], {
                env: { DEBUG: "app:*,-app:secret" },
                extendEnv: true,
                timeoutMs: 15000,
            });
            a.expect(active.code).toBe(0);
            a.expect(active.stderr).toContain("app:http");
            a.expect(active.stderr).toContain("hello-debug");
            a.expect(active.stderr).not.toContain("hidden-debug");
        } finally {
            if (prev === undefined) unsetEnv("DEBUG");
            else setEnv("DEBUG", prev);
        }

        a.throws(() => debug("bad\0ns"), TypeError);
        verify.hostileArgs(a, (x) => debug(x));
        verify.prototypeIntegrity(a, () => {
            debug("proto:ns");
        });
    });
});

m.cls("Logger", (c) => {
    let dir = "";

    c.beforeAll(() => {
        dir = makeTempDir("dyna-log-fn-spec-");
    });

    c.afterAll(() => {
        if (dir) removeAll(dir);
    });

    c.fn("constructor", (t) => {
        t.it("supports json and text formats, name, base, pid, hostname, and timestamp modes", (a) => {
            const linesEpoch = [];
            const logEpoch = new Logger({
                level: "trace",
                name: "svc",
                timestamp: "epoch",
                base: { env: "test", region: "us" },
                pid: true,
                hostname: true,
                format: "json",
                dest: (line) => linesEpoch.push(line),
            });
            logEpoch.info("started");
            a.expect(linesEpoch).toHaveLength(1);
            const rec = JSON.parse(linesEpoch[0]);
            a.expect(rec.level).toBe("info");
            a.expect(rec.name).toBe("svc");
            a.expect(rec.env).toBe("test");
            a.expect(rec.region).toBe("us");
            a.expect(rec.msg).toBe("started");
            a.expect(typeof rec.time).toBe("number");
            a.expect(typeof rec.pid).toBe("number");
            a.expect(typeof rec.hostname).toBe("string");

            const linesIso = [];
            const logIso = new Logger({
                timestamp: "iso",
                dest: (line) => linesIso.push(line),
            });
            logIso.info("iso-check");
            const recIso = JSON.parse(linesIso[0]);
            a.expect(typeof recIso.time).toBe("string");
            a.expect(recIso.time).toMatch(/^\d{4}-\d{2}-\d{2}T/);

            const linesNoTs = [];
            const logNoTs = new Logger({
                timestamp: false,
                dest: (line) => linesNoTs.push(line),
            });
            logNoTs.info("no-ts");
            const recNoTs = JSON.parse(linesNoTs[0]);
            a.expect(recNoTs.time).toBeUndefined();

            const linesText = [];
            const logText = new Logger({
                format: "text",
                name: "worker",
                timestamp: false,
                dest: (line) => linesText.push(line),
            });
            logText.warn({ code: 42 }, "disk full");
            a.expect(linesText).toHaveLength(1);
            a.expect(linesText[0]).toContain("warn");
            a.expect(linesText[0]).toContain("worker");
            a.expect(linesText[0]).toContain("disk full");
            a.expect(linesText[0]).toContain("code=42");
        });

        t.it("supports deterministic sampling with sample option", (a) => {
            const lines = [];
            const log = new Logger({
                level: "info",
                sample: 3,
                timestamp: false,
                dest: (line) => lines.push(line),
            });
            for (let i = 0; i < 9; i++) {
                log.info("msg-" + i);
            }
            a.expect(lines).toHaveLength(3);

            const filteredLines = [];
            const log2 = new Logger({
                level: "warn",
                sample: 2,
                timestamp: false,
                dest: (line) => filteredLines.push(line),
            });
            log2.debug("skip1");
            log2.debug("skip2");
            log2.warn("w1");
            log2.warn("w2");
            log2.warn("w3");
            log2.warn("w4");
            a.expect(filteredLines).toHaveLength(2);
        });

        t.it("writes to file paths, Path instances, mkdir nested dirs, and rollover with symlink", (a) => {
            const nested = dir + "/nested/sub/app.log";
            const logFile = new Logger({
                dest: nested,
                mkdir: true,
                timestamp: false,
            });
            logFile.info("hello file");
            logFile.flush();
            a.expect(exists(nested)).toBe(true);
            const content = readFile(nested, "utf8");
            a.expect(JSON.parse(content.trim()).msg).toBe("hello file");

            const pathObj = new Path(dir + "/path-obj.log");
            const logPath = new Logger({
                dest: pathObj,
                timestamp: false,
            });
            logPath.info("from path");
            logPath.flush();
            a.expect(JSON.parse(readFile(dir + "/path-obj.log", "utf8").trim()).msg).toBe("from path");

            const rollDir = dir + "/roll";
            const rollDest = rollDir + "/rot.log";
            const logRoll = new Logger({
                dest: rollDest,
                mkdir: true,
                timestamp: false,
                rollover: {
                    size: 120,
                    frequency: "daily",
                    count: 3,
                    symlink: true,
                },
            });
            for (let i = 0; i < 12; i++) {
                logRoll.info({ seq: i, pad: "xxxxxxxxxxxxxxxxxxxx" }, "roll-entry");
            }
            logRoll.flush();
            a.expect(exists(rollDest)).toBe(true);
            const files = readDir(rollDir);
            a.expect(files.length).toBeGreaterThanOrEqual(2);
            const activeContent = readFile(rollDest, "utf8");
            a.expect(activeContent).toContain("roll-entry");

            const rollSizeStrDir = dir + "/roll-str";
            const rollSizeStr = new Logger({
                dest: rollSizeStrDir + "/s.log",
                mkdir: true,
                timestamp: false,
                rollover: { size: "1k", frequency: "hourly", count: 2 },
            });
            rollSizeStr.info("size-str-ok");
            rollSizeStr.flush();
            const strFiles = readDir(rollSizeStrDir);
            a.expect(strFiles.length).toBeGreaterThanOrEqual(1);
            a.expect(readFile(rollSizeStrDir + "/" + strFiles[0].name, "utf8")).toContain("size-str-ok");

            const rollMsDir = dir + "/roll-ms";
            const rollMs = new Logger({
                dest: rollMsDir + "/m.log",
                mkdir: true,
                timestamp: false,
                rollover: { frequency: 60000, count: 2 },
            });
            rollMs.info("freq-ms-ok");
            rollMs.flush();
            const msFiles = readDir(rollMsDir);
            a.expect(msFiles.length).toBeGreaterThanOrEqual(1);
            a.expect(readFile(rollMsDir + "/" + msFiles[0].name, "utf8")).toContain("freq-ms-ok");
        });

        t.it("enforces strict option bags, valid levels, and rejects hostile inputs", (a) => {
            a.throws(() => new Logger({ unknownKey: 1 }), TypeError);
            a.throws(() => new Logger({ dest: dir + "/bad-roll.log", rollover: { bogus: 1 } }), TypeError);
            a.throws(() => new Logger({ rollover: { size: 100 } }), TypeError);
            a.throws(() => new Logger({ level: "verbose" }), RangeError);
            a.throws(() => new Logger({ level: "info\0" }), RangeError);
            a.throws(() => new Logger({ sample: 0 }), TypeError);
            a.throws(() => new Logger({ sample: NaN }), TypeError);
            a.throws(() => new Logger({ buffer: -1 }), RangeError);
            a.throws(() => new Logger({ buffer: 1048577 }), RangeError);
            a.throws(() => new Logger({ format: "xml" }), RangeError);

            verify.hostileArgs(a, (x) => new Logger(x));
            verify.prototypeIntegrity(a, () => {
                const l = new Logger({ dest: () => {} });
                l.info("ok");
            });
        });
    });

    c.fn("levels", (t) => {
        t.it("emits on trace, debug, info, warn, error, fatal according to level threshold", (a) => {
            const methods = ["trace", "debug", "info", "warn", "error", "fatal"];
            for (let i = 0; i < LEVELS.length; i++) {
                const threshold = LEVELS[i];
                const lines = [];
                const log = new Logger({
                    level: threshold,
                    timestamp: false,
                    dest: (line) => lines.push(line),
                });
                for (const mName of methods) {
                    log[mName]("ev-" + mName);
                }
                const expectedCount = threshold === "silent" ? 0 : methods.length - i;
                a.expect(lines).toHaveLength(expectedCount);
                for (let j = 0; j < expectedCount; j++) {
                    const rec = JSON.parse(lines[j]);
                    a.expect(rec.level).toBe(methods[i + j]);
                    a.expect(rec.msg).toBe("ev-" + methods[i + j]);
                }
            }
        });

        t.it("supports all 4 call shapes and drops frame-colliding field keys", (a) => {
            const lines = [];
            const log = new Logger({
                level: "trace",
                name: "shapes",
                timestamp: false,
                dest: (line) => lines.push(line),
            });

            log.info("shape-1");
            log.info({ user: "alice", time: "fake", level: "fake", name: "fake", msg: "fake" }, "shape-2");
            log.error(new TypeError("bad input"), "shape-3");
            log.fatal(new RangeError("overflow"), { reqId: "r-1", err: "fake" }, "shape-4");

            a.expect(lines).toHaveLength(4);

            const r1 = JSON.parse(lines[0]);
            a.expect(r1.msg).toBe("shape-1");

            const r2 = JSON.parse(lines[1]);
            a.expect(r2.user).toBe("alice");
            a.expect(r2.level).toBe("info");
            a.expect(r2.name).toBe("shapes");
            a.expect(r2.msg).toBe("shape-2");

            const r3 = JSON.parse(lines[2]);
            a.expect(r3.msg).toBe("shape-3");
            a.expect(r3.err).toBeDefined();
            a.expect(r3.err.type).toBe("TypeError");
            a.expect(r3.err.message).toBe("bad input");

            const r4 = JSON.parse(lines[3]);
            a.expect(r4.msg).toBe("shape-4");
            a.expect(r4.reqId).toBe("r-1");
            a.expect(r4.err.type).toBe("RangeError");
            a.expect(r4.err.message).toBe("overflow");
        });

        t.it("escapes control characters in JSON and text output to prevent log line forging", (a) => {
            const jsonLines = [];
            const jLog = new Logger({
                format: "json",
                timestamp: false,
                dest: (line) => jsonLines.push(line),
            });
            jLog.info({ note: "line1\n{\"level\":\"fatal\",\"msg\":\"forged\"}\r\x1b[31m" }, "hello\nworld");
            a.expect(jsonLines).toHaveLength(1);
            a.expect(jsonLines[0].trim()).not.toContain("\n");
            a.expect(jsonLines[0].trim()).not.toContain("\r");
            const parsed = JSON.parse(jsonLines[0]);
            a.expect(parsed.msg).toBe("hello\nworld");

            const textLines = [];
            const tLog = new Logger({
                format: "text",
                timestamp: false,
                dest: (line) => textLines.push(line),
            });
            tLog.info({ k: "a\nb\rc\x1b" }, "top\nforged");
            a.expect(textLines).toHaveLength(1);
            const stripped = textLines[0].replace(/\n$/, "");
            a.expect(stripped).not.toContain("\n");
            a.expect(stripped).not.toContain("\r");
        });

        t.it("handles hostile arguments and preserves prototype integrity on emit methods", (a) => {
            const log = new Logger({ level: "trace", timestamp: false, dest: () => {} });
            verify.prototypeIntegrity(a, () => {
                log.trace("t");
                log.debug("d");
                log.info("i");
                log.warn("w");
                log.error("e");
                log.fatal("f");
            });
            const throwingLines = [];
            const safeLog = new Logger({ level: "trace", timestamp: false, dest: (line) => throwingLines.push(line) });
            const throwingObj = {
                get bad() {
                    throw new Error("boom");
                },
            };
            safeLog.info(throwingObj, "safe-msg");
            a.expect(throwingLines).toHaveLength(1);
            a.expect(JSON.parse(throwingLines[0]).msg).toBe("safe-msg");
        });
    });

    c.fn("child", (t) => {
        t.it("derives child loggers with merged fields, shared destination, and independent level", (a) => {
            const lines = [];
            const parent = new Logger({
                level: "info",
                name: "app",
                base: { svc: "api" },
                timestamp: false,
                dest: (line) => lines.push(line),
            });

            const c1 = parent.child({ reqId: "req-1" });
            const c2 = c1.child({ userId: 7 }, { level: "debug" });

            parent.debug("p-skip");
            c1.debug("c1-skip");
            c1.info("c1-ok");
            c2.debug("c2-ok");

            a.expect(lines).toHaveLength(2);
            const r1 = JSON.parse(lines[0]);
            a.expect(r1.svc).toBe("api");
            a.expect(r1.reqId).toBe("req-1");
            a.expect(r1.userId).toBeUndefined();
            a.expect(r1.msg).toBe("c1-ok");

            const r2 = JSON.parse(lines[1]);
            a.expect(r2.svc).toBe("api");
            a.expect(r2.reqId).toBe("req-1");
            a.expect(r2.userId).toBe(7);
            a.expect(r2.level).toBe("debug");
            a.expect(r2.msg).toBe("c2-ok");
        });

        t.it("rejects non-plain fields, unknown opts keys, invalid level, and hostile args", (a) => {
            const parent = new Logger({ dest: () => {} });
            a.throws(() => parent.child(null), TypeError);
            a.throws(() => parent.child("str"), TypeError);
            a.throws(() => parent.child([1, 2]), TypeError);
            a.throws(() => parent.child({}, { bogus: 1 }), TypeError);
            a.throws(() => parent.child({}, { level: "nope" }), RangeError);
            a.throws(() => parent.child({}, { level: "info\0" }), RangeError);

            verify.hostileArgs(a, (x) => parent.child(x));
            verify.hostileArgs(a, (x) => parent.child({}, x));
            verify.prototypeIntegrity(a, () => {
                const ch = parent.child({ a: 1 });
                ch.info("ok");
            });
        });
    });

    c.fn("enabled", (t) => {
        t.it("returns true iff level meets or exceeds current threshold and rejects invalid levels", (a) => {
            const log = new Logger({ level: "warn", dest: () => {} });
            a.expect(log.enabled("trace")).toBe(false);
            a.expect(log.enabled("debug")).toBe(false);
            a.expect(log.enabled("info")).toBe(false);
            a.expect(log.enabled("warn")).toBe(true);
            a.expect(log.enabled("error")).toBe(true);
            a.expect(log.enabled("fatal")).toBe(true);

            log.level = "silent";
            a.expect(log.enabled("fatal")).toBe(false);

            a.throws(() => log.enabled("unknown"), RangeError);
            a.throws(() => log.enabled("info\0"), RangeError);
            verify.hostileArgs(a, (x) => log.enabled(x));
            verify.prototypeIntegrity(a, () => {
                log.enabled("info");
            });
        });
    });

    c.fn("level", (t) => {
        t.it("gets and sets level dynamically and rejects invalid levels", (a) => {
            const lines = [];
            const log = new Logger({ level: "error", timestamp: false, dest: (line) => lines.push(line) });
            a.expect(log.level).toBe("error");
            log.info("hidden");
            a.expect(lines).toHaveLength(0);

            log.level = "info";
            a.expect(log.level).toBe("info");
            log.info("visible");
            a.expect(lines).toHaveLength(1);

            a.throws(() => {
                log.level = "invalid";
            }, RangeError);
            a.throws(() => {
                log.level = "warn\0";
            }, RangeError);
            a.expect(log.level).toBe("info");
        });
    });

    c.fn("flush", (t) => {
        t.it("flushes buffered file output to disk and is a no-op on custom sinks", (a) => {
            const bufPath = dir + "/buffered.log";
            const log = new Logger({
                dest: bufPath,
                buffer: 4096,
                timestamp: false,
            });
            log.info("buffered-1");
            log.info("buffered-2");
            log.flush();

            const raw = readFile(bufPath, "utf8").trim().split("\n");
            a.expect(raw).toHaveLength(2);
            a.expect(JSON.parse(raw[0]).msg).toBe("buffered-1");
            a.expect(JSON.parse(raw[1]).msg).toBe("buffered-2");

            const sinkLog = new Logger({ dest: () => {} });
            sinkLog.flush();

            const boolBufPath = dir + "/buffered-bool.log";
            const logBool = new Logger({
                dest: boolBufPath,
                buffer: true,
                timestamp: false,
            });
            logBool.info("default-64k-buf");
            logBool.flush();
            a.expect(readFile(boolBufPath, "utf8")).toContain("default-64k-buf");

            const defBufPath = dir + "/default-buffered.log";
            const logDef = new Logger({
                dest: defBufPath,
                timestamp: false,
            });
            logDef.info("buffered-by-default");
            a.expect(readFile(defBufPath, "utf8")).toBe("");
            logDef.flush();
            a.expect(readFile(defBufPath, "utf8")).toContain("buffered-by-default");

            const unbufPath = dir + "/unbuffered-false.log";
            const logUnbuf = new Logger({
                dest: unbufPath,
                buffer: false,
                timestamp: false,
            });
            logUnbuf.info("immediate-write");
            a.expect(readFile(unbufPath, "utf8")).toContain("immediate-write");

            const burstPath = dir + "/burst-ordered.log";
            const logBurst = new Logger({
                dest: burstPath,
                timestamp: false,
            });
            const burstN = 1200;
            const pad = "a".repeat(120);
            for (let i = 0; i < burstN; i++) {
                logBurst.info({ seq: i, pad }, "burst");
            }
            logBurst.flush();
            const burstLines = readFile(burstPath, "utf8").trim().split("\n");
            a.expect(burstLines).toHaveLength(burstN);
            for (let i = 0; i < burstN; i++) {
                const rec = JSON.parse(burstLines[i]);
                a.expect(rec.seq).toBe(i);
            }

            const rotDir = dir + "/async-rot";
            const rotDest = rotDir + "/svc.log";
            const logRot = new Logger({
                dest: rotDest,
                mkdir: true,
                timestamp: false,
                rollover: { size: 512, count: 5, symlink: true },
            });
            for (let i = 0; i < 60; i++) {
                logRot.info({ seq: i, pad: "z".repeat(80) }, "rot-async");
            }
            logRot.flush();
            const rotEntries = readDir(rotDir).map((e) => e.name);
            a.expect(rotEntries.some((nm) => nm.endsWith(".lnk"))).toBe(false);
            a.expect(lstat(rotDest).isSymlink).toBe(true);
            const rotDirStat = stat(rotDir);
            a.expect(rotDirStat.mode & 0o027).toBe(0);

            const symTarget = dir + "/symlink-target.txt";
            const symDest = dir + "/symlink-dest.log";
            writeFile(symTarget, "do-not-clobber\n");
            symlink(symTarget, symDest);
            a.throws(() => new Logger({ dest: symDest }), RangeError);
            a.expect(readFile(symTarget, "utf8")).toBe("do-not-clobber\n");

            verify.prototypeIntegrity(a, () => {
                log.flush();
            });
        });
    });
});

m.run();
