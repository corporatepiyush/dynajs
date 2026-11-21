// flags: --io-threads 0
// covers: dyna:pop3.Pop3Client -- with --io-threads 0 the parse/build/SASL jobs run inline (the parked-job path): SCRAM-SHA-256 login,
// a pipelined burst, a RETR split mid-body and a QUIT that commits DELE must behave exactly as on the pool.
import { suite } from "../lib/kit.js";
import { Pop3Client } from "dyna:pop3";
import { fakePop3, latin1, message } from "./pop3_fake.js";

const t = suite("test_pop3_pop3_client_inline_io");

t.test("inline jobs: SCRAM, pipelining, split body, QUIT", async (a) => {
    const m = message(1, 900).replace(/\r\nx/g, "\r\n.x");
    const f = fakePop3({ msgs: [m, message(2, 50)], splitAt: 17 });
    const c = new Pop3Client({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil" });
    await c.connect();
    a.eq(f.st.mech, "SCRAM-SHA-256");
    const r = await Promise.all([c.noop(), c.stat(), c.list(), c.uidl(2)]);
    a.deep(r.slice(1), [{ count: 2, size: m.length + 50 }, [{ msg: 1, size: m.length }, { msg: 2, size: 50 }], { msg: 2, uid: "uid-2" }]);
    a.eq(latin1(await c.retr(1)), m);
    await c.dele(1);
    await c.close();
    a.deep(f.st.committed, [1]);
    f.close();
});

await t.run();
