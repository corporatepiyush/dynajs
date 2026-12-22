// ftp_fake.js -- scripted in-process FTP server for the FtpClient hostile suite. o.on(line, ctl, st) returns the raw reply
// bytes for a command (a string), null for silence or undefined for the default; o.data(dataConn, line) feeds a transfer.
import { TCPServer } from "dyna:net";
import { bytes, latin1, sleep } from "./ftp_util.js";

export function fakeFtp(o = {}) {
    const st = { lines: [], conns: 0, dconns: 0, received: [], waiting: [], idle: [], closed: 0 };
    const opts = { port: 0, ...(o.tls ? { tls: o.tls } : {}) };
    const dsrv = new TCPServer(opts);
    dsrv.start({
        connect(c) {
            st.dconns++;
            if (o.dataStall) c.pause();
            const w = st.waiting.shift();
            if (w) w(c);
            else st.idle.push(c);
        },
        data(c, b) { st.received.push(b.slice()); },
        close(c) { c.gone = true; if (c.onGone) c.onGone(); },
    });
    const srv = new TCPServer(opts);
    const write = (c, s) => { try { c.write(bytes(s)); } catch (e) { void e; } };
    const dataConn = () => (st.idle.length ? Promise.resolve(st.idle.shift()) : new Promise((r) => st.waiting.push(r)));
    const dflt = (line) => {
        const v = line.split(" ")[0];
        if (v === "USER") return "331 pw\r\n";
        if (v === "PASS") return "230 in\r\n";
        if (v === "PBSZ" || v === "PROT" || v === "TYPE") return "200 ok\r\n";
        if (v === "EPSV") return "229 Extended (|||" + dsrv.port + "|)\r\n";
        if (v === "PASV") return "227 Entering Passive Mode (10,9,8,7," + (dsrv.port >> 8) + "," + (dsrv.port & 255) + ")\r\n";
        if (v === "PWD") return "257 \"/a \"\"b\"\"\" is cwd\r\n";
        if (v === "QUIT") return "221 bye\r\n";
        return "502 no\r\n";
    };
    const handle = async (c, line) => {
        st.lines.push(line);
        let r = o.on ? o.on(line, c, st) : undefined;
        if (r === null) return;
        const v = line.split(" ")[0];
        if (r === undefined && (v === "STOR" || v === "APPE")) {
            write(c, "150 send\r\n");
            const d = await dataConn();
            if (!d.gone) await new Promise((res) => { d.onGone = res; });
            write(c, "226 stored\r\n");
            return;
        }
        if (r === undefined && (v === "MLSD" || v === "RETR")) {
            if (o.tls) write(c, "150 opening\r\n");
            const d = await dataConn();
            if (!o.tls) write(c, "150 opening\r\n");
            await sleep(o.tls ? 100 : 5);
            if (o.data) await o.data(d, line, c);
            else { d.write(bytes(o.listing ?? "type=file;size=1; a\r\n")); d.end(); }
            if (o.final !== null) write(c, o.final ?? "226 done\r\n");
            return;
        }
        write(c, r === undefined ? dflt(line) : r);
    };
    srv.start({
        connect(c) {
            st.conns++;
            c.buf = "";
            const greet = () => write(c, o.greeting ?? "220 fake\r\n");
            if (o.tls) setTimeout(greet, 100);
            else greet();
        },
        data(c, b) {
            c.buf += latin1(b);
            for (let i = c.buf.indexOf("\r\n"); i >= 0; i = c.buf.indexOf("\r\n")) {
                const line = c.buf.slice(0, i);
                c.buf = c.buf.slice(i + 2);
                c.chain = (c.chain || Promise.resolve()).then(() => handle(c, line));
            }
        },
        close() { st.closed++; },
    });
    st.port = srv.port;
    st.stop = () => { srv.close(); dsrv.close(); };
    return st;
}
