// covers: dyna:file.writeFile, dyna:file.async.writeFile
// writeFile {atomic, fsync}: fsync defaults to true and is refused without atomic. Syncing is not observable from JS, so the
// plumbing is proven on Darwin only, by the fastest of 12 writes: F_FULLFSYNC takes milliseconds, an unsynced rename does not.
// The syscall counts themselves are checked in tests/file/test_fsops_core.c.
import { args, platform } from "dyna:sys";
import * as file from "dyna:file";
import { suite } from "../lib/kit.js";

const t = suite("file_write_file_fsync");
const dir = String(file.makeTempDir("wfsync-"));
t.after(() => file.removeAll(dir));
const P = (n) => dir + "/" + n;
const forms = [
    ["writeFile", async (...a) => file.writeFile(...a)],
    ["async.writeFile", async (...a) => file.async.writeFile(...a)],
];
const names = () => file.readDir(dir).map((e) => e.name).filter((n) => n.includes("tmp"));

for (const [form, write] of forms) {
    t.test(form + ": every fsync value writes the whole payload and leaves no temporary", async (a) => {
        for (const [i, opts] of [{ atomic: true }, { atomic: true, fsync: true }, { atomic: true, fsync: false },
            { atomic: true, fsync: undefined }, { atomic: true, fsync: 0 }, { atomic: true, fsync: "" }].entries()) {
            file.writeFile(P("f"), "old");
            file.chmod(P("f"), 0o640);
            a.eq(await write(P("f"), "payload " + i, opts), 9, "bytes " + i);
            a.eq(file.readFile(P("f")), "payload " + i, "content " + i);
            a.eq(file.stat(P("f")).mode & 0o777, 0o640, "mode kept " + i);
        }
        a.eq(names().join(), "", "no temporary");
    });

    t.test(form + ": fsync without atomic is a TypeError and writes nothing", async (a) => {
        for (const opts of [{ fsync: false }, { fsync: true }, { atomic: false, fsync: true }, { append: true, fsync: false }]) {
            await a.rejects(async () => write(P("none"), "x", opts), TypeError, JSON.stringify(opts));
        }
        a.ok(!file.exists(P("none")), "nothing written");
    });

    t.test(form + ": hostile options", async (a) => {
        const boom = new Error("boom");
        await a.rejects(async () => write(P("h"), "x", { atomic: true, get fsync() { throw boom; } }), Error, "throwing getter");
        const seen = [];
        const p = new Proxy({ atomic: true, fsync: false }, { get(o, k) { seen.push(String(k)); return o[k]; } });
        await write(P("hp"), "x", p);
        a.eq(seen.filter((k) => k === "fsync").length, 1, "fsync read once");
        await a.rejects(async () => write(P("h"), "x", { atomic: true, fsnyc: false }), TypeError, "misspelt key");
        a.ok(!file.exists(P("h")), "nothing written by the refused calls");
    });

    t.test(form + ": fsync false really skips the sync (Darwin)", async (a) => {
        if (platform() !== "darwin") a.skip("only F_FULLFSYNC on Darwin is slow enough to time");
        const fastest = async (opts) => {
            let best = Infinity;
            for (let i = 0; i < 12; i++) {
                const s = performance.now();
                await write(P("t"), "timing", opts);
                best = Math.min(best, performance.now() - s);
            }
            return best;
        };
        const on = await fastest({ atomic: true }), off = await fastest({ atomic: true, fsync: false });
        a.ok(on > 3 * off, "default " + on.toFixed(3) + " ms, fsync false " + off.toFixed(3) + " ms");
    });
}

await t.run();
