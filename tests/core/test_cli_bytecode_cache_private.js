// covers: c:src/dyna-cli.c -- the .qbc cache lives only in the user's private 0700 directory; a .qbc shipped next to a script is never read
// Threat: a downloaded project carries <script>.qbc whose header matches the script and whose body is other code. The forge below splices
// A's header (its source hash) onto B's body; the first case proves that splice runs B when it IS loaded, so every refusal case is not vacuous.
// A store also sweeps the directory: a temp whose writer is dead (a killed run) and anything older than 30 days by mtime
// go, a live writer's temp and files that are not cache names stay. Mutants (red): no sweep, every temp removed, no age limit.
import { args, exec } from "dyna:sys";
import { writeFile, readFile, makeTempDir, removeAll, exists, stat, chmod } from "dyna:file";
import { suite } from "../lib/kit.js";

const BIN = args()[0].startsWith("/") ? args()[0] : String(exec("pwd", []).stdout).trim() + "/" + args()[0];
const t = suite("cli_bytecode_cache_private");
const root = makeTempDir("qbc-private-");
t.after(() => removeAll(root));

const HEADER = 48;
let seq = 0;

function sh(cmd, argv) {
    const r = exec(cmd, argv, { timeoutMs: 20000 });
    if (r.code !== 0) throw new Error(`${cmd} ${argv.join(" ")}: ${r.stderr}`);
    return String(r.stdout).trim();
}

const list = (d) => (exists(d) ? sh("ls", ["-A", d]).split("\n").filter((x) => x) : []);
const mode = (p) => stat(p).mode & 0o777;
const text = (p) => Array.from(readFile(p, { bytes: true })).join(",");

function box() {
    const dir = `${root}/b${seq++}`;
    sh("mkdir", ["-p", dir + "/home", dir + "/proj"]);
    return { home: dir + "/home", proj: dir + "/proj", cache: dir + "/home/.cache/dynajs/qbc", dir };
}

function run(b, f, extra = {}, flags = []) {
    const env = { PATH: "/usr/bin:/bin", DYNAJS_BYTECODE_CACHE: "1", HOME: b.home, ...extra };
    const r = exec(BIN, [...flags, f], { env, cwd: b.proj, timeoutMs: 20000 });
    return { code: r.code, out: String(r.stdout).trim(), err: String(r.stderr).trim() };
}

function cacheOne(b, name, src) {
    const before = new Set(list(b.cache));
    writeFile(`${b.proj}/${name}`, src);
    const r = run(b, name);
    if (r.code !== 0) throw new Error(`run ${name}: ${r.err}`);
    const added = list(b.cache).filter((x) => !before.has(x));
    if (added.length !== 1) throw new Error(`${name}: expected one new cache entry, got ${added.length}`);
    return `${b.cache}/${added[0]}`;
}

function forge(b) {
    const a = cacheOne(b, "a.js", 'print("A")');
    const other = cacheOne(b, "b.js", 'print("B")');
    const ha = readFile(a, { bytes: true });
    const bb = readFile(other, { bytes: true });
    const out = new Uint8Array(bb.length);
    out.set(ha.subarray(0, HEADER), 0);
    out.set(bb.subarray(HEADER), HEADER);
    new DataView(out.buffer).setBigUint64(8, BigInt(bb.length - HEADER), true);
    writeFile(a, out);
    chmod(a, 0o600);
    return a;
}

t.test("control: a spliced entry inside the private directory runs the other body", (a) => {
    const b = box();
    forge(b);
    a.eq(run(b, "a.js").out, "B", "the splice is a working forgery, so the refusals below mean something");
});

t.test("a forged .qbc next to the script is never read", (a) => {
    const b = box();
    const entry = forge(b);
    const side = `${b.proj}/a.js.qbc`;
    writeFile(side, readFile(entry, { bytes: true }));
    chmod(side, 0o600);
    sh("rm", ["-f", entry]);
    const before = text(side);
    const r = run(b, "a.js");
    a.eq(r.code, 0, r.err);
    a.eq(r.out, "A", "the script's own code runs");
    a.eq(text(side), before, "the sidecar is not rewritten");
});

t.test("nothing is written next to the script", (a) => {
    const b = box();
    cacheOne(b, "a.js", 'print("A")');
    a.eq(list(b.proj).join(), "a.js");
});

t.test("the directory is 0700 and an entry is 0600", (a) => {
    const b = box();
    const entry = cacheOne(b, "a.js", 'print("A")');
    a.eq(mode(b.cache), 0o700, "directory");
    a.eq(mode(entry), 0o600, "entry");
});

for (const m of [0o750, 0o705, 0o770, 0o777]) {
    t.test(`a cache directory with mode ${m.toString(8)} is not used`, (a) => {
        const b = box();
        const entry = forge(b);
        chmod(b.cache, m);
        const before = text(entry);
        const r = run(b, "a.js");
        a.eq(r.code, 0, r.err);
        a.eq(r.out, "A", "the planted entry is ignored");
        a.eq(text(entry), before, "nothing written into an unsafe directory");
        chmod(b.cache, 0o700);
    });
}

t.test("a symlinked cache directory is not used", (a) => {
    const b = box();
    forge(b);
    sh("mv", [b.cache, b.cache + ".real"]);
    sh("ln", ["-s", b.cache + ".real", b.cache]);
    a.eq(run(b, "a.js").out, "A");
});

for (const m of [0o620, 0o602]) {
    t.test(`an entry with mode ${m.toString(8)} is refused`, (a) => {
        const b = box();
        const entry = forge(b);
        chmod(entry, m);
        a.eq(run(b, "a.js").out, "A");
        a.eq(mode(entry), 0o600, "replaced by a private entry");
    });
}

t.test("a symlinked entry is not followed", (a) => {
    const b = box();
    const entry = forge(b);
    sh("mv", [entry, b.dir + "/outside.qbc"]);
    sh("ln", ["-s", b.dir + "/outside.qbc", entry]);
    const before = text(b.dir + "/outside.qbc");
    a.eq(run(b, "a.js").out, "A");
    a.eq(text(b.dir + "/outside.qbc"), before, "the link target is not written");
});

t.test("the same source at two paths keeps its own path in stacks", (a) => {
    const b = box();
    const src = "print(new Error('x').stack.trim())";
    cacheOne(b, "one.js", src);
    cacheOne(b, "two.js", src);
    a.ok(run(b, "one.js").out.includes("one.js"), "first");
    const second = run(b, "two.js").out;
    a.ok(second.includes("two.js") && !second.includes("one.js"), second);
});

t.test("editing a script replaces its entry", (a) => {
    const b = box();
    const entry = cacheOne(b, "a.js", 'print("v1")');
    writeFile(`${b.proj}/a.js`, 'print("v2")');
    a.eq(run(b, "a.js").out, "v2", "new source runs");
    a.eq(list(b.cache).length, 1, "one entry per script, no growth with edits");
    a.eq(run(b, "a.js").out, "v2", "and is then cached");
    a.ok(exists(entry), "same name");
});

t.test("a script and a module run of one path never share an entry", (a) => {
    const b = box();
    writeFile(`${b.proj}/a.js`, "print(typeof this)");
    for (const [flags, want] of [[[], "object"], [["-m"], "undefined"], [[], "object"], [["-m"], "undefined"]]) {
        const r = run(b, "a.js", {}, flags);
        a.eq(r.code, 0, r.err);
        a.eq(r.out, want, `flags ${flags.join()}`);
    }
    a.eq(list(b.cache).length, 2, "one entry per goal");
});

t.test("a truncated entry recompiles", (a) => {
    const b = box();
    const entry = cacheOne(b, "a.js", 'print("A")');
    writeFile(entry, readFile(entry, { bytes: true }).subarray(0, HEADER + 3));
    const r = run(b, "a.js");
    a.eq(r.code, 0, r.err);
    a.eq(r.out, "A");
    a.ok(readFile(entry, { bytes: true }).length > HEADER + 3, "rewritten whole");
});

t.test("a relative XDG_CACHE_HOME is ignored", (a) => {
    const b = box();
    writeFile(`${b.proj}/a.js`, 'print("A")');
    a.eq(run(b, "a.js", { XDG_CACHE_HOME: "rel" }).out, "A");
    a.eq(list(b.proj).join(), "a.js", "nothing created under the working directory");
    a.eq(list(b.cache).length, 1, "HOME/.cache used instead");
});

t.test("an absolute XDG_CACHE_HOME is used", (a) => {
    const b = box();
    writeFile(`${b.proj}/a.js`, 'print("A")');
    a.eq(run(b, "a.js", { XDG_CACHE_HOME: b.dir + "/xdg" }).out, "A");
    a.eq(list(b.dir + "/xdg/dynajs/qbc").length, 1);
    a.eq(list(b.cache).length, 0, "HOME untouched");
});

t.test("without HOME or XDG_CACHE_HOME the script runs uncached", (a) => {
    const b = box();
    writeFile(`${b.proj}/a.js`, 'print("A")');
    const r = run(b, "a.js", { HOME: "" });
    a.eq(r.code, 0, r.err);
    a.eq(r.out, "A");
    a.eq(list(b.proj).join(), "a.js");
});

t.test("another engine build never reads this build's entry", (a) => {
    const b = box();
    const copy = b.dir + "/engine";
    sh("cp", [BIN, copy]);
    writeFile(`${b.proj}/a.js`, 'print("A")');
    const env = { PATH: "/usr/bin:/bin", DYNAJS_BYTECODE_CACHE: "1", HOME: b.home };
    const go = () => String(exec(copy, ["a.js"], { env, cwd: b.proj, timeoutMs: 20000 }).stdout).trim();
    a.eq(go(), "A");
    a.eq(go(), "A");
    a.eq(list(b.cache).length, 1, "one build, one entry");
    sh("touch", ["-t", "202001010000", copy]);
    a.eq(go(), "A");
    a.eq(list(b.cache).length, 2, "a changed engine file gets its own entry");
});

const DAY = 24 * 60 * 60 * 1000;
const stampAgo = (days) => {
    const d = new Date(Date.now() - days * DAY), two = (n) => String(n).padStart(2, "0");
    return `${d.getFullYear()}${two(d.getMonth() + 1)}${two(d.getDate())}${two(d.getHours())}${two(d.getMinutes())}`;
};

t.test("a store removes the temp file a dead writer left, never a live writer's or a stranger's", (a) => {
    const b = box();
    const entry = cacheOne(b, "a.js", 'print("A")');
    const me = sh("sh", ["-c", "echo $PPID"]);
    const dead = [`${entry}.999999999`, `${entry}.2147483647`];
    const kept = [`${entry}.${me}`, `${entry}.999999999x`, `${entry}.0999999999`, `${entry}.2147483648`, `${entry}.99999999999999999999`, `${b.cache}/notes.qbc.999999999`, `${b.cache}/${"g".repeat(64)}.qbc.999999999`, `${b.cache}/${"a".repeat(63)}.qbc.999999999`];
    for (const p of [...dead, ...kept]) writeFile(p, "partial");
    cacheOne(b, "b.js", 'print("B")');
    for (const p of dead) a.eq(exists(p), false, "removed " + p);
    for (const p of kept) a.eq(exists(p), true, "kept " + p);
});

t.test("a store evicts entries and temp files older than 30 days", (a) => {
    const b = box();
    const old = cacheOne(b, "a.js", 'print("A")');
    const recent = cacheOne(b, "b.js", 'print("B")');
    const stuck = `${recent}.${sh("sh", ["-c", "echo $PPID"])}`;
    const stranger = `${b.cache}/keep.txt`;
    writeFile(stuck, "partial");
    writeFile(stranger, "mine");
    for (const p of [old, stuck, stranger]) sh("touch", ["-t", stampAgo(31), p]);
    sh("touch", ["-t", stampAgo(29), recent]);
    a.eq(run(b, "b.js").out, "B");
    a.eq(exists(old), true, "a cache hit sweeps nothing");
    cacheOne(b, "c.js", 'print("C")');
    a.eq(exists(old), false, "31 days");
    a.eq(exists(stuck), false, "31 days, temp");
    a.eq(exists(recent), true, "29 days");
    a.eq(exists(stranger), true, "not a cache file");
    a.eq(run(b, "a.js").out, "A", "an evicted script compiles again");
    a.eq(exists(old), true);
});

t.test("an engine of the same size and time but another file gets its own entry", (a) => {
    const b = box();
    const one = b.dir + "/engine1", two = b.dir + "/engine2";
    sh("cp", [BIN, one]);
    sh("cp", ["-p", one, two]);
    writeFile(`${b.proj}/a.js`, 'print("A")');
    const env = { PATH: "/usr/bin:/bin", DYNAJS_BYTECODE_CACHE: "1", HOME: b.home };
    for (const bin of [one, two])
        a.eq(String(exec(bin, ["a.js"], { env, cwd: b.proj, timeoutMs: 20000 }).stdout).trim(), "A");
    a.eq(list(b.cache).length, 2, "one entry per engine file");
});

await t.run();
