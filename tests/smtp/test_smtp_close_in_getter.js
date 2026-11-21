// covers: dyna:smtp.SmtpClient dyna:smtp.SmtpServer.stats
// test_smtp_close_in_getter.js -- close() from a message getter inside send() is refused; stats() runs no prototype setters.
import { SmtpClient, SmtpServer } from "dyna:smtp";
import { suite } from "../lib/kit.js";
import { trap, onGet, withSetter, refused } from "../lib/inhook.js";

const t = suite("test_smtp_close_in_getter");
const CLI = { host: "127.0.0.1", port: 1, tls: "none", connectTimeoutMs: 200 };

t.test("send: close from a message getter is refused", async (a) => {
    const c = new SmtpClient(CLI);
    const h = trap(() => c.close());
    const p = c.send(onGet(h, "from", "a@example.com", { to: "b@example.com", data: "x" }));
    refused(a, h);
    a.eq(c.closed, false);
    c.close();
    await p.then(() => {}, () => {});
});

t.test("client stats: no prototype setter runs", (a) => {
    const c = new SmtpClient(CLI);
    let hits = 0;
    const s = withSetter(Object.prototype, "messages", () => { hits++; c.close(); }, () => c.stats());
    a.eq(hits, 0, "setter calls");
    a.eq(s.messages, 0);
    c.close();
});

t.test("server stats: no prototype setter runs", (a) => {
    const sv = new SmtpServer({ port: 0, tls: "none", host: "127.0.0.1", onData() {} });
    let hits = 0;
    const s = withSetter(Object.prototype, "connections", () => { hits++; sv.close(); }, () => sv.stats());
    a.eq(hits, 0, "setter calls");
    a.eq(s.connections, 0);
    sv.close();
});

await t.run();
