// covers: contract dyna:posix.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as Px from "dyna:posix";
import * as F from "dyna:file";
import * as Sys from "dyna:sys";

const t = suite("posix-parametric");
const tr = createTracker("posix");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-posix-");
    return tmpDir;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("exported constants, PosixError, strerror, now, sleep, kill, signal, waitpid", (a) => {
    const constNames = [
        "O_RDONLY", "O_WRONLY", "O_RDWR", "O_APPEND", "O_CREAT", "O_EXCL", "O_TRUNC",
        "O_NONBLOCK", "O_NOFOLLOW", "O_DIRECTORY", "O_SYNC", "O_NOCTTY", "O_CLOEXEC",
        "SEEK_SET", "SEEK_CUR", "SEEK_END", "WNOHANG", "WUNTRACED",
        "S_IFMT", "S_IFIFO", "S_IFCHR", "S_IFDIR", "S_IFBLK", "S_IFREG", "S_IFLNK", "S_IFSOCK",
        "S_ISUID", "S_ISGID", "S_ISVTX",
        "SIGHUP", "SIGINT", "SIGQUIT", "SIGILL", "SIGTRAP", "SIGABRT", "SIGBUS", "SIGFPE",
        "SIGKILL", "SIGUSR1", "SIGSEGV", "SIGUSR2", "SIGPIPE", "SIGALRM", "SIGTERM",
        "SIGCHLD", "SIGCONT", "SIGSTOP", "SIGTSTP", "SIGTTIN", "SIGTTOU", "SIGURG",
        "SIGXCPU", "SIGXFSZ", "SIGVTALRM", "SIGPROF", "SIGWINCH", "SIGIO", "SIGSYS",
    ];
    for (const c of constNames) {
        a.eq(typeof Px[c], "number", `constant ${c}`);
        tr.hit("edge", `const.${c}`);
    }

    const pe = new Px.PosixError(2, "open", "/nope");
    a.ok(pe instanceof Error);
    a.eq(pe.errno, 2);
    a.eq(pe.syscall, "open");
    a.eq(pe.path, "/nope");
    a.eq(typeof pe.code, "string");
    a.ok(Px.strerror(2).length > 0);

    const t0 = Px.now();
    a.eq(Px.sleep(2), true);
    const t1 = Px.now();
    a.ok(t1 >= t0);

    Px.kill(Sys.pid(), 0);
    a.throws(() => Px.kill(0, 0), RangeError);
    a.throws(() => Px.kill(-1, 0), RangeError);

    Px.signal(Px.SIGUSR1, () => {});
    Px.signal(Px.SIGUSR1, "ignore");
    Px.signal(Px.SIGUSR1, null);
    a.throws(() => Px.signal(Px.SIGKILL, () => {}), Px.PosixError);
    a.throws(() => Px.signal(Px.SIGSTOP, () => {}), Px.PosixError);

    a.throws(() => Px.waitpid(0, Px.WNOHANG), RangeError);
    a.throws(() => Px.waitpid(-1, Px.WNOHANG), RangeError);
    a.throws(() => Px.waitpid(99999999, Px.WNOHANG), Px.PosixError);
    tr.hitN("edge", 18, "posix.proc");
});

t.test("open, read, write, seek, dup, dup2, pipe, isatty, ttyGetWinSize, ttySetRaw, setRead/WriteHandler", async (a) => {
    const dir = ensureTmpDir();
    const p = String(dir.join("io.bin"));
    const fd = Px.open(p, Px.O_RDWR | Px.O_CREAT | Px.O_TRUNC, 0o644);
    try {
        a.eq(Px.isatty(fd), false);
        a.throws(() => Px.ttyGetWinSize(fd), Px.PosixError);
        a.throws(() => Px.ttySetRaw(fd, true), Px.PosixError);

        a.eq(Px.write(fd, "hello world"), 11);
        a.eq(Px.seek(fd, 0, Px.SEEK_SET), 0);
        a.eq(Px.seek(fd, 0n, Px.SEEK_END), 11n);
        a.eq(Px.seek(fd, -5, Px.SEEK_CUR), 6);

        const buf = new Uint8Array(16);
        a.eq(Px.read(fd, buf, 0, 5), 5);
        a.eq(new TextDecoder().decode(buf.subarray(0, 5)), "world");
        a.eq(Px.read(fd, buf, 0, 5, 0), 5);
        a.eq(new TextDecoder().decode(buf.subarray(0, 5)), "hello");

        const fd2 = Px.dup(fd);
        a.ok(fd2 >= 3 && fd2 !== fd);
        const fd3 = Px.dup(fd);
        a.eq(Px.dup2(fd2, fd3), fd3);
        Px.close(fd2);
        Px.close(fd3);
        tr.hitN("roundtrip", 14, "posix.fdIO");
    } finally {
        Px.close(fd);
    }

    const [rfd, wfd] = Px.pipe();
    try {
        let readable = false, writable = false;
        await new Promise((resolve) => {
            Px.setWriteHandler(wfd, () => {
                writable = true;
                Px.setWriteHandler(wfd, null);
                Px.write(wfd, "ping");
            });
            Px.setReadHandler(rfd, () => {
                readable = true;
                Px.setReadHandler(rfd, null);
                resolve();
            });
        });
        a.eq(writable, true);
        a.eq(readable, true);
        const inBuf = new Uint8Array(8);
        a.eq(Px.read(rfd, inBuf, 0, 4), 4);
        a.eq(new TextDecoder().decode(inBuf.subarray(0, 4)), "ping");
        tr.hitN("roundtrip", 6, "posix.pipeHandlers");
    } finally {
        Px.close(rfd);
        Px.close(wfd);
    }

    a.throws(() => Px.open("/tmp/bad\0name"), TypeError);
    a.throws(() => Px.open("/definitely/missing/file/xyz"), Px.PosixError);

    const rng = makeRng(4101);
    const pRand = String(dir.join("rand.bin"));
    const rfd2 = Px.open(pRand, Px.O_RDWR | Px.O_CREAT | Px.O_TRUNC, 0o600);
    try {
        const iters = sanScale(420, 150);
        for (let i = 0; i < iters; i++) {
            const data = rng.bytes(rng.range(1, 64));
            const off = rng.range(0, 128);
            a.eq(Px.write(rfd2, data, 0, data.length, off), data.length);
            const out = new Uint8Array(data.length);
            a.eq(Px.read(rfd2, out, 0, data.length, off), data.length);
            for (let k = 0; k < data.length; k++) if (out[k] !== data[k]) a.eq(out[k], data[k]);
            tr.hit("random", "posix.preadPwrite");
        }
    } finally {
        Px.close(rfd2);
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
