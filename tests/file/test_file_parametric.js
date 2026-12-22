// covers: contract dyna:file.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as F from "dyna:file";

const t = suite("file-parametric");
const tr = createTracker("file");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-file-");
    return tmpDir;
}

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("Path manipulation, static factories, platform dirs, and Glob", (a) => {
    a.eq(F.Path.sep, "/");
    a.eq(F.Path.delimiter, ":");
    a.ok(F.Path.isPath(F.Path.cwd()));
    a.ok(F.Path.isPath(F.Path.home()));
    a.ok(F.Path.isPath(F.Path.temp()));
    a.eq(F.Path.isPath("/tmp"), false);

    const p = new F.Path("a", "b", "file.tar.gz");
    a.eq(p.basename, "file.tar.gz");
    a.eq(p.extname, ".gz");
    a.eq(p.basenameWithout(".gz"), "file.tar");
    a.eq(p.isAbsolute, false);
    a.eq(p.dirname.basename, "b");
    a.eq(p.toString(), p.toJSON());
    a.eq(p.equals(new F.Path("a/b/file.tar.gz")), true);
    a.eq(p.equals("a/b/file.tar.gz"), false);
    a.eq(new F.Path("a").resolve("../../b").toString(), "../b");
    a.eq(new F.Path("a").join("b", "c").toString(), "a/b/c");
    const rel = new F.Path("/a/b").relativeTo("/a/c/d");
    a.eq(rel.toString(), "../c/d");

    for (const fn of [F.tempDir, F.dataDir, F.configDir, F.cacheDir, F.dataDirSite, F.configDirSite, F.cacheDirSite]) {
        a.ok(F.Path.isPath(fn("dyna-param")));
        tr.hit("edge", "platformDir");
    }

    const g = new F.Glob("**/*.{js,ts}");
    a.eq(g.pattern, "**/*.{js,ts}");
    a.eq(g.hasWildcard, true);
    a.eq(g.matches("a/b/c.js"), true);
    a.eq(g.matches("a/b/c.py"), false);
    a.eq(F.Glob.match("x.ts", "*.ts"), true);
    a.deep(g.filter(["a/x.js", "a/y.txt", "b/z.ts"]), ["a/x.js", "b/z.ts"]);
    a.eq(new F.Glob("literal.txt").hasWildcard, false);
    a.throws(() => new F.Glob("a\0b"), TypeError);
    tr.hitN("edge", 18, "Path/Glob");

    const rng = makeRng(3801);
    for (let i = 0; i < sanScale(160, 60); i++) {
        const s1 = "d" + rng.int(50), s2 = "f" + rng.int(50) + ".txt";
        const jp = new F.Path(s1).join(s2);
        a.eq(jp.basename, s2);
        a.eq(jp.extname, ".txt");
        a.eq(jp.dirname.toString(), s1);
        a.eq(jp.basenameWithout(".txt"), s2.slice(0, -4));
        tr.hit("random", "Path");
    }
});

t.test("Sync IO, File handle, FileReader, FileWriter, FileLock, lines(), openAsBlob, sniffType, glob", async (a) => {
    const dir = ensureTmpDir();
    const f1 = dir.join("hello.txt");
    const nW = F.writeFile(f1, "line1\nline2\r\nline3", { atomic: true, fsync: false });
    a.eq(nW, 18);
    a.eq(F.readFile(f1), "line1\nline2\r\nline3");
    a.eq(F.readBytes(f1).length, 18);
    a.eq(F.readFile(f1, { bytes: true }).length, 18);
    a.eq(F.exists(f1), true);

    const st = F.stat(f1);
    a.eq(st.size, 18);
    a.eq(st.isFile, true);
    a.eq(st.isDir, false);
    a.eq(st.isSymlink, false);

    const wtfPath = dir.join("wtf8.txt");
    F.writeFile(wtfPath, "a\uD83Db", { wtf8: true });
    a.eq(F.readFile(wtfPath, { wtf8: true }), "a\uD83Db");

    const link = dir.join("hello.link");
    F.symlink(String(f1), link);
    a.eq(F.readLink(link), String(f1));
    a.eq(F.lstat(link).isSymlink, true);
    a.ok(F.Path.isPath(F.realPath(link)));
    F.chmod(f1, 0o644);

    const fCopy = dir.join("copy.txt");
    a.eq(F.copyFile(f1, fCopy), 18);
    a.throws(() => F.copyFile(f1, fCopy), Error);
    a.eq(F.copyFile(f1, fCopy, { overwrite: true }), 18);
    const fMoved = dir.join("moved.txt");
    F.move(fCopy, fMoved);
    a.eq(F.exists(fCopy), false);
    a.eq(F.exists(fMoved), true);
    const fRen = dir.join("renamed.txt");
    F.rename(fMoved, fRen);
    F.remove(fRen);
    a.eq(F.exists(fRen), false);

    const sub = dir.join("a/b/c");
    F.makeDir(sub, { recursive: true });
    F.writeFile(sub.join("k.json"), '{"x":1}');
    const rd = F.readDir(dir);
    a.ok(rd.some((e) => e.name === "hello.txt" && e.isFile));
    const globbed = F.glob("**/*.txt", { cwd: dir });
    a.ok(globbed.length >= 2);
    const expanded = new F.Glob("**/*.json").expand(dir);
    a.eq(expanded.length, 1);

    const tf = F.makeTempFile("dyna-param-tf-");
    a.eq(F.exists(tf), true);
    F.remove(tf);

    const pngMagic = new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
    a.eq(F.sniffType(pngMagic), "image/png");

    const blob = F.openAsBlob(String(f1));
    a.eq(blob.name, "hello.txt");
    a.eq(await blob.text(), "line1\nline2\r\nline3");

    const fh = new F.File(dir.join("fh.txt"));
    fh.writeText("abc");
    fh.append("def");
    a.eq(fh.readText(), "abcdef");
    a.eq(fh.readBytes().length, 6);
    a.eq(fh.exists(), true);
    a.eq(fh.stat().size, 6);
    a.eq(fh.lstat().size, 6);
    a.ok(F.Path.isPath(fh.realPath()));
    fh.chmod(0o644);
    const fh2 = fh.copyTo(dir.join("fh2.txt"), { overwrite: true });
    fh2.moveTo(dir.join("fh3.txt"));
    fh2.remove();
    a.eq(fh.toString(), fh.toJSON());

    const ws = fh.writable();
    const wtr = ws.getWriter();
    await wtr.write("l1\nl2\nl3");
    await wtr.close();
    const gotLines = [];
    for await (const ln of F.lines(fh.readable())) gotLines.push(ln);
    a.deep(gotLines, ["l1", "l2", "l3"]);
    const gotBatches = [];
    for await (const b of F.lines(fh.readable(), { batch: true })) gotBatches.push(...b);
    a.deep(gotBatches, ["l1", "l2", "l3"]);

    const fw = fh.writer({ bufferSize: 4096 });
    fw.write("rowA\nrowB\n");
    fw.flush();
    fw.sync();
    fw.close();
    a.eq(fw.closed, true);

    const fr = fh.reader({ bufferSize: 4096 });
    a.eq(fr.readLine(), "rowA");
    a.eq(fr.readLine(), "rowB");
    a.eq(fr.readLine(), null);
    fr.close();
    a.eq(fr.closed, true);

    const fr2 = new F.FileReader(fh.path);
    const dst = new Uint8Array(4);
    a.eq(fr2.readInto(dst), 4);
    a.eq(fr2.readBytes(2).length, 2);
    a.eq(typeof fr2.readAll(), "string");
    await fr2[Symbol.asyncDispose]();

    const lockFile = dir.join("test.lock");
    F.writeFile(lockFile, "");
    const lk = new F.FileLock(lockFile, { retry: 1, retryMs: 5 });
    const resLk = lk.withLock(() => 42);
    a.eq(resLk, 42);
    a.eq(lk.closed, true);
    tr.hitN("roundtrip", 40, "file.sync");
});

t.test("dyna:file async namespace (files, dirs, open/FileHandle, reader/writer) and Watcher", async (a) => {
    const dir = ensureTmpDir();
    const adir = dir.join("async-sub");
    await F.async.makeDir(adir, { recursive: true });
    const af = adir.join("a.txt");
    a.eq(await F.async.writeFile(af, "hello\nworld\n", { atomic: true, fsync: false }), 12);
    a.eq(await F.async.readFile(af), "hello\nworld\n");
    a.eq((await F.async.readBytes(af)).length, 12);
    a.eq(await F.async.exists(af), true);
    a.eq((await F.async.stat(af)).size, 12);
    a.eq((await F.async.lstat(af)).isFile, true);
    await F.async.chmod(af, 0o644);
    a.ok((await F.async.readDir(adir)).some((e) => e.name === "a.txt"));

    const acopy = adir.join("b.txt");
    await F.async.copyFile(af, acopy, { overwrite: true });
    const amove = adir.join("c.txt");
    await F.async.move(acopy, amove);
    const aren = adir.join("d.txt");
    await F.async.rename(amove, aren);
    const alink = adir.join("l.txt");
    await F.async.symlink(String(af), alink);
    a.eq(await F.async.readLink(alink), String(af));
    a.ok(F.Path.isPath(await F.async.realPath(alink)));
    await F.async.remove(aren);

    const h = await F.async.open(adir.join("handle.bin"), { flags: "w+", mode: 0o644 });
    a.eq(await h.write("0123456789"), 10);
    a.eq(h.seek(0, "set"), 0);
    const rChunk = await h.read(5);
    a.eq(new TextDecoder().decode(rChunk), "01234");
    const vBuf = new Uint8Array(5);
    a.eq(await h.read(vBuf, 5), 5);
    a.eq(new TextDecoder().decode(vBuf), "56789");
    await h.sync();
    a.eq((await h.stat()).size, 10);
    await h.close();
    a.eq(h.closed, true);

    const aw = await F.async.writer(adir.join("aw.txt"), { bufferSize: 4096 });
    await aw.write("first\nsecond\nthird\n");
    await aw.flush();
    await aw.sync();
    await aw.close();
    a.eq(aw.closed, true);

    const ar = await F.async.reader(adir.join("aw.txt"), { bufferSize: 4096 });
    const alines = [];
    for await (const ln of ar.lines()) alines.push(ln);
    a.deep(alines, ["first", "second", "third"]);
    await ar.close();
    a.eq(ar.closed, true);

    const ar2 = await F.async.reader(adir.join("aw.txt"));
    a.eq(await ar2.read(5), "first");
    a.eq((await ar2.readBytes(1)).length, 1);
    const intoBuf = new Uint8Array(6);
    a.eq(await ar2.readInto(intoBuf), 6);
    a.eq(typeof await ar2.readAll(), "string");
    await ar2[Symbol.asyncDispose]();

    const wDir = dir.join("watch-dir");
    F.makeDir(wDir, { recursive: true });
    const watcher = new F.Watcher(wDir, { recursive: false, debounceMs: 10, ignore: ["*.tmp"] });
    watcher.start();
    const wStats = watcher.stats();
    a.eq(wStats.debounceMs, 10);
    watcher.stop();
    const done = await watcher.next();
    a.eq(done.done, true);
    watcher.close();
    a.eq(watcher.closed, true);

    await F.async.removeAll(adir);
    a.eq(await F.async.exists(adir), false);
    tr.hitN("roundtrip", 30, "file.async");

    const rng = makeRng(3802);
    const roundFile = dir.join("rand.bin");
    for (let i = 0; i < sanScale(260, 80); i++) {
        const data = rng.bytes(rng.range(0, 256));
        F.writeFile(roundFile, data);
        a.ok(bytesEq(F.readBytes(roundFile), data));
        tr.hit("random", "file.readWrite");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
