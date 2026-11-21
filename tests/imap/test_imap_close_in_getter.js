// covers: dyna:imap.ImapClient
// test_imap_close_in_getter.js -- dispose() from a getter, valueOf or prototype setter run inside an ImapClient method is refused.
import { ImapClient } from "dyna:imap";
import { suite } from "../lib/kit.js";
import { trap, onGet, withSetter, refused } from "../lib/inhook.js";

const t = suite("test_imap_close_in_getter");
const C = () => new ImapClient({ host: "127.0.0.1", port: 1, tls: "none" });
const el = (h, v) => Object.defineProperty([v], 0, { enumerable: true, get() { h.run(); return v; } });
const vo = (h, v) => ({ valueOf() { h.run(); return v; } });

const CALLS = {
    create: (c, h) => c.create("x", onGet(h, "specialUse", undefined)),
    status: (c, h) => c.status("INBOX", el(h, "messages")),
    list: (c, h) => c.list("", "*", onGet(h, "subscribed", false)),
    select: (c, h) => c.select("INBOX", onGet(h, "readOnly", false)),
    fetch: (c, h) => c.fetch(1, onGet(h, "uid", false, { flags: true })),
    search: (c, h) => c.search({ all: true }, onGet(h, "uid", false)),
    store: (c, h) => c.store(1, "add", [], onGet(h, "silent", false)),
    copy: (c, h) => c.copy(1, "x", onGet(h, "uid", false)),
    move: (c, h) => c.move(1, "x", onGet(h, "uid", false)),
    append: (c, h) => c.append("x", "m", onGet(h, "binary", false)),
    expunge: (c, h) => c.expunge([vo(h, 1)]),
    download: (c, h) => c.download(1, "", onGet(h, "uid", false)),
};

for (const [name, call] of Object.entries(CALLS)) {
    t.test(name, async (a) => {
        const c = C();
        const h = trap(() => c.dispose());
        let r = call(c, h);
        refused(a, h);
        a.eq(c.closed, false, "not disposed");
        if (r && r.next) r = r.next();
        if (r && r.then) await r.then(() => {}, () => {});
        c.dispose();
        a.eq(c.closed, true, "disposed outside a method");
    });
}

t.test("capabilities and stats build their results without running prototype setters", (a) => {
    const c = C();
    let hits = 0;
    const s = withSetter(Object.prototype, "commands", () => { hits++; c.dispose(); }, () => c.stats());
    const caps = withSetter(Array.prototype, 0, () => { hits++; c.dispose(); }, () => c.capabilities);
    a.eq(hits, 0, "setter calls");
    a.eq(s.commands, 0);
    a.eq(caps.size, 0);
    c.dispose();
});

await t.run();
