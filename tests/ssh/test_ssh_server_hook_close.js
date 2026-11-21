// covers: dyna:ssh.SSHServer dyna:sftp.SFTPServer -- onSession, authorize, forward, onsignal and the sftp allow hook close
// the server or the session while the server is still processing the request that called them. The forward and onsignal
// faults are stale reads: they show under Guard Malloc or ASan, not on a plain run.
import { suite } from "../lib/kit.js";
import { SSHClient, SSHServer } from "dyna:ssh";
import { SFTPServer, SFTPClient } from "dyna:sftp";
import { TCPServer } from "dyna:net";
import { HAVE_KEYGEN, tmpDir, keygen, write, pubBlob, sleep } from "./ssh_util.js";
import { closingHook, churn } from "../lib/closing_hook.js";

const t = suite("ssh-server-hook-close");
const servers = [];
t.after(() => { for (const s of servers) { try { s.close(); } catch {} } });

if (!HAVE_KEYGEN) t.skip("ssh-keygen", "no ssh-keygen on this host");
else {
    const dir = tmpDir("hookclose");
    const host = keygen(dir + "/host"), user = keygen(dir + "/user");

    async function connect(opts) {
        const srv = SSHServer.listen({ hostKey: host.priv, authorizedKeys: user.pub + "\n", onSession: () => {}, ...opts });
        servers.push(srv);
        const kh = dir + "/kh" + srv.port;
        write(kh, "[127.0.0.1]:" + srv.port + " " + pubBlob(host.pub) + "\n");
        return { srv, connect: () => SSHClient.connect({ host: "127.0.0.1", port: srv.port, username: "alice", privateKey: user.priv, knownHosts: kh }) };
    }
    const exec = async (c) => { const x = await c.exec("x"); await Promise.race([x.exit, sleep(500)]); };
    const attempt = async (fn) => { try { await fn(); return "ok"; } catch (e) { return e.message; } };

    t.test("onSession closes the server", async (a) => {
        let s;
        const h = closingHook(() => s.srv.close());
        s = await connect({ onSession: h.take() });
        await attempt(async () => { const c = await s.connect(); await exec(c); c.close(); });
        a.eq(h.seen.calls, 1);
        a.eq(h.seen.after, 3);
    });

    t.test("authorize closes the server", async (a) => {
        let s;
        const h = closingHook(() => s.srv.close(), true);
        s = await connect({ authorize: h.take() });
        a.match(await attempt(() => s.connect()), /closed/);
        a.eq(h.seen.after, 3);
    });

    for (const what of ["server", "session"]) {
        t.test("the sftp allow hook closes the " + what, async (a) => {
            let s, session;
            const h = closingHook(() => (what === "server" ? s.srv.close() : session.close()), true);
            s = await connect({ onSession: (x) => { session = x; return SFTPServer.serve(x, { root: dir, allow: h.take() }); } });
            const got = await attempt(async () => {
                const c = await s.connect();
                const f = await SFTPClient.open(c);
                await f.stat(".");
            });
            a.match(got, /closed|disconnected/);
            a.eq(h.seen.calls, 1);
            a.eq(h.seen.after, 3);
        });
    }

    for (const ret of [true, false]) {
        t.test("the forward hook closes the server and returns " + ret, async (a) => {
            let s;
            const h = closingHook(() => s.srv.close(), ret);
            s = await connect({ forward: h.take() });
            await attempt(async () => {
                const c = await s.connect();
                const f = await c.forwardLocal({ host: "127.0.0.1", port: 1 });
                await new Promise((done) => {
                    TCPServer.connect({ host: "127.0.0.1", port: f.listenPort }, { connect: (k) => setTimeout(() => { k.close(); done(); }, 100), data: () => {}, close: () => done() });
                    setTimeout(done, 500);
                });
                f.close();
                c.close();
            });
            a.eq(h.seen.calls, 1);
            a.eq(h.seen.after, 3);
        });
    }

    t.test("onsignal closes the server", async (a) => {
        let s, hits = 0;
        s = await connect({ onSession: (x) => { x.onsignal = () => { hits++; s.srv.close(); churn(); }; return new Promise(() => {}); } });
        await attempt(async () => {
            const c = await s.connect();
            const x = await c.exec("x");
            await sleep(50);
            x.signal("TERM");
            for (let i = 0; i < 100 && !hits; i++) await sleep(10);
            await sleep(50);
            c.close();
        });
        a.eq(hits, 1);
    });
}

await t.run();
