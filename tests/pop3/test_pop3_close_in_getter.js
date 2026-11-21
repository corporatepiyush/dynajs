// covers: dyna:pop3.Pop3Client.stats
// test_pop3_close_in_getter.js -- stats() builds its result without running Object.prototype setters that could dispose the client.
import { Pop3Client } from "dyna:pop3";
import { suite } from "../lib/kit.js";
import { withSetter } from "../lib/inhook.js";

const t = suite("test_pop3_close_in_getter");

t.test("stats: no prototype setter runs", (a) => {
    const c = new Pop3Client({ host: "127.0.0.1", port: 1, tls: "none", user: "u", pass: "p", insecureAuth: true });
    let hits = 0;
    const s = withSetter(Object.prototype, "commands", () => { hits++; c.dispose(); }, () => c.stats());
    a.eq(hits, 0, "setter calls");
    a.eq(s.commands, 0);
    c.dispose();
});

await t.run();
