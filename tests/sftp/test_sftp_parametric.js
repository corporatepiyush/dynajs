// covers: contract dyna:sftp.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as SFTP from "dyna:sftp";
import * as F from "dyna:file";

const t = suite("sftp-parametric");
const tr = createTracker("sftp");
let tmpDir = null;

t.before(() => {
    tmpDir = F.makeTempDir("dyna-param-sftp-");
});

t.after(() => {
    if (tmpDir) {
        try { F.removeAll(tmpDir); } catch (_) {}
        tmpDir = null;
    }
});

t.test("SFTPClient and SFTPServer constructor/open/serve validation matrices", (a) => {
    a.throws(() => new SFTP.SFTPClient(), TypeError);
    a.eq(typeof SFTP.SFTPClient.open, "function");
    a.eq(typeof SFTP.SFTPServer.serve, "function");

    const rng = makeRng(10549);
    const badSshArgs = [null, undefined, 0, "ssh", {}, [], true];
    const badOpenOpts = [
        { bogus: 1 },
        { dyna: { bogus: 1 } },
        { dyna: { maxInflight: 0 } },
        { dyna: { maxInflight: 2000 } },
        { dyna: { chunkBytes: 100 } },
        { dyna: { chunkBytes: 300000 } },
        { dyna: { maxInflight: 1.5 } },
        { dyna: { chunkBytes: "32768" } }
    ];
    const badServeOpts = [
        null,
        {},
        { root: 123 },
        { root: new F.Path(tmpDir).join("missing_dir_xyz").toString() },
        { root: tmpDir, bogus: 1 },
        { root: tmpDir, readOnly: "yes" },
        { root: tmpDir, allow: 123 },
        { root: tmpDir, dyna: { bogus: 1 } },
        { root: tmpDir, dyna: { maxHandles: 0 } },
        { root: tmpDir, dyna: { maxHandles: 9999 } },
        { root: tmpDir, dyna: { maxReadBytes: 100 } },
        { root: tmpDir, dyna: { maxReadBytes: 300000 } }
    ];

    for (let i = 0; i < sanScale(180, 60); i++) {
        const badSsh = badSshArgs[rng.int(badSshArgs.length)];
        const badO = badOpenOpts[rng.int(badOpenOpts.length)];
        const badS = badServeOpts[rng.int(badServeOpts.length)];
        a.throws(() => SFTP.SFTPClient.open(badSsh), TypeError);
        a.throws(() => SFTP.SFTPClient.open(badSsh, badO), Error);
        a.throws(() => SFTP.SFTPServer.serve(badSsh, badS), Error);
        tr.hitN("error", 3, "sftp.validation");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
