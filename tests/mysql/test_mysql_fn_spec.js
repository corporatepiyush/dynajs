// covers: contract dyna:mysql.* -- MySQL 8/9 wire protocol client spec: handshake, auth, text/binary queries, LRU cache, queryIter, transactions, errors, options, traps, GC
import { describeModule, expect } from "dyna:test";
import { MySQL, MySQLError } from "dyna:mysql";
import { TCPServer } from "dyna:net";
import { sha1, sha256 } from "dyna:crypto";

const enc = new TextEncoder();
const dec = new TextDecoder();

const CAP_LONG_PASSWORD = 0x00000001;
const CAP_LONG_FLAG = 0x00000004;
const CAP_CONNECT_WITH_DB = 0x00000008;
const CAP_PROTOCOL_41 = 0x00000200;
const CAP_TRANSACTIONS = 0x00002000;
const CAP_SECURE_CONN = 0x00008000;
const CAP_MULTI_RESULTS = 0x00020000;
const CAP_PS_MULTI_RESULTS = 0x00040000;
const CAP_PLUGIN_AUTH = 0x00080000;
const CAP_PLUGIN_AUTH_LENENC = 0x00200000;
const CAP_DEPRECATE_EOF = 0x01000000;

const STATUS_IN_TRANS = 0x0001;
const STATUS_AUTOCOMMIT = 0x0002;
const STATUS_CURSOR_EXISTS = 0x0040;
const STATUS_LAST_ROW_SENT = 0x0080;

const TYPE_TINY = 0x01;
const TYPE_SHORT = 0x02;
const TYPE_LONG = 0x03;
const TYPE_FLOAT = 0x04;
const TYPE_DOUBLE = 0x05;
const TYPE_LONGLONG = 0x08;
const TYPE_DATE = 0x0a;
const TYPE_TIME = 0x0b;
const TYPE_DATETIME = 0x0c;
const TYPE_JSON = 0xf5;
const TYPE_NEWDECIMAL = 0xf6;
const TYPE_BLOB = 0xfc;
const TYPE_VAR_STRING = 0xfd;

const FLAG_UNSIGNED = 0x0020;

const CHARSET_UTF8MB4 = 255;
const CHARSET_BINARY = 63;

function concat(...parts) {
    let total = 0;
    for (const p of parts) total += p.length;
    const out = new Uint8Array(total);
    let off = 0;
    for (const p of parts) {
        out.set(p, off);
        off += p.length;
    }
    return out;
}

function u16le(v) {
    return new Uint8Array([v & 0xff, (v >>> 8) & 0xff]);
}

function u32le(v) {
    return new Uint8Array([v & 0xff, (v >>> 8) & 0xff, (v >>> 16) & 0xff, (v >>> 24) & 0xff]);
}

function u64le(v) {
    const b = BigInt(v);
    const out = new Uint8Array(8);
    for (let i = 0; i < 8; i++) out[i] = Number((b >> BigInt(i * 8)) & 0xffn);
    return out;
}

function lenencInt(v) {
    const n = Number(v);
    if (n < 0xfb) return new Uint8Array([n]);
    if (n <= 0xffff) return concat(new Uint8Array([0xfc]), u16le(n));
    if (n <= 0xffffff) return new Uint8Array([0xfd, n & 0xff, (n >>> 8) & 0xff, (n >>> 16) & 0xff]);
    return concat(new Uint8Array([0xfe]), u64le(v));
}

function lenencStr(s) {
    const b = typeof s === "string" ? enc.encode(s) : s;
    return concat(lenencInt(b.length), b);
}

function frame(seq, payload) {
    const n = payload.length;
    const hdr = new Uint8Array([n & 0xff, (n >>> 8) & 0xff, (n >>> 16) & 0xff, seq & 0xff]);
    return concat(hdr, payload);
}

function makeHandshake(opts = {}) {
    const ver = enc.encode((opts.version || "8.4.0-mock") + "\0");
    const connId = u32le(opts.connId || 42);
    const scramble = opts.scramble || Uint8Array.from({ length: 20 }, (_, i) => 0x31 + i);
    const caps = opts.caps ?? (
        CAP_LONG_PASSWORD | CAP_LONG_FLAG | CAP_CONNECT_WITH_DB | CAP_PROTOCOL_41 |
        CAP_TRANSACTIONS | CAP_SECURE_CONN | CAP_MULTI_RESULTS | CAP_PS_MULTI_RESULTS |
        CAP_PLUGIN_AUTH | CAP_PLUGIN_AUTH_LENENC | CAP_DEPRECATE_EOF
    );
    const plugin = enc.encode((opts.plugin || "caching_sha2_password") + "\0");
    return concat(
        new Uint8Array([10]),
        ver,
        connId,
        scramble.subarray(0, 8),
        new Uint8Array([0]),
        u16le(caps & 0xffff),
        new Uint8Array([45]),
        u16le(STATUS_AUTOCOMMIT),
        u16le((caps >>> 16) & 0xffff),
        new Uint8Array([21]),
        new Uint8Array(10),
        scramble.subarray(8, 20),
        new Uint8Array([0]),
        plugin,
    );
}

function makeOk(affected = 0, insertId = 0, status = STATUS_AUTOCOMMIT, warnings = 0, info = "", header = 0x00) {
    const infoBytes = info ? enc.encode(info) : new Uint8Array(0);
    return concat(
        new Uint8Array([header]),
        lenencInt(affected),
        lenencInt(insertId),
        u16le(status),
        u16le(warnings),
        infoBytes,
    );
}

function makeErr(errno, sqlState, msg) {
    const st = enc.encode("#" + (sqlState || "HY000").slice(0, 5).padEnd(5, "0"));
    return concat(new Uint8Array([0xff]), u16le(errno), st, enc.encode(msg));
}

function makeColDef(col) {
    return concat(
        lenencStr("def"),
        lenencStr(col.schema || "testdb"),
        lenencStr(col.table || "t"),
        lenencStr(col.orgTable || col.table || "t"),
        lenencStr(col.name),
        lenencStr(col.orgName || col.name),
        new Uint8Array([0x0c]),
        u16le(col.charset ?? CHARSET_UTF8MB4),
        u32le(col.colLen ?? 255),
        new Uint8Array([col.type]),
        u16le(col.flags ?? 0),
        new Uint8Array([col.decimals ?? 0]),
        new Uint8Array([0, 0]),
    );
}

function makeTextRow(vals) {
    const parts = [];
    for (const v of vals) {
        if (v === null || v === undefined) parts.push(new Uint8Array([0xfb]));
        else parts.push(lenencStr(v));
    }
    return concat(...parts);
}

function makeBinRow(cols, vals) {
    const bmLen = Math.floor((cols.length + 9) / 8);
    const bm = new Uint8Array(bmLen);
    const parts = [new Uint8Array([0x00]), bm];
    for (let i = 0; i < cols.length; i++) {
        const v = vals[i];
        if (v === null || v === undefined) {
            const bit = i + 2;
            bm[bit >> 3] |= 1 << (bit & 7);
            continue;
        }
        const t = cols[i].type;
        if (t === TYPE_TINY) {
            parts.push(new Uint8Array([v & 0xff]));
        } else if (t === TYPE_SHORT) {
            parts.push(u16le(v));
        } else if (t === TYPE_LONG) {
            parts.push(u32le(v));
        } else if (t === TYPE_LONGLONG) {
            parts.push(u64le(v));
        } else if (t === TYPE_FLOAT) {
            const b = new ArrayBuffer(4);
            new DataView(b).setFloat32(0, v, true);
            parts.push(new Uint8Array(b));
        } else if (t === TYPE_DOUBLE) {
            const b = new ArrayBuffer(8);
            new DataView(b).setFloat64(0, v, true);
            parts.push(new Uint8Array(b));
        } else if (t === TYPE_DATE) {
            parts.push(concat(new Uint8Array([4]), u16le(v.year), new Uint8Array([v.month, v.day])));
        } else if (t === TYPE_DATETIME) {
            if (v.usec) {
                parts.push(concat(
                    new Uint8Array([11]), u16le(v.year),
                    new Uint8Array([v.month, v.day, v.hour, v.min, v.sec]),
                    u32le(v.usec),
                ));
            } else {
                parts.push(concat(
                    new Uint8Array([7]), u16le(v.year),
                    new Uint8Array([v.month, v.day, v.hour, v.min, v.sec]),
                ));
            }
        } else if (t === TYPE_TIME) {
            parts.push(concat(
                new Uint8Array([8, v.neg ? 1 : 0]),
                u32le(v.days || 0),
                new Uint8Array([v.hour, v.min, v.sec]),
            ));
        } else {
            parts.push(lenencStr(v));
        }
    }
    return concat(...parts);
}

function cachingSha2Scramble(pass, scramble) {
    const p = enc.encode(pass);
    const s1 = sha256(p);
    const s2 = sha256(s1);
    const s3 = sha256(concat(s2, scramble));
    const out = new Uint8Array(32);
    for (let i = 0; i < 32; i++) out[i] = s1[i] ^ s3[i];
    return out;
}

function nativeScramble(pass, scramble) {
    const p = enc.encode(pass);
    const s1 = sha1(p);
    const s2 = sha1(s1);
    const s3 = sha1(concat(scramble, s2));
    const out = new Uint8Array(20);
    for (let i = 0; i < 20; i++) out[i] = s1[i] ^ s3[i];
    return out;
}

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

function startMockMySQL(opts = {}) {
    const events = [];
    const closedStmts = [];
    const preparedSqls = [];
    const execParams = [];
    const scramble = Uint8Array.from({ length: 20 }, (_, i) => 0x41 + i);
    const password = opts.password ?? "secret";
    const plugin = opts.plugin || "caching_sha2_password";
    const switchTo = opts.switchTo || null;
    const authMore = opts.authMore ?? (plugin === "caching_sha2_password" ? 0x03 : null);

    let nextStmtId = 1;
    const srv = new TCPServer({ port: 0 });
    const dataFns = new Map();
    srv.start({ connect: (conn) => {
        if (!conn) return;
        let buf = new Uint8Array(0);
        let phase = "auth";
        let inTx = false;
        const stmts = new Map();
        const cursors = new Map();

        if (!opts.silent) {
            conn.write(frame(0, makeHandshake({
                version: opts.version || "8.4.0-mock",
                connId: opts.connId || 77,
                scramble,
                plugin,
            })));
        }

        function handleCommand(payload) {
            const cmd = payload[0];
            let seq = 1;
            const stFlags = () => (inTx ? (STATUS_IN_TRANS | STATUS_AUTOCOMMIT) : STATUS_AUTOCOMMIT);

            if (cmd === 0x01) { // COM_QUIT
                events.push("QUIT");
                conn.close();
                return;
            }
            if (cmd === 0x0e) { // COM_PING
                events.push("PING");
                conn.write(frame(seq++, makeOk(0, 0, stFlags())));
                return;
            }
            if (cmd === 0x1f) { // COM_RESET_CONNECTION
                events.push("RESET");
                stmts.clear();
                inTx = false;
                conn.write(frame(seq++, makeOk(0, 0, STATUS_AUTOCOMMIT)));
                return;
            }
            if (cmd === 0x19) { // COM_STMT_CLOSE
                const dv = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
                const sid = dv.getUint32(1, true);
                closedStmts.push(sid);
                stmts.delete(sid);
                cursors.delete(sid);
                return;
            }
            if (cmd === 0x03) { // COM_QUERY
                const sql = dec.decode(payload.subarray(1));
                events.push("QUERY:" + sql);
                if (sql === "HANG") return;
                if (sql === "BEGIN") {
                    inTx = true;
                    conn.write(frame(seq++, makeOk(0, 0, stFlags())));
                    return;
                }
                if (sql === "COMMIT" || sql === "ROLLBACK") {
                    inTx = false;
                    conn.write(frame(seq++, makeOk(0, 0, stFlags())));
                    return;
                }
                if (sql.startsWith("SAVEPOINT ") || sql.startsWith("ROLLBACK TO SAVEPOINT ") || sql.startsWith("RELEASE SAVEPOINT ")) {
                    conn.write(frame(seq++, makeOk(0, 0, stFlags())));
                    return;
                }
                if (sql.startsWith("INSERT ")) {
                    conn.write(frame(seq++, makeOk(2, 105, stFlags(), 1, "Records: 2  Duplicates: 0")));
                    return;
                }
                if (sql === "ERR_DUP") {
                    conn.write(frame(seq++, makeErr(1062, "23000", "Duplicate entry 'a' for key 'PRIMARY'")));
                    return;
                }
                if (sql === "SELECT TYPES") {
                    const cols = [
                        { name: "i", type: TYPE_LONG },
                        { name: "f", type: TYPE_DOUBLE },
                        { name: "s", type: TYPE_VAR_STRING },
                        { name: "n", type: TYPE_VAR_STRING },
                        { name: "j", type: TYPE_JSON },
                        { name: "d", type: TYPE_DATE },
                        { name: "b", type: TYPE_BLOB, charset: CHARSET_BINARY },
                    ];
                    const pkts = [frame(seq++, lenencInt(cols.length))];
                    for (const c of cols) pkts.push(frame(seq++, makeColDef(c)));
                    pkts.push(frame(seq++, makeTextRow([
                        "42", "3.5", "hello", null, '{"ok":true}', "2026-05-01", new Uint8Array([1, 2, 3]),
                    ])));
                    pkts.push(frame(seq++, makeOk(0, 0, stFlags(), 0, "", 0xfe)));
                    conn.write(concat(...pkts));
                    return;
                }
                if (sql === "SELECT BURST") {
                    const cols = [{ name: "v", type: TYPE_VAR_STRING }];
                    const pkts = [frame(seq++, lenencInt(1)), frame(seq++, makeColDef(cols[0]))];
                    const payloadStr = "x".repeat(80);
                    for (let i = 0; i < 30; i++) pkts.push(frame(seq++, makeTextRow([payloadStr])));
                    pkts.push(frame(seq++, makeOk(0, 0, stFlags(), 0, "", 0xfe)));
                    conn.write(concat(...pkts));
                    return;
                }
                if (sql === "SELECT MANY") {
                    const cols = [{ name: "n", type: TYPE_LONG }];
                    const pkts = [frame(seq++, lenencInt(1)), frame(seq++, makeColDef(cols[0]))];
                    for (let i = 1; i <= 5; i++) pkts.push(frame(seq++, makeTextRow([String(i)])));
                    pkts.push(frame(seq++, makeOk(0, 0, stFlags(), 0, "", 0xfe)));
                    conn.write(concat(...pkts));
                    return;
                }
                conn.write(frame(seq++, makeOk(0, 0, stFlags())));
                return;
            }
            if (cmd === 0x16) { // COM_STMT_PREPARE
                const sql = dec.decode(payload.subarray(1));
                const sid = nextStmtId++;
                preparedSqls.push(sql);
                stmts.set(sid, { sql });
                const nparams = (sql.match(/\?/g) || []).length;
                const ncols = sql.startsWith("INSERT") ? 0 : 1;
                const ok = concat(
                    new Uint8Array([0x00]),
                    u32le(sid),
                    u16le(ncols),
                    u16le(nparams),
                    new Uint8Array([0x00]),
                    u16le(0),
                );
                const pkts = [frame(seq++, ok)];
                for (let i = 0; i < nparams; i++) pkts.push(frame(seq++, makeColDef({ name: "?", type: TYPE_VAR_STRING })));
                for (let i = 0; i < ncols; i++) pkts.push(frame(seq++, makeColDef({ name: "c" + i, type: TYPE_LONG })));
                conn.write(concat(...pkts));
                return;
            }
            if (cmd === 0x17) { // COM_STMT_EXECUTE
                const dv = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
                const sid = dv.getUint32(1, true);
                const flags = payload[5];
                const st = stmts.get(sid);
                const sql = st ? st.sql : "";
                execParams.push({ sid, sql, flags, raw: new Uint8Array(payload.subarray(10)) });

                if (sql === "SELECT BIN_ALL") {
                    const cols = [
                        { name: "c_tiny", type: TYPE_TINY },
                        { name: "c_short", type: TYPE_SHORT },
                        { name: "c_long", type: TYPE_LONG },
                        { name: "c_i64", type: TYPE_LONGLONG },
                        { name: "c_u64", type: TYPE_LONGLONG, flags: FLAG_UNSIGNED },
                        { name: "c_f32", type: TYPE_FLOAT },
                        { name: "c_f64", type: TYPE_DOUBLE },
                        { name: "c_dec", type: TYPE_NEWDECIMAL },
                        { name: "c_date", type: TYPE_DATE },
                        { name: "c_dt", type: TYPE_DATETIME },
                        { name: "c_time", type: TYPE_TIME },
                        { name: "c_json", type: TYPE_JSON },
                        { name: "c_blob", type: TYPE_BLOB, charset: CHARSET_BINARY },
                        { name: "c_str", type: TYPE_VAR_STRING },
                        { name: "c_null", type: TYPE_VAR_STRING },
                    ];
                    const pkts = [frame(seq++, lenencInt(cols.length))];
                    for (const c of cols) pkts.push(frame(seq++, makeColDef(c)));
                    pkts.push(frame(seq++, makeBinRow(cols, [
                        -5,
                        1234,
                        -987654,
                        9007199254740993n,
                        18446744073709551615n,
                        1.5,
                        2.75,
                        "123.45",
                        { year: 2026, month: 6, day: 15 },
                        { year: 2026, month: 6, day: 15, hour: 10, min: 20, sec: 30, usec: 500000 },
                        { neg: false, days: 0, hour: 12, min: 34, sec: 56 },
                        '{"k":1}',
                        new Uint8Array([9, 8, 7]),
                        "world",
                        null,
                    ])));
                    pkts.push(frame(seq++, makeOk(0, 0, stFlags(), 0, "", 0xfe)));
                    conn.write(concat(...pkts));
                    return;
                }
                if (sql.startsWith("CURSOR_STREAM")) {
                    const cols = [{ name: "id", type: TYPE_LONG }];
                    cursors.set(sid, { cols, total: 7, sent: 0 });
                    const pkts = [
                        frame(seq++, lenencInt(1)),
                        frame(seq++, makeColDef(cols[0])),
                        frame(seq++, makeOk(0, 0, stFlags() | STATUS_CURSOR_EXISTS, 0, "", 0xfe)),
                    ];
                    conn.write(concat(...pkts));
                    return;
                }
                const cols = [{ name: "sid", type: TYPE_LONG }];
                const pkts = [
                    frame(seq++, lenencInt(1)),
                    frame(seq++, makeColDef(cols[0])),
                    frame(seq++, makeBinRow(cols, [sid])),
                    frame(seq++, makeOk(0, 0, stFlags(), 0, "", 0xfe)),
                ];
                conn.write(concat(...pkts));
                return;
            }
            if (cmd === 0x1c) { // COM_STMT_FETCH
                const dv = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
                const sid = dv.getUint32(1, true);
                const want = dv.getUint32(5, true);
                const cur = cursors.get(sid);
                if (!cur) {
                    conn.write(frame(seq++, makeErr(1329, "02000", "No cursor")));
                    return;
                }
                const pkts = [];
                let count = 0;
                while (count < want && cur.sent < cur.total) {
                    cur.sent++;
                    count++;
                    pkts.push(frame(seq++, makeBinRow(cur.cols, [cur.sent])));
                }
                const last = cur.sent >= cur.total;
                const sf = stFlags() | (last ? STATUS_LAST_ROW_SENT : STATUS_CURSOR_EXISTS);
                pkts.push(frame(seq++, makeOk(0, 0, sf, 0, "", 0xfe)));
                conn.write(concat(...pkts));
                return;
            }
        }

        dataFns.set(conn, (chunk) => {
            buf = concat(buf, chunk);
            while (buf.length >= 4) {
                const plen = buf[0] | (buf[1] << 8) | (buf[2] << 16);
                if (buf.length < 4 + plen) break;
                const pseq = buf[3];
                const payload = buf.subarray(4, 4 + plen);
                buf = buf.subarray(4 + plen);

                if (phase === "auth") {
                    if (switchTo) {
                        phase = "auth_switch";
                        conn.write(frame(pseq + 1, concat(
                            new Uint8Array([0xfe]),
                            enc.encode(switchTo + "\0"),
                            scramble,
                            new Uint8Array([0]),
                        )));
                        continue;
                    }
                    if (authMore === 0x04) {
                        conn.write(frame(pseq + 1, new Uint8Array([0x01, 0x04])));
                        continue;
                    }
                    if (authMore === 0x03) {
                        conn.write(concat(
                            frame(pseq + 1, new Uint8Array([0x01, 0x03])),
                            frame(pseq + 2, makeOk(0, 0, STATUS_AUTOCOMMIT)),
                        ));
                    } else {
                        conn.write(frame(pseq + 1, makeOk(0, 0, STATUS_AUTOCOMMIT)));
                    }
                    phase = "cmd";
                    continue;
                }
                if (phase === "auth_switch") {
                    const expected = switchTo === "mysql_native_password"
                        ? nativeScramble(password, scramble)
                        : cachingSha2Scramble(password, scramble);
                    if (bytesEq(payload, expected)) {
                        conn.write(frame(pseq + 1, makeOk(0, 0, STATUS_AUTOCOMMIT)));
                        phase = "cmd";
                    } else {
                        conn.write(frame(pseq + 1, makeErr(1045, "28000", "Access denied")));
                    }
                    continue;
                }
                handleCommand(payload);
            }
        });
    }, data: (conn, chunk) => { const f = dataFns.get(conn); if (f) f(chunk); }, close: (conn) => { dataFns.delete(conn); } });

    return {
        port: srv.port,
        events,
        closedStmts,
        preparedSqls,
        execParams,
        close() {
            srv.close();
        },
    };
}

const m = describeModule("dyna:mysql");

m.cls("MySQLError", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs Error subclass with errno, sqlState, and code", () => {
            const err = new MySQLError("dup", 1062, "23000", "ER_DUP_ENTRY");
            expect(err instanceof Error).toBe(true);
            expect(err instanceof MySQLError).toBe(true);
            expect(err.name).toBe("MySQLError");
            expect(err.message).toBe("dup");
            expect(err.errno).toBe(1062);
            expect(err.sqlState).toBe("23000");
            expect(err.code).toBe("ER_DUP_ENTRY");
        });
    });
});

m.cls("MySQL", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates options strictly and rejects NUL bytes, bad ports, bad URLs, and hostile traps", () => {
            expect(() => new MySQL({ bogusKey: 1 })).toThrow(TypeError);
            expect(() => new MySQL({ host: "127.0.0.1\0bad" })).toThrow(TypeError);
            expect(() => new MySQL({ password: "a\0b" })).toThrow(TypeError);
            expect(() => new MySQL({ port: 0 })).toThrow(RangeError);
            expect(() => new MySQL({ port: 70000 })).toThrow(RangeError);
            expect(() => new MySQL("http://localhost/db")).toThrow(TypeError);
            expect(() => new MySQL("mysql://localhost/db", { url: "mysql://localhost/db" })).toThrow(TypeError);
            expect(() => new MySQL({ ca: "/tmp/ca.pem", tls: false })).toThrow(TypeError);
            expect(() => new MySQL({ dates: "invalid" })).toThrow(TypeError);
            expect(() => new MySQL({ json: "invalid" })).toThrow(TypeError);
            expect(() => new MySQL(new Proxy({}, {
                get() { throw new RangeError("hostile trap"); },
            }))).toThrow(RangeError);
        });
    });

    c.fn("handshake & auth", (t) => {
        t.it("completes caching_sha2_password fast auth (0x03) and populates metadata getters", async () => {
            const srv = startMockMySQL({ version: "8.4.2-mock", connId: 99 });
            const db = new MySQL({ host: "127.0.0.1", port: srv.port, user: "root", password: "secret", database: "app" });
            try {
                await db.ping();
                expect(db.ready).toBe(true);
                expect(db.connectionId).toBe(99);
                expect(db.serverVersion).toBe("8.4.2-mock");
                expect(db.inTransaction).toBe(false);
                expect(db.closed).toBe(false);
            } finally {
                db.close();
                srv.close();
            }
        });

        t.it("refuses mysql_native_password over plaintext TCP without insecureAuth, accepts with insecureAuth: true", async () => {
            const srv = startMockMySQL({ plugin: "mysql_native_password", authMore: null });
            const db1 = new MySQL({ host: "127.0.0.1", port: srv.port, user: "root", password: "secret" });
            try {
                let err = null;
                try { await db1.ping(); } catch (e) { err = e; }
                expect(err instanceof MySQLError).toBe(true);
                expect(err.code).toBe("AUTH");
            } finally {
                db1.close();
            }

            const db2 = new MySQL({ host: "127.0.0.1", port: srv.port, user: "root", password: "secret", insecureAuth: true });
            try {
                await db2.ping();
                expect(db2.ready).toBe(true);
            } finally {
                db2.close();
                srv.close();
            }
        });

        t.it("handles AuthSwitchRequest (0xfe) and fails closed on caching_sha2_password full auth (0x04) over plaintext TCP", async () => {
            const srvSwitch = startMockMySQL({ plugin: "caching_sha2_password", switchTo: "mysql_native_password" });
            const db = new MySQL({ host: "127.0.0.1", port: srvSwitch.port, user: "root", password: "secret", insecureAuth: true });
            try {
                await db.ping();
                expect(db.ready).toBe(true);
            } finally {
                db.close();
                srvSwitch.close();
            }

            const srvFull = startMockMySQL({ plugin: "caching_sha2_password", authMore: 0x04 });
            const dbFull = new MySQL({ host: "127.0.0.1", port: srvFull.port, user: "root", password: "secret" });
            try {
                let err = null;
                try { await dbFull.ping(); } catch (e) { err = e; }
                expect(err instanceof MySQLError).toBe(true);
                expect(err.code).toBe("AUTH");
            } finally {
                dbFull.close();
                srvFull.close();
            }
        });
    });

    c.fn("query", (t) => {
        t.it("handles OK packets, typed resultsets, raw mode, dates, json, maxRows, and ERR -> MySQLError", async () => {
            const srv = startMockMySQL();
            const db = new MySQL(`mysql://root:secret@127.0.0.1:${srv.port}/testdb`, { dates: "date", json: "parse" });
            const dbRaw = new MySQL({ host: "127.0.0.1", port: srv.port, user: "root", password: "secret", raw: true, json: "string" });
            try {
                const ok = await db.query("INSERT INTO t VALUES (1), (2)");
                expect(ok.affectedRows).toBe(2);
                expect(ok.insertId).toBe(105);
                expect(ok.warningCount).toBe(1);
                expect(ok.info).toBe("Records: 2  Duplicates: 0");
                expect(ok.rows.length).toBe(0);

                const res = await db.query("SELECT TYPES");
                expect(res.rows.length).toBe(1);
                expect(res.fields.length).toBe(7);
                expect(res.fields[0].name).toBe("i");
                expect(res.rows[0].i).toBe(42);
                expect(res.rows[0].f).toBe(3.5);
                expect(res.rows[0].s).toBe("hello");
                expect(res.rows[0].n).toBe(null);
                expect(res.rows[0].j.ok).toBe(true);
                expect(res.rows[0].d instanceof Date).toBe(true);
                expect(res.rows[0].d.toISOString().startsWith("2026-05-01")).toBe(true);
                expect(res.rows[0].b instanceof Uint8Array).toBe(true);
                expect(Array.from(res.rows[0].b)).toEqual([1, 2, 3]);

                const rawRes = await dbRaw.query("SELECT TYPES");
                expect(Array.isArray(rawRes.rows[0])).toBe(true);
                expect(rawRes.rows[0][0]).toBe(42);
                expect(rawRes.rows[0][4]).toBe('{"ok":true}');

                let maxErr = null;
                try { await db.query("SELECT MANY", undefined, { maxRows: 2 }); } catch (e) { maxErr = e; }
                expect(maxErr instanceof MySQLError).toBe(true);
                expect(maxErr.code).toBe("MAX_ROWS");

                let dupErr = null;
                try { await db.query("ERR_DUP"); } catch (e) { dupErr = e; }
                expect(dupErr instanceof MySQLError).toBe(true);
                expect(dupErr.errno).toBe(1062);
                expect(dupErr.sqlState).toBe("23000");
                expect(dupErr.code).toBe("ER_DUP_ENTRY");

                // Connection remains usable after server ERR
                await db.ping();
            } finally {
                db.close();
                dbRaw.close();
                srv.close();
            }
        });
    });

    c.fn("execute", (t) => {
        t.it("decodes all binary column types, binds parameters, and evicts LRU prepared statements", async () => {
            const srv = startMockMySQL();
            const db = new MySQL({
                host: "127.0.0.1",
                port: srv.port,
                user: "root",
                password: "secret",
                statementCacheSize: 2,
                bigint: true,
            });
            try {
                const res = await db.execute("SELECT BIN_ALL");
                const r = res.rows[0];
                expect(r.c_tiny).toBe(-5);
                expect(r.c_short).toBe(1234);
                expect(r.c_long).toBe(-987654);
                expect(r.c_i64).toBe(9007199254740993n);
                expect(r.c_u64).toBe(18446744073709551615n);
                expect(r.c_f32).toBe(1.5);
                expect(r.c_f64).toBe(2.75);
                expect(r.c_dec).toBe("123.45");
                expect(r.c_date).toBe("2026-06-15");
                expect(r.c_dt).toBe("2026-06-15T10:20:30.500000");
                expect(r.c_time).toBe("12:34:56");
                expect(r.c_json.k).toBe(1);
                expect(Array.from(r.c_blob)).toEqual([9, 8, 7]);
                expect(r.c_str).toBe("world");
                expect(r.c_null).toBe(null);

                // Parameter binding (null, int, bigint, double, string, Uint8Array, DataView, Date)
                const dvBuf = new ArrayBuffer(6);
                new Uint8Array(dvBuf).set([10, 20, 30, 40, 50, 60]);
                const dv = new DataView(dvBuf, 2, 3);
                const pRes = await db.query("SELECT ? ? ? ? ? ? ? ?", [
                    null, 7, 9007199254740995n, 3.25, "abc", new Uint8Array([4, 5]), dv, new Date(Date.UTC(2026, 0, 2, 3, 4, 5)),
                ]);
                expect(pRes.rows.length).toBe(1);
                expect(db.statementCache).toBe(2);

                // Parameter count mismatch on initial prepare and on cache hit
                let pcErr1 = null;
                try { await db.execute("SELECT ? ?", [1]); } catch (e) { pcErr1 = e; }
                expect(pcErr1 instanceof MySQLError).toBe(true);
                expect(pcErr1.code).toBe("PARAM_COUNT");

                let pcErr2 = null;
                try { await db.execute("SELECT ? ?", [1, 2, 3]); } catch (e) { pcErr2 = e; }
                expect(pcErr2 instanceof MySQLError).toBe(true);
                expect(pcErr2.code).toBe("PARAM_COUNT");

                // Valid param count on the same cached SQL succeeds
                const okPc = await db.execute("SELECT ? ?", [1, 2]);
                expect(okPc.rows.length).toBe(1);

                // BigInt boundary values succeed; out-of-range throws RangeError
                await db.execute("SELECT ? ?", [-(1n << 63n), (1n << 64n) - 1n]);
                expect(() => db.execute("SELECT ?", [1n << 64n])).toThrow(RangeError);
                expect(() => db.execute("SELECT ?", [-(1n << 63n) - 1n])).toThrow(RangeError);

                // SharedArrayBuffer-backed view is rejected
                const sab = new SharedArrayBuffer(8);
                expect(() => db.execute("SELECT ?", [new Uint8Array(sab)])).toThrow(TypeError);
                expect(() => db.execute("SELECT ?", [new DataView(sab)])).toThrow(TypeError);

                // Cache hit on second execution of same SQL
                const prevPrepared = srv.preparedSqls.length;
                await db.execute("SELECT ? ?", [10, 20]);
                expect(srv.preparedSqls.length).toBe(prevPrepared);

                // Third distinct SQL evicts LRU entry via COM_STMT_CLOSE
                await db.execute("SELECT 3");
                expect(db.statementCache).toBe(2);
                expect(srv.closedStmts.length >= 1).toBe(true);

                // reset() clears statement cache
                await db.reset();
                expect(db.statementCache).toBe(0);

                // Burst of small packets exceeding maxMessageBytes in a single TCP read succeeds
                const dbBurst = new MySQL({
                    host: "127.0.0.1",
                    port: srv.port,
                    user: "root",
                    password: "secret",
                    maxMessageBytes: 1024,
                });
                try {
                    const bRes = await dbBurst.query("SELECT BURST");
                    expect(bRes.rows.length).toBe(30);
                    expect(bRes.rows[0].v.length).toBe(80);
                } finally {
                    dbBurst.close();
                }
            } finally {
                db.close();
                srv.close();
            }
        });
    });

    c.fn("queryIter", (t) => {
        t.it("streams rows via COM_STMT_FETCH in batches and closes statement on early break", async () => {
            const srv = startMockMySQL();
            const db = new MySQL({ host: "127.0.0.1", port: srv.port, user: "root", password: "secret" });
            try {
                const all = [];
                for await (const row of db.queryIter("CURSOR_STREAM", undefined, { batch: 3 })) {
                    all.push(row.id);
                }
                expect(all).toEqual([1, 2, 3, 4, 5, 6, 7]);

                const closedBefore = srv.closedStmts.length;
                const partial = [];
                for await (const row of db.queryIter("CURSOR_STREAM", undefined, { batch: 2 })) {
                    partial.push(row.id);
                    if (partial.length === 3) break;
                }
                expect(partial).toEqual([1, 2, 3]);
                await db.ping();
                expect(srv.closedStmts.length > closedBefore).toBe(true);
            } finally {
                db.close();
                srv.close();
            }
        });
    });

    c.fn("transactions", (t) => {
        t.it("tracks inTransaction across begin/savepoint/rollbackTo/releaseSavepoint/commit/rollback and validates identifiers", async () => {
            const srv = startMockMySQL();
            const db = new MySQL({ host: "127.0.0.1", port: srv.port, user: "root", password: "secret" });
            try {
                expect(() => db.savepoint("bad name; DROP TABLE x")).toThrow(RangeError);
                expect(() => db.savepoint("bad\0id")).toThrow(RangeError);
                await db.begin();
                expect(db.inTransaction).toBe(true);
                await db.savepoint("sp_1");
                await db.rollbackTo("sp_1");
                await db.releaseSavepoint("sp_1");
                await db.commit();
                expect(db.inTransaction).toBe(false);
                await db.begin();
                expect(db.inTransaction).toBe(true);
                await db.rollback();
                expect(db.inTransaction).toBe(false);
            } finally {
                db.close();
                srv.close();
            }
        });
    });

    c.fn("timeouts, close, listeners & GC survival", (t) => {
        t.it("enforces connectTimeoutMs and queryTimeoutMs and fires error listener", async () => {
            const silentSrv = startMockMySQL({ silent: true });
            const errors = [];
            const db1 = new MySQL({ host: "127.0.0.1", port: silentSrv.port, connectTimeoutMs: 60 });
            db1.on("error", (e) => errors.push(e));
            try {
                let err = null;
                try { await db1.ping(); } catch (e) { err = e; }
                expect(err instanceof MySQLError).toBe(true);
                expect(err.code).toBe("TIMEOUT");
                expect(errors.length).toBe(1);
            } finally {
                db1.close();
                silentSrv.close();
            }

            const srv = startMockMySQL();
            const db2 = new MySQL({ host: "127.0.0.1", port: srv.port, user: "root", password: "secret", queryTimeoutMs: 60 });
            try {
                let err = null;
                try { await db2.query("HANG"); } catch (e) { err = e; }
                expect(err instanceof MySQLError).toBe(true);
                expect(err.code).toBe("TIMEOUT");
            } finally {
                db2.close();
                srv.close();
            }
        });

        t.it("rejects pending queries on close()/[Symbol.dispose]() and survives GC with in-flight query", async () => {
            const srv = startMockMySQL();
            const db = new MySQL({ host: "127.0.0.1", port: srv.port, user: "root", password: "secret" });
            try {
                await db.ping();
                const p = db.query("HANG");
                db[Symbol.dispose]();
                expect(db.closed).toBe(true);
                let err = null;
                try { await p; } catch (e) { err = e; }
                expect(err instanceof MySQLError).toBe(true);
                expect(err.code).toBe("CLOSED");

                // Unreferenced client with in-flight promise must stay alive until settled
                const p2 = new MySQL({ host: "127.0.0.1", port: srv.port, user: "root", password: "secret" }).query("SELECT TYPES");
                for (let i = 0; i < 1000; i++) new Array(64);
                const r2 = await p2;
                expect(r2.rows[0].i).toBe(42);
            } finally {
                srv.close();
            }
        });
    });
});

m.run();
