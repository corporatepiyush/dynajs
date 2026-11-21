// covers: dyna:ftp.FtpServer.stats
// test_ftp_close_in_getter.js -- stats() builds its result without running Object.prototype setters that could close the server.
import { FtpServer } from "dyna:ftp";
import { suite } from "../lib/kit.js";
import { withSetter } from "../lib/inhook.js";

const t = suite("test_ftp_close_in_getter");

t.test("stats: no prototype setter runs", (a) => {
    const sv = new FtpServer({ port: 0, onAuth: () => null });
    let hits = 0;
    const s = withSetter(Object.prototype, "connections", () => { hits++; sv.close(); }, () => sv.stats());
    a.eq(hits, 0, "setter calls");
    a.eq(s.connections, 0);
    sv.close();
});

await t.run();
