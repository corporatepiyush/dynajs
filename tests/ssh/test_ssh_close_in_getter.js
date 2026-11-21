// covers: integration dyna:ssh.SSHClient dyna:ssh.SSHAgent dyna:ssh.SSHServer dyna:sftp.SFTPClient
// test_ssh_close_in_getter.js -- close() from user code run inside an SSHClient, SSHAgent, SSHServer or SFTPClient.open call.
// SKIPs without ssh-keygen.
import { SSHClient, SSHServer, SSHAgent } from "dyna:ssh";
import { SFTPClient } from "dyna:sftp";
import { suite } from "../lib/kit.js";
import { trap, onGet, withSetter, refused } from "../lib/inhook.js";
import { HAVE_KEYGEN, tmpDir, keygen, write, pubBlob } from "./ssh_util.js";
import { sockDir, sockDirsRemove } from "./agent_util.js";

const t = suite("ssh_close_in_getter");
t.after(sockDirsRemove);

if (!HAVE_KEYGEN) t.skip("ssh-keygen", "no ssh-keygen on this host");
else {
    const dir = tmpDir("hook");
    const host = keygen(dir + "/host");
    const user = keygen(dir + "/user");
    const sdir = sockDir(dir);
    const server = () => SSHServer.listen({ hostKey: host.priv, authorizedKeys: user.pub + "\n", onSession: (x) => x.exit(0) });
    const pair = async () => {
        const s = server();
        const kh = dir + "/kh" + s.port;
        write(kh, "[127.0.0.1]:" + s.port + " " + pubBlob(host.pub) + "\n");
        const c = await SSHClient.connect({ host: "127.0.0.1", port: s.port, username: "u", knownHosts: kh, privateKey: user.priv });
        return { s, c, done() { c.close(); s.close(); } };
    };

    const CALLS = {
        exec: (c, h) => {
            const R = globalThis.ReadableStream;
            globalThis.ReadableStream = function (...x) { h.run(); return new R(...x); };
            try { return c.exec("x"); } finally { globalThis.ReadableStream = R; }
        },
        forwardLocal: (c, h) => c.forwardLocal(onGet(h, "port", 1, { host: "127.0.0.1" })),
        forwardRemote: (c, h) => c.forwardRemote(onGet(h, "port", 1, { host: "127.0.0.1" })),
        hostKey: (c, h) => withSetter(Object.prototype, "type", h.run, () => c.hostKey),
        "SFTPClient.open": (c, h) => SFTPClient.open(c, onGet(h, "dyna", undefined)),
    };
    for (const [name, call] of Object.entries(CALLS)) {
        t.test("SSHClient " + name + ": close from user code is refused", async (a) => {
            const p = await pair();
            try {
                const h = trap(() => p.c.close());
                const r = call(p.c, h);
                a.ok(h.n > 0, "the hook ran");
                refused(a, h);
                if (r && r.then) r.then((v) => v && v.close && v.close(), () => {});
                else if (r && r.close) r.close();
            } finally { p.done(); }
        });
    }

    t.test("SSHServer.stats: no prototype setter runs", (a) => {
        const s = server();
        let hits = 0;
        const st = withSetter(Object.prototype, "accepted", () => { hits++; s.close(); }, () => s.stats);
        a.eq(hits, 0, "setter calls");
        a.eq(st.accepted, 0);
        s.close();
    });

    t.test("SSHAgent: add and remove", (a) => {
        const g = SSHAgent.listen({ path: sdir + "/h.sock" });
        let h = trap(() => g.close());
        const id = g.add(onGet(h, "privateKey", user.priv));
        refused(a, h);
        h = trap(() => g.close());
        withSetter(Object.prototype, "k", h.run, () => g.remove(id.publicKey));
        a.ok(h.n === 0 || /one of its methods/.test(h.got), "remove: " + h.got);
        g.close();
    });
}

await t.run();
