// covers: integration c:src/dyna-compile.c c:src/dyna-cli.c c:src/modules/sys/sys-module.c -- single-executable script bundling (dynajs compile), --asset embedding, --core/--runtime target selection, and SHA-256 module lockfiles (--lockfile / --lockfile-write)
// Oracle: compiled standalone binaries execute with original CLI args, exit codes, multi-file ES module graphs, and embedded assets after source deletion; --core produces a smaller runnable binary; invalid asset keys, duplicate keys, already-bundled targets, and tampered bundles fail closed before evaluation.
import { suite } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { Path, makeTempDir, removeAll, writeFile, readFile, readBytes, makeDir, rename, stat, symlink, copyFile } from "dyna:file";
import * as hash from "dyna:hash";

const t = suite("cli-compile");
const rawBin = sys.getEnv("DYNAJS") || "./dynajs";
const BIN = rawBin.startsWith("/") ? rawBin : Path.cwd().join(rawBin).toString();
const root = makeTempDir("cli_compile_").toString();
t.after(() => removeAll(root));

const dec = new TextDecoder();
const asStr = (v) => (v instanceof Uint8Array ? dec.decode(v) : String(v || ""));

t.test("single-file script compiles and runs standalone with args and exit code", (a) => {
    const src = root + "/single.js";
    const out = root + "/single_bin";
    writeFile(src, `
import * as sys from "dyna:sys";
console.log("ARGS:" + JSON.stringify(scriptArgs.slice(1)));
const code = scriptArgs[1] === "exit42" ? 42 : 0;
if (code !== 0) sys.exit(code);
`);
    const c = sys.exec(BIN, ["compile", src, "-o", out], { timeoutMs: 60000 });
    a.eq(c.code, 0, "compile failed: " + asStr(c.stderr));

    const r1 = sys.exec(out, ["alpha", "beta", "123"], { timeoutMs: 60000 });
    a.eq(r1.code, 0, "standalone run failed: " + asStr(r1.stderr));
    a.eq(asStr(r1.stdout).trim(), 'ARGS:["alpha","beta","123"]');

    const r2 = sys.exec(out, ["exit42"], { timeoutMs: 60000 });
    a.eq(r2.code, 42, "standalone exit code mismatch");
});

t.test("default output name derives from entry basename without .js/.mjs", (a) => {
    const dir = root + "/defout";
    makeDir(dir);
    writeFile(dir + "/hello_app.mjs", `console.log("DEFAULT_OK");\n`);
    const c = sys.exec(BIN, ["compile", "hello_app.mjs"], { cwd: dir, timeoutMs: 60000 });
    a.eq(c.code, 0, "compile default out failed: " + asStr(c.stderr));

    const r = sys.exec(dir + "/hello_app", [], { cwd: root, timeoutMs: 60000 });
    a.eq(r.code, 0, "default out binary failed: " + asStr(r.stderr));
    a.eq(asStr(r.stdout).trim(), "DEFAULT_OK");
});

t.test("multi-file ES module graph with import-map and dyna:* runs after moving binary and deleting sources", (a) => {
    const appDir = root + "/multi_app";
    const runDir = root + "/isolated_run";
    makeDir(appDir);
    makeDir(appDir + "/lib");
    makeDir(appDir + "/lib/sub");
    makeDir(runDir);

    writeFile(appDir + "/lib/sub/fmt.js", `
export function tag(label, val) {
    return "[" + label + ":" + val + "]";
}
`);
    writeFile(appDir + "/lib/util.js", `
import { tag } from "./sub/fmt.js";
export function greet(who) {
    return tag("HI", who.toUpperCase());
}
`);
    writeFile(appDir + "/mapped.js", `
export const MAGIC = 1337;
`);
    writeFile(appDir + "/importmap.json", JSON.stringify({
        imports: { "my-magic": "./mapped.js" }
    }));
    writeFile(appDir + "/entry.js", `
import { greet } from "./lib/util.js";
import { MAGIC } from "my-magic";
import * as hash from "dyna:hash";
import * as json from "dyna:json";

const obj = { greeting: greet(scriptArgs[1] || "world"), magic: MAGIC };
const patched = json.Pointer.set(obj, "/ok", true);
const digest = hash.sha256Hex("dynabundle");
console.log(JSON.stringify({ patched, digest }));
`);

    const built = appDir + "/multi_bin";
    const c = sys.exec(BIN, ["compile", "--import-map", appDir + "/importmap.json", "-o", built, appDir + "/entry.js"], { timeoutMs: 60000 });
    a.eq(c.code, 0, "multi-file compile failed: " + asStr(c.stderr));

    const moved = runDir + "/multi_bin";
    rename(built, moved);
    removeAll(appDir);

    const r = sys.exec(moved, ["dyna"], { cwd: runDir, timeoutMs: 60000 });
    a.eq(r.code, 0, "moved standalone binary failed: " + asStr(r.stderr));
    const parsed = JSON.parse(asStr(r.stdout).trim());
    a.eq(parsed.patched.greeting, "[HI:DYNA]");
    a.eq(parsed.patched.magic, 1337);
    a.eq(parsed.patched.ok, true);
    a.eq(parsed.digest, hash.sha256Hex("dynabundle"));
});

t.test("tampered standalone binary fails SHA-256 verification", (a) => {
    const src = root + "/tamper.js";
    const out = root + "/tamper_bin";
    writeFile(src, `console.log("SHOULD_NOT_RUN");\n`);
    const c = sys.exec(BIN, ["compile", src, "-o", out], { timeoutMs: 60000 });
    a.eq(c.code, 0, "compile failed: " + asStr(c.stderr));

    const bytes = new Uint8Array(readBytes(out));
    bytes[bytes.length - 64] ^= 0xff;
    writeFile(out, bytes);

    const r = sys.exec(out, [], { timeoutMs: 60000 });
    a.ok(r.code !== 0, "tampered binary should fail");
    a.ok(!asStr(r.stdout).includes("SHOULD_NOT_RUN"), "tampered binary must not execute payload");
    a.ok(asStr(r.stderr).includes("SHA-256"), "stderr should mention SHA-256: " + asStr(r.stderr));
});

t.test("lockfile-write and lockfile verify matching modules and reject tampered or missing modules", (a) => {
    const dir = root + "/lock_app";
    makeDir(dir);
    makeDir(dir + "/mod");

    const entry = dir + "/main.js";
    const helper = dir + "/mod/helper.js";
    const extra = dir + "/mod/extra.js";
    const lock = dir + "/dyna.lock";

    writeFile(helper, `export const VALUE = "clean";\n`);
    writeFile(extra, `export const EXTRA = "untracked";\n`);
    writeFile(entry, `
import { VALUE } from "./mod/helper.js";
console.log("LOCK:" + VALUE);
`);

    const w = sys.exec(BIN, ["--lockfile-write", lock, entry], { cwd: dir, timeoutMs: 60000 });
    a.eq(w.code, 0, "lockfile-write failed: " + asStr(w.stderr));
    a.eq(asStr(w.stdout).trim(), "LOCK:clean");

    const lockText = readFile(lock);
    a.ok(lockText.includes("./main.js\tsha256:"), "lockfile should record ./main.js: " + lockText);
    a.ok(lockText.includes("./mod/helper.js\tsha256:"), "lockfile should record ./mod/helper.js: " + lockText);

    const v1 = sys.exec(BIN, ["--lockfile", lock, entry], { cwd: dir, timeoutMs: 60000 });
    a.eq(v1.code, 0, "lockfile verify failed on clean files: " + asStr(v1.stderr));
    a.eq(asStr(v1.stdout).trim(), "LOCK:clean");

    writeFile(helper, `export const VALUE = "tampered";\n`);
    const v2 = sys.exec(BIN, ["--lockfile", lock, entry], { cwd: dir, timeoutMs: 60000 });
    a.ok(v2.code !== 0, "tampered helper must be rejected");
    a.ok(!asStr(v2.stdout).includes("LOCK:tampered"), "tampered helper must not execute");
    a.ok(asStr(v2.stderr).includes("SHA-256 mismatch"), "stderr should mention mismatch: " + asStr(v2.stderr));

    writeFile(helper, `export const VALUE = "clean";\n`);
    writeFile(entry, `
import { VALUE } from "./mod/helper.js";
console.log("ENTRY_TAMPERED:" + VALUE);
`);
    const v3 = sys.exec(BIN, ["--lockfile", lock, entry], { cwd: dir, timeoutMs: 60000 });
    a.ok(v3.code !== 0, "tampered entry must be rejected");
    a.ok(!asStr(v3.stdout).includes("ENTRY_TAMPERED"), "tampered entry must not execute");

    const both = sys.exec(BIN, ["--lockfile", lock, "--lockfile-write", lock, entry], { cwd: dir, timeoutMs: 60000 });
    a.eq(both.code, 2, "passing both --lockfile and --lockfile-write must exit 2");
});

t.test("compile rejects JS-expression .json module and preserves __proto__ in valid JSON", (a) => {
    const dir = root + "/json_check";
    makeDir(dir);

    writeFile(dir + "/bad.json", `(() => { console.log("PWNED"); return { a: 1 }; })()\n`);
    writeFile(dir + "/bad_entry.js", `
import data from "./bad.json" with { type: "json" };
console.log(JSON.stringify(data));
`);
    const badBin = dir + "/bad_bin";
    const badRes = sys.exec(BIN, ["compile", dir + "/bad_entry.js", "-o", badBin], { timeoutMs: 60000 });
    a.ok(badRes.code !== 0, "JS expression in .json must be rejected by compile");
    a.ok(!asStr(badRes.stdout).includes("PWNED"), "JS expression in .json must not execute");

    writeFile(dir + "/good.json", `{"__proto__":{"polluted":true},"ok":42}\n`);
    writeFile(dir + "/good_entry.js", `
import data from "./good.json" with { type: "json" };
console.log(JSON.stringify({
    hasOwnProto: Object.prototype.hasOwnProperty.call(data, "__proto__"),
    protoOwnVal: data["__proto__"].polluted,
    pollutedOnObj: data.polluted === undefined,
    protoUnchanged: Object.getPrototypeOf(data) === Object.prototype,
    ok: data.ok
}));
`);
    const goodBin = dir + "/good_bin";
    const goodCompile = sys.exec(BIN, ["compile", dir + "/good_entry.js", "-o", goodBin], { timeoutMs: 60000 });
    a.eq(goodCompile.code, 0, "valid .json compile failed: " + asStr(goodCompile.stderr));

    const run = sys.exec(goodBin, [], { timeoutMs: 60000 });
    a.eq(run.code, 0, "valid .json standalone run failed: " + asStr(run.stderr));
    const parsed = JSON.parse(asStr(run.stdout).trim());
    a.eq(parsed.hasOwnProto, true);
    a.eq(parsed.protoOwnVal, true);
    a.eq(parsed.pollutedOnObj, true);
    a.eq(parsed.protoUnchanged, true);
    a.eq(parsed.ok, 42);
});

t.test("import-map bare specifiers in separate directories import ./utils.js without colliding", (a) => {
    const appDir = root + "/bare_collision";
    const runDir = root + "/bare_collision_run";
    makeDir(appDir);
    makeDir(appDir + "/pkgA");
    makeDir(appDir + "/pkgB");
    makeDir(runDir);

    writeFile(appDir + "/pkgA/utils.js", `export const NAME = "FROM_A";\n`);
    writeFile(appDir + "/pkgA/index.js", `
import { NAME } from "./utils.js";
export const labelA = "pkgA:" + NAME;
`);
    writeFile(appDir + "/pkgB/utils.js", `export const NAME = "FROM_B";\n`);
    writeFile(appDir + "/pkgB/index.js", `
import { NAME } from "./utils.js";
export const labelB = "pkgB:" + NAME;
`);
    writeFile(appDir + "/importmap.json", JSON.stringify({
        imports: {
            pkgA: "./pkgA/index.js",
            pkgB: "./pkgB/index.js"
        }
    }));
    writeFile(appDir + "/entry.js", `
import { labelA } from "pkgA";
import { labelB } from "pkgB";
console.log(JSON.stringify({ labelA, labelB }));
`);

    const built = appDir + "/bare_bin";
    const c = sys.exec(BIN, [
        "compile",
        "--import-map", appDir + "/importmap.json",
        "-o", built,
        appDir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.eq(c.code, 0, "bare-specifier compile failed: " + asStr(c.stderr));

    const moved = runDir + "/bare_bin";
    rename(built, moved);
    removeAll(appDir);

    const r = sys.exec(moved, [], { cwd: runDir, timeoutMs: 60000 });
    a.eq(r.code, 0, "bare-specifier standalone run failed: " + asStr(r.stderr));
    const parsed = JSON.parse(asStr(r.stdout).trim());
    a.eq(parsed.labelA, "pkgA:FROM_A");
    a.eq(parsed.labelB, "pkgB:FROM_B");
});

t.test("non-bundled runtime returns empty embeddedAssets and null lookups, and rejects NUL/hostile names", (a) => {
    a.eq(JSON.stringify(sys.embeddedAssets()), "[]");
    a.eq(sys.embeddedAsset("missing.txt"), null);
    a.eq(sys.embeddedAssetText("missing.txt"), null);
    a.throws(() => sys.embeddedAsset(), TypeError);
    a.throws(() => sys.embeddedAssetText(), TypeError);
    a.throws(() => sys.embeddedAsset("bad\0key"), TypeError);
    a.throws(() => sys.embeddedAssetText("bad\0key"), TypeError);
    a.throws(() => sys.embeddedAsset({ toString() { throw new RangeError("boom"); } }), RangeError);
    a.throws(() => sys.embeddedAssetText({ toString() { throw new RangeError("boom"); } }), RangeError);
});

t.test("compile --asset embeds single files, aliases, binary/UTF-8/empty data, and isolates Uint8Array mutations", (a) => {
    const appDir = root + "/assets_single";
    const runDir = root + "/assets_single_run";
    makeDir(appDir);
    makeDir(runDir);

    const binBytes = new Uint8Array([0, 1, 2, 127, 128, 254, 255]);
    writeFile(appDir + "/hello.txt", "héllo 🚀 dyna\n");
    writeFile(appDir + "/raw.bin", binBytes);
    writeFile(appDir + "/empty.dat", new Uint8Array(0));
    writeFile(appDir + "/entry.js", `
import * as sys from "dyna:sys";

const list = sys.embeddedAssets();
const text = sys.embeddedAssetText("hello.txt");
const raw1 = sys.embeddedAsset("data/raw.bin");
raw1[0] = 99;
raw1[6] = 42;
const raw2 = sys.embeddedAsset("data/raw.bin");
const empty = sys.embeddedAsset("empty.dat");
const emptyTxt = sys.embeddedAssetText("empty.dat");
const missing = sys.embeddedAsset("does-not-exist");
const missingTxt = sys.embeddedAssetText("does-not-exist");

console.log(JSON.stringify({
    list,
    text,
    raw1: Array.from(raw1),
    raw2: Array.from(raw2),
    emptyLen: empty ? empty.length : -1,
    emptyTxt,
    missing,
    missingTxt
}));
`);

    const built = appDir + "/asset_bin";
    const c = sys.exec(BIN, [
        "compile",
        "--asset", "./hello.txt",
        "--asset", "data/raw.bin=" + appDir + "/raw.bin",
        "--asset=empty.dat=" + appDir + "/empty.dat",
        "-o", built,
        "entry.js"
    ], { cwd: appDir, timeoutMs: 60000 });
    a.eq(c.code, 0, "asset compile failed: " + asStr(c.stderr));

    const moved = runDir + "/asset_bin";
    rename(built, moved);
    removeAll(appDir);

    const r = sys.exec(moved, [], { cwd: runDir, timeoutMs: 60000 });
    a.eq(r.code, 0, "asset binary run failed: " + asStr(r.stderr));
    const parsed = JSON.parse(asStr(r.stdout).trim());
    a.eq(JSON.stringify(parsed.list), JSON.stringify(["data/raw.bin", "empty.dat", "hello.txt"]));
    a.eq(parsed.text, "héllo 🚀 dyna\n");
    a.eq(JSON.stringify(parsed.raw1), JSON.stringify([99, 1, 2, 127, 128, 254, 42]));
    a.eq(JSON.stringify(parsed.raw2), JSON.stringify([0, 1, 2, 127, 128, 254, 255]));
    a.eq(parsed.emptyLen, 0);
    a.eq(parsed.emptyTxt, "");
    a.eq(parsed.missing, null);
    a.eq(parsed.missingTxt, null);
});

t.test("compile --asset walks directories recursively and skips symlinks", (a) => {
    const appDir = root + "/assets_dir";
    const runDir = root + "/assets_dir_run";
    makeDir(appDir);
    makeDir(appDir + "/static");
    makeDir(appDir + "/static/nested");
    makeDir(runDir);

    writeFile(appDir + "/outside.txt", "SECRET_OUTSIDE");
    writeFile(appDir + "/static/a.txt", "alpha");
    writeFile(appDir + "/static/nested/b.txt", "beta");
    symlink(appDir + "/outside.txt", appDir + "/static/escape.txt");
    writeFile(appDir + "/entry.js", `
import * as sys from "dyna:sys";
console.log(JSON.stringify({
    keys: sys.embeddedAssets(),
    a: sys.embeddedAssetText("pub/a.txt"),
    b: sys.embeddedAssetText("pub/nested/b.txt"),
    esc: sys.embeddedAssetText("pub/escape.txt")
}));
`);

    const built = appDir + "/dir_bin";
    const c = sys.exec(BIN, [
        "compile",
        "--asset", "pub/=" + appDir + "/static",
        "-o", built,
        appDir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.eq(c.code, 0, "dir asset compile failed: " + asStr(c.stderr));

    const moved = runDir + "/dir_bin";
    rename(built, moved);
    removeAll(appDir);

    const r = sys.exec(moved, [], { cwd: runDir, timeoutMs: 60000 });
    a.eq(r.code, 0, "dir asset run failed: " + asStr(r.stderr));
    const parsed = JSON.parse(asStr(r.stdout).trim());
    a.eq(JSON.stringify(parsed.keys), JSON.stringify(["pub/a.txt", "pub/nested/b.txt"]));
    a.eq(parsed.a, "alpha");
    a.eq(parsed.b, "beta");
    a.eq(parsed.esc, null);
});

t.test("compile rejects duplicate asset keys, traversal segments, and leading slashes", (a) => {
    const dir = root + "/assets_bad";
    makeDir(dir);
    writeFile(dir + "/a.txt", "a");
    writeFile(dir + "/b.txt", "b");
    writeFile(dir + "/entry.js", `console.log("ok");\n`);

    const dup = sys.exec(BIN, [
        "compile",
        "--asset", "same=" + dir + "/a.txt",
        "--asset", "same=" + dir + "/b.txt",
        "-o", dir + "/out_dup",
        dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.ok(dup.code !== 0, "duplicate asset key must fail");
    a.ok(asStr(dup.stderr).includes("duplicate"), "stderr should mention duplicate: " + asStr(dup.stderr));

    const trav1 = sys.exec(BIN, [
        "compile",
        "--asset", "../evil=" + dir + "/a.txt",
        "-o", dir + "/out_trav1",
        dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.ok(trav1.code !== 0, ".. traversal key must fail");
    a.ok(asStr(trav1.stderr).includes(".."), "stderr should mention ..: " + asStr(trav1.stderr));

    const trav2 = sys.exec(BIN, [
        "compile",
        "--asset", "foo/../bar=" + dir + "/a.txt",
        "-o", dir + "/out_trav2",
        dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.ok(trav2.code !== 0, "inner .. traversal key must fail");

    const abs = sys.exec(BIN, [
        "compile",
        "--asset", "/abs/key=" + dir + "/a.txt",
        "-o", dir + "/out_abs",
        dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.ok(abs.code !== 0, "leading / asset key must fail");
    a.ok(asStr(abs.stderr).includes("'/'"), "stderr should mention '/': " + asStr(abs.stderr));
});

t.test("compile --runtime and --core target selection, validation, and smaller core binary", (a) => {
    const dir = root + "/target_rt";
    makeDir(dir);
    writeFile(dir + "/msg.txt", "CORE_ASSET_OK");
    writeFile(dir + "/not_exec.txt", "plain file");
    writeFile(dir + "/entry.js", `
import * as sys from "dyna:sys";
console.log("RT:" + sys.embeddedAssetText("msg.txt"));
`);

    const both = sys.exec(BIN, [
        "compile", "--core", "--runtime", BIN, "-o", dir + "/both_out", dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.eq(both.code, 2, "--core combined with --runtime must exit 2");

    const nonExec = sys.exec(BIN, [
        "compile", "--runtime", dir + "/not_exec.txt", "-o", dir + "/ne_out", dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.ok(nonExec.code !== 0, "non-executable --runtime must fail");

    const dirTarget = sys.exec(BIN, [
        "compile", "--runtime", dir, "-o", dir + "/dir_out", dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.ok(dirTarget.code !== 0, "directory --runtime must fail");

    const fullOut = dir + "/full_out";
    const cFull = sys.exec(BIN, [
        "compile", "--runtime", BIN, "--asset", "msg.txt=" + dir + "/msg.txt", "-o", fullOut, dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.eq(cFull.code, 0, "--runtime compile failed: " + asStr(cFull.stderr));

    const rFull = sys.exec(fullOut, [], { timeoutMs: 60000 });
    a.eq(rFull.code, 0, "--runtime binary failed: " + asStr(rFull.stderr));
    a.eq(asStr(rFull.stdout).trim(), "RT:CORE_ASSET_OK");

    const rebundle = sys.exec(BIN, [
        "compile", "--runtime", fullOut, "-o", dir + "/rebundle_out", dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.ok(rebundle.code !== 0, "already-bundled --runtime must be refused");
    a.ok(asStr(rebundle.stderr).includes("already contains"), "stderr should explain already-bundled: " + asStr(rebundle.stderr));

    const coreOut = dir + "/core_out";
    const coreEnv = { PATH: Path.cwd().toString() + ":" + (sys.getEnv("PATH") || "") };
    let hasCore = !!sys.which("dynajs-core");
    if (!hasCore) { try { stat(BIN.replace(/\/[^/]+$/, "/dynajs-core")); hasCore = true; } catch {} }
    if (!hasCore) { try { stat(Path.cwd().toString() + "/dynajs-core"); hasCore = true; } catch {} }
    const cCore = sys.exec(BIN, [
        "compile", "--core", "--asset", "msg.txt=" + dir + "/msg.txt", "-o", coreOut, dir + "/entry.js"
    ], { env: coreEnv, extendEnv: true, timeoutMs: 60000 });
    if (hasCore) {
        a.eq(cCore.code, 0, "--core compile failed: " + asStr(cCore.stderr));

        const rCore = sys.exec(coreOut, [], { timeoutMs: 60000 });
        a.eq(rCore.code, 0, "--core binary failed: " + asStr(rCore.stderr));
        a.eq(asStr(rCore.stdout).trim(), "RT:CORE_ASSET_OK");

        const fullSize = stat(fullOut).size;
        const coreSize = stat(coreOut).size;
        a.ok(coreSize < fullSize, `expected --core binary (${coreSize}) < full binary (${fullSize})`);
    } else {
        a.ok(cCore.code !== 0, "--core must fail cleanly when dynajs-core is absent");
        a.ok(asStr(cCore.stderr).includes("dynajs-core"), "stderr should mention dynajs-core: " + asStr(cCore.stderr));
    }
});

t.test("--core does not pick up rogue ./dynajs-core from CWD or empty PATH entries", (a) => {
    const dir = root + "/core_hijack";
    const binDir = dir + "/isolated_bin";
    const cwdDir = dir + "/attacker_cwd";
    makeDir(dir);
    makeDir(binDir);
    makeDir(cwdDir);

    const isolatedBin = binDir + "/dynajs";
    copyFile(BIN, isolatedBin);
    writeFile(cwdDir + "/dynajs-core", "#!/bin/sh\necho HIJACKED\n");
    sys.exec("/bin/chmod", ["+x", cwdDir + "/dynajs-core"], { timeoutMs: 10000 });
    writeFile(cwdDir + "/entry.js", `console.log("ok");\n`);

    const c = sys.exec(isolatedBin, [
        "compile", "--core", "-o", cwdDir + "/out", cwdDir + "/entry.js"
    ], {
        cwd: cwdDir,
        env: { PATH: ":/usr/bin:/bin:" },
        timeoutMs: 60000
    });
    a.ok(c.code !== 0, "--core must not use CWD dynajs-core or empty PATH segments");
    a.ok(asStr(c.stderr).includes("cannot locate dynajs-core"), "unexpected stderr: " + asStr(c.stderr));
});

t.test("compile rejects malformed --asset specs, backslashes, and root symlinks", (a) => {
    const dir = root + "/assets_cli_bad";
    makeDir(dir);
    makeDir(dir + "/realdir");
    writeFile(dir + "/real.txt", "real");
    writeFile(dir + "/realdir/in.txt", "in");
    symlink(dir + "/real.txt", dir + "/sym_file");
    symlink(dir + "/realdir", dir + "/sym_dir");
    writeFile(dir + "/entry.js", `console.log("ok");\n`);

    const badSpecs = [
        "",
        "a/b=",
        "=" + dir + "/real.txt",
        ".",
        "a\\..\\b=" + dir + "/real.txt",
        "ok=" + dir + "/sym_file",
        "okdir=" + dir + "/sym_dir"
    ];
    for (let i = 0; i < badSpecs.length; i++) {
        const res = sys.exec(BIN, [
            "compile",
            "--asset", badSpecs[i],
            "-o", dir + "/bad_" + i,
            dir + "/entry.js"
        ], { cwd: dir, timeoutMs: 60000 });
        a.ok(res.code !== 0, `expected failure for --asset ${JSON.stringify(badSpecs[i])}`);
    }
});

t.test("embeddedAssetText handles embedded NUL and invalid UTF-8 lossily", (a) => {
    const dir = root + "/assets_lossy";
    makeDir(dir);
    writeFile(dir + "/mixed.bin", new Uint8Array([0x61, 0x00, 0xff, 0x62]));
    writeFile(dir + "/entry.js", `
import * as sys from "dyna:sys";
const s = sys.embeddedAssetText("mixed.bin");
const codes = [];
for (let i = 0; i < s.length; i++) codes.push(s.charCodeAt(i));
console.log(JSON.stringify(codes));
`);
    const out = dir + "/lossy_bin";
    const c = sys.exec(BIN, [
        "compile", "--asset", "mixed.bin=" + dir + "/mixed.bin", "-o", out, dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.eq(c.code, 0, "lossy compile failed: " + asStr(c.stderr));
    const r = sys.exec(out, [], { timeoutMs: 60000 });
    a.eq(r.code, 0, "lossy run failed: " + asStr(r.stderr));
    a.eq(asStr(r.stdout).trim(), JSON.stringify([0x61, 0x00, 0xfffd, 0x62]));
});

t.test("Worker thread inside compiled binary reads embeddedAssetText safely", (a) => {
    const dir = root + "/assets_worker";
    makeDir(dir);
    writeFile(dir + "/note.txt", "FROM_WORKER_ASSET");
    writeFile(dir + "/worker.js", `
import * as sys from "dyna:sys";
Worker.parent.postMessage(sys.embeddedAssetText("note.txt"));
`);
    writeFile(dir + "/entry.js", `
const w = new Worker(${JSON.stringify(dir + "/worker.js")});
w.onmessage = (m) => {
    console.log("W:" + m.data);
    w.onmessage = null;
};
`);
    const out = dir + "/worker_bin";
    const c = sys.exec(BIN, [
        "compile", "--asset", "note.txt=" + dir + "/note.txt", "-o", out, dir + "/entry.js"
    ], { timeoutMs: 60000 });
    a.eq(c.code, 0, "worker compile failed: " + asStr(c.stderr));
    const r = sys.exec(out, [], { timeoutMs: 60000 });
    a.eq(r.code, 0, "worker run failed: " + asStr(r.stderr));
    a.eq(asStr(r.stdout).trim(), "W:FROM_WORKER_ASSET");
});

t.test("crafted re-hashed DYNABUN3 payloads with bad keys, ordering, or trailing bytes are rejected", (a) => {
    const dir = root + "/crafted_v3";
    makeDir(dir);
    writeFile(dir + "/entry.js", `console.log("SHOULD_NOT_RUN");\n`);
    const baseBin = dir + "/base_bin";
    const c = sys.exec(BIN, ["compile", dir + "/entry.js", "-o", baseBin], { timeoutMs: 60000 });
    a.eq(c.code, 0, "base compile failed: " + asStr(c.stderr));

    const orig = new Uint8Array(readBytes(baseBin));
    const dv = new DataView(orig.buffer, orig.byteOffset, orig.byteLength);
    const trOff = orig.length - 56;
    const payloadOff = Number(dv.getBigUint64(trOff, true));
    const payloadSize = Number(dv.getBigUint64(trOff + 8, true));
    const exePrefix = orig.subarray(0, payloadOff);
    const origPayload = orig.subarray(payloadOff, payloadOff + payloadSize);

    const enc = new TextEncoder();
    const encodeAsset = (nameBytes, dataBytes) => {
        const buf = new Uint8Array(12 + nameBytes.length + dataBytes.length);
        const v = new DataView(buf.buffer);
        v.setUint32(0, nameBytes.length, true);
        v.setBigUint64(4, BigInt(dataBytes.length), true);
        buf.set(nameBytes, 12);
        buf.set(dataBytes, 12 + nameBytes.length);
        return buf;
    };

    const buildCrafted = (outPath, assetRecs, trailingBytes = new Uint8Array(0)) => {
        let extraLen = trailingBytes.length;
        for (const r of assetRecs) extraLen += r.length;
        const newPayload = new Uint8Array(origPayload.length + extraLen);
        newPayload.set(origPayload, 0);
        new DataView(newPayload.buffer).setUint32(20, assetRecs.length, true);
        let pos = origPayload.length;
        for (const r of assetRecs) {
            newPayload.set(r, pos);
            pos += r.length;
        }
        newPayload.set(trailingBytes, pos);

        const digest = hash.sha256(newPayload);
        const trailer = new Uint8Array(56);
        const tv = new DataView(trailer.buffer);
        tv.setBigUint64(0, BigInt(exePrefix.length), true);
        tv.setBigUint64(8, BigInt(newPayload.length), true);
        trailer.set(digest, 16);
        trailer.set(enc.encode("DYNAEXE1"), 48);

        const full = new Uint8Array(exePrefix.length + newPayload.length + 56);
        full.set(exePrefix, 0);
        full.set(newPayload, exePrefix.length);
        full.set(trailer, exePrefix.length + newPayload.length);
        copyFile(baseBin, outPath);
        writeFile(outPath, full);
    };

    const cases = [
        ["unsorted", [encodeAsset(enc.encode("b"), enc.encode("1")), encodeAsset(enc.encode("a"), enc.encode("2"))], new Uint8Array(0)],
        ["duplicate", [encodeAsset(enc.encode("a"), enc.encode("1")), encodeAsset(enc.encode("a"), enc.encode("2"))], new Uint8Array(0)],
        ["nul_key", [encodeAsset(new Uint8Array([0x61, 0x00, 0x62]), enc.encode("1"))], new Uint8Array(0)],
        ["dotdot", [encodeAsset(enc.encode(".."), enc.encode("1"))], new Uint8Array(0)],
        ["abs_key", [encodeAsset(enc.encode("/abs"), enc.encode("1"))], new Uint8Array(0)],
        ["double_slash", [encodeAsset(enc.encode("a//b"), enc.encode("1"))], new Uint8Array(0)],
        ["backslash", [encodeAsset(enc.encode("a\\..\\b"), enc.encode("1"))], new Uint8Array(0)],
        ["trailing", [encodeAsset(enc.encode("ok.txt"), enc.encode("1"))], new Uint8Array([0x42])],
    ];

    for (const [label, recs, trail] of cases) {
        const outPath = dir + "/crafted_" + label;
        buildCrafted(outPath, recs, trail);
        const r = sys.exec(outPath, [], { timeoutMs: 60000 });
        a.ok(r.code !== 0, `crafted ${label} must fail`);
        a.ok(!asStr(r.stdout).includes("SHOULD_NOT_RUN"), `crafted ${label} must not execute`);
        a.ok(asStr(r.stderr).includes("malformed bundle payload"), `crafted ${label} wrong stderr: ` + asStr(r.stderr));
    }
});

await t.run();
