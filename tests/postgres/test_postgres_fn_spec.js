// covers: contract dyna:postgres.* -- function-level spec for PostgreSQL wire v3, auth, queries, COPY, and options
import { describeModule, verify } from "dyna:test";
import { TCPServer } from "dyna:net";
import { PostgreSQL } from "dyna:postgres";

const m = describeModule("dyna:postgres");
const td = new TextDecoder();

// ============================================================================
// Loopback PostgreSQL Wire v3.0 / v3.2 Mock Server (127.0.0.1:0)
// ============================================================================

function toBytes(s) {
    const u = new Uint8Array(s.length);
    for (let i = 0; i < s.length; i++) u[i] = s.charCodeAt(i) & 0xff;
    return u;
}

function fromLatin1(u8) {
    let s = "";
    for (let i = 0; i < u8.length; i++) s += String.fromCharCode(u8[i]);
    return s;
}

function i32(v) {
    return String.fromCharCode(
        (v >>> 24) & 0xff,
        (v >>> 16) & 0xff,
        (v >>> 8) & 0xff,
        v & 0xff
    );
}

function i16(v) {
    return String.fromCharCode((v >>> 8) & 0xff, v & 0xff);
}

function rd32(s, at) {
    return (
        (s.charCodeAt(at) << 24) |
        (s.charCodeAt(at + 1) << 16) |
        (s.charCodeAt(at + 2) << 8) |
        s.charCodeAt(at + 3)
    ) >>> 0;
}

function cstr(s) {
    return s + "\0";
}

function pgMsg(type, body) {
    return type + i32(body.length + 4) + body;
}

function rowDesc(cols) {
    let b = i16(cols.length);
    for (const col of cols) {
        const fmt = col.fmt || 0;
        b += cstr(col.name) + i32(0) + i16(0) + i32(col.oid) + i16(0xffff) + i32(0xffffffff) + i16(fmt);
    }
    return pgMsg("T", b);
}

function dataRow(vals) {
    let b = i16(vals.length);
    for (const v of vals) {
        if (v === null) b += i32(0xffffffff);
        else b += i32(v.length) + v;
    }
    return pgMsg("D", b);
}

function makePgBackend(opts = {}) {
    const bufs = new Map();
    const states = new Map();
    const srv = new TCPServer({ port: 0 });
    const log = {
        starts: [],
        queries: [],
        cancels: [],
        copyChunks: [],
        terminated: false,
    };

    function startupOk(conn, st) {
        let out = "";
        if (opts.downgradeTo30 && st.version === 196610) {
            out += pgMsg("v", i32(0) + i32(0));
        }
        out += pgMsg("R", i32(0));
        out += pgMsg("S", cstr("server_version") + cstr("18.1"));
        out += pgMsg("S", cstr("DateStyle") + cstr("ISO, MDY"));
        out += pgMsg("S", cstr("IntervalStyle") + cstr("postgres"));
        out += pgMsg("S", cstr("client_encoding") + cstr("UTF8"));
        if (opts.readOnly) {
            out += pgMsg("S", cstr("default_transaction_read_only") + cstr("on"));
        } else {
            out += pgMsg("S", cstr("default_transaction_read_only") + cstr("off"));
        }
        if (opts.inHotStandby !== undefined) {
            out += pgMsg("S", cstr("in_hot_standby") + cstr(opts.inHotStandby ? "on" : "off"));
        }
        const cancelKey = opts.key32 ? "k".repeat(32) : "abcd";
        out += pgMsg("K", i32(opts.backendPid || 4242) + cancelKey);
        out += pgMsg("Z", "I");
        conn.write(toBytes(out));
    }

    function executeSql(sql, params, st, extended) {
        const z = extended ? "" : pgMsg("Z", st.tx);

        if (/^BEGIN\b/i.test(sql)) {
            st.tx = "T";
            return pgMsg("C", cstr("BEGIN")) + (extended ? "" : pgMsg("Z", "T"));
        }
        if (/^COMMIT\b/i.test(sql)) {
            st.tx = "I";
            st.cursorRows = null;
            return pgMsg("C", cstr("COMMIT")) + (extended ? "" : pgMsg("Z", "I"));
        }
        if (/^ROLLBACK\b/i.test(sql)) {
            st.tx = "I";
            st.cursorRows = null;
            return pgMsg("C", cstr("ROLLBACK")) + (extended ? "" : pgMsg("Z", "I"));
        }
        if (/^DECLARE\b/i.test(sql)) {
            st.cursorRows = ["1", "2", "3", "4", "5"];
            st.cursorPos = 0;
            return pgMsg("C", cstr("DECLARE CURSOR")) + z;
        }
        if (/^FETCH FORWARD (\d+)/i.test(sql)) {
            const want = parseInt(RegExp.$1, 10);
            const rows = st.cursorRows || [];
            const slice = rows.slice(st.cursorPos, st.cursorPos + want);
            st.cursorPos += slice.length;
            let out = rowDesc([{ name: "id", oid: 23 }]);
            for (const val of slice) out += dataRow([val]);
            out += pgMsg("C", cstr("FETCH " + slice.length)) + z;
            return out;
        }
        if (/^CLOSE\b/i.test(sql)) {
            st.cursorRows = null;
            return pgMsg("C", cstr("CLOSE CURSOR")) + z;
        }
        if (/^COPY .* FROM STDIN/i.test(sql)) {
            st.inCopyIn = true;
            st.copyRows = 0;
            return pgMsg("G", "\0" + i16(1) + i16(0));
        }
        if (/^COPY .* TO STDOUT/i.test(sql)) {
            return pgMsg("H", "\0" + i16(1) + i16(0)) +
                pgMsg("d", "row1\n") +
                pgMsg("d", "row2\n") +
                pgMsg("c", "") +
                pgMsg("C", cstr("COPY 2")) +
                z;
        }
        if (/^NOTIFY_AND_NOTICE/i.test(sql)) {
            return pgMsg("N", "S" + cstr("NOTICE") + "C" + cstr("00000") + "M" + cstr("hello notice") + "\0") +
                pgMsg("A", i32(4242) + cstr("events") + cstr("payload-1")) +
                pgMsg("C", cstr("SELECT 0")) +
                z;
        }
        if (/^SELECT_TYPES/i.test(sql)) {
            return rowDesc([
                { name: "i8", oid: 20 },
                { name: "num", oid: 1700 },
                { name: "dt", oid: 1082 },
                { name: "iv", oid: 1186 },
                { name: "js", oid: 3802 },
                { name: "arr", oid: 1007 },
                { name: "rng", oid: 3904 },
                { name: "bin", oid: 17 },
            ]) +
                dataRow([
                    "9007199254740993",
                    "123.45",
                    "2026-01-15",
                    "1 mon 2 days 00:00:03",
                    '{"ok":true}',
                    "{1,2,3}",
                    "[10,20)",
                    "\\x6869",
                ]) +
                pgMsg("C", cstr("SELECT 1")) +
                z;
        }
        if (/^SELECT_MANY/i.test(sql)) {
            let out = rowDesc([{ name: "n", oid: 23 }]);
            for (let i = 1; i <= 5; i++) out += dataRow([String(i)]);
            return out + pgMsg("C", cstr("SELECT 5")) + z;
        }
        if (/^SELECT_ECHO/i.test(sql)) {
            const v = params.length > 0 ? params[0] : "none";
            return rowDesc([{ name: "val", oid: 25 }]) +
                dataRow([v]) +
                pgMsg("C", cstr("SELECT 1")) +
                z;
        }
        if (/^SELECT_ERR/i.test(sql)) {
            return pgMsg("E", "S" + cstr("ERROR") + "V" + cstr("ERROR") +
                "C" + cstr("42601") + "M" + cstr("syntax error mock") + "\0") + z;
        }
        if (/^SELECT_SLOW/i.test(sql)) {
            return null;
        }
        return rowDesc([{ name: "v", oid: 23 }]) +
            dataRow(["1"]) +
            pgMsg("C", cstr("SELECT 1")) +
            z;
    }

    srv.start({
        data: (conn, chunk) => {
            bufs.set(conn, (bufs.get(conn) || "") + fromLatin1(chunk));
            let st = states.get(conn);
            if (!st) {
                st = {
                    started: false,
                    authed: false,
                    version: 0,
                    tx: "I",
                    lastSql: "",
                    lastParams: [],
                    skipping: false,
                    inCopyIn: false,
                    copyRows: 0,
                    cursorRows: null,
                    cursorPos: 0,
                    stmts: new Map(),
                };
                states.set(conn, st);
            }
            for (;;) {
                const s = bufs.get(conn);
                if (!st.started) {
                    if (s.length < 4) return;
                    const len = rd32(s, 0);
                    if (s.length < len) return;
                    const pkt = s.slice(0, len);
                    bufs.set(conn, s.slice(len));
                    const code = rd32(pkt, 4);
                    if (code === 80877102) {
                        log.cancels.push({ pid: rd32(pkt, 8), keyLen: len - 12 });
                        conn.close();
                        return;
                    }
                    if (code === 80877103) {
                        conn.write(toBytes("N"));
                        continue;
                    }
                    st.started = true;
                    st.version = code;
                    log.starts.push(code);
                    if (opts.auth === "cleartext") {
                        conn.write(toBytes(pgMsg("R", i32(3))));
                        return;
                    }
                    if (opts.auth === "md5") {
                        conn.write(toBytes(pgMsg("R", i32(5) + "salt")));
                        return;
                    }
                    if (opts.auth === "scram-skip-final") {
                        conn.write(toBytes(pgMsg("R", i32(10) + cstr("SCRAM-SHA-256") + "\0")));
                        return;
                    }
                    st.authed = true;
                    startupOk(conn, st);
                    continue;
                }
                if (s.length < 5) return;
                const type = s[0];
                const len = rd32(s, 1);
                if (s.length < len + 1) return;
                const body = s.slice(5, len + 1);
                bufs.set(conn, s.slice(len + 1));

                if (type === "X") {
                    log.terminated = true;
                    return;
                }
                if (!st.authed && type === "p") {
                    if (opts.auth === "scram-skip-final") {
                        conn.write(toBytes(pgMsg("R", i32(0)) + pgMsg("Z", "I")));
                        return;
                    }
                    st.authed = true;
                    startupOk(conn, st);
                    continue;
                }
                if (st.skipping) {
                    if (type === "S") {
                        st.skipping = false;
                        conn.write(toBytes(pgMsg("Z", st.tx)));
                    }
                    continue;
                }
                if (st.inCopyIn) {
                    if (type === "d") {
                        log.copyChunks.push(body);
                        st.copyRows++;
                        continue;
                    }
                    if (type === "c") {
                        st.inCopyIn = false;
                        conn.write(toBytes(pgMsg("C", cstr("COPY " + st.copyRows)) + pgMsg("Z", st.tx)));
                        continue;
                    }
                    if (type === "f") {
                        st.inCopyIn = false;
                        const reason = body.slice(0, -1);
                        conn.write(toBytes(pgMsg("E", "S" + cstr("ERROR") + "C" + cstr("57014") +
                            "M" + cstr(reason) + "\0") + pgMsg("Z", st.tx)));
                        continue;
                    }
                    continue;
                }
                if (type === "Q") {
                    const sql = body.slice(0, -1);
                    log.queries.push({ kind: "simple", sql });
                    const out = executeSql(sql, [], st, false);
                    if (out) conn.write(toBytes(out));
                    continue;
                }
                if (type === "P") {
                    const nameEnd = body.indexOf("\0");
                    const stmtName = body.slice(0, nameEnd);
                    const sqlStart = nameEnd + 1;
                    const sql = body.slice(sqlStart, body.indexOf("\0", sqlStart));
                    st.lastSql = sql;
                    if (stmtName) st.stmts.set(stmtName, sql);
                    conn.write(toBytes(pgMsg("1", "")));
                    continue;
                }
                if (type === "B") {
                    const pEnd = body.indexOf("\0");
                    const sStart = pEnd + 1;
                    const sEnd = body.indexOf("\0", sStart);
                    const stmtName = body.slice(sStart, sEnd);
                    if (stmtName && st.stmts.has(stmtName)) st.lastSql = st.stmts.get(stmtName);
                    let at = sEnd + 1;
                    const nfmt = (body.charCodeAt(at) << 8) | body.charCodeAt(at + 1);
                    at += 2 + nfmt * 2;
                    const np = (body.charCodeAt(at) << 8) | body.charCodeAt(at + 1);
                    at += 2;
                    const params = [];
                    for (let i = 0; i < np; i++) {
                        const l = rd32(body, at);
                        at += 4;
                        if (l === 0xffffffff) {
                            params.push(null);
                        } else {
                            params.push(body.slice(at, at + l));
                            at += l;
                        }
                    }
                    st.lastParams = params;
                    log.queries.push({ kind: "extended", sql: st.lastSql, params });
                    conn.write(toBytes(pgMsg("2", "")));
                    continue;
                }
                if (type === "D") {
                    conn.write(toBytes(pgMsg("n", "")));
                    continue;
                }
                if (type === "E") {
                    if (/^PIPE_ERR/i.test(st.lastSql)) {
                        st.skipping = true;
                        conn.write(toBytes(pgMsg("E", "S" + cstr("ERROR") + "V" + cstr("ERROR") +
                            "C" + cstr("42601") + "M" + cstr("pipeline error") + "\0")));
                        continue;
                    }
                    const out = executeSql(st.lastSql, st.lastParams, st, true);
                    if (out) conn.write(toBytes(out));
                    continue;
                }
                if (type === "S") {
                    conn.write(toBytes(pgMsg("Z", st.tx)));
                    continue;
                }
                if (type === "C") {
                    conn.write(toBytes(pgMsg("3", "")));
                    continue;
                }
            }
        },
        close: (conn) => {
            bufs.delete(conn);
            states.delete(conn);
        },
    });

    return {
        srv,
        log,
        get port() { return srv.port; },
        close() { srv.close(); },
    };
}

let sharedPg = null;

m.beforeAll(() => {
    sharedPg = makePgBackend({ backendPid: 4242 });
});

m.afterAll(() => {
    if (sharedPg) {
        try { sharedPg.close(); } catch (_) {}
        sharedPg = null;
    }
});

// ============================================================================
// PostgreSQL
// ============================================================================

m.cls("PostgreSQL", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts option bags, URL strings, and URL objects", (a) => {
            const p1 = new PostgreSQL({
                host: "127.0.0.1",
                port: sharedPg.port,
                user: "u",
                password: "pw",
                database: "db",
                applicationName: "fn-spec",
                tls: false,
                raw: false,
                bytes: false,
                textResults: false,
                statementCacheSize: 32,
                prepareAfter: 2,
                bigint: false,
                numeric: "string",
                dates: "string",
                json: "string",
                arrays: "string",
                ranges: "string",
                targetSessionAttrs: "any",
                loadBalanceHosts: "disable",
                env: false,
                insecureAuth: false,
                channelBinding: "prefer",
                maxProtocolVersion: "3.0",
                minProtocolVersion: "3.0",
                sslNegotiation: "postgres",
                maxMessageBytes: 1024 * 1024,
                maxResultBytes: 1024 * 1024,
                maxPending: 64,
                queryTimeoutMs: 5000,
                connectTimeoutMs: 2000,
            });
            try {
                a.expect(p1).toBeInstanceOf(PostgreSQL);
                a.expect(p1.closed).toBe(false);
                a.expect(p1.protocolVersion).toBeNull();
            } finally {
                p1.close();
            }

            const pUrl = new PostgreSQL("postgresql://u:pw@127.0.0.1:" + sharedPg.port + "/db?application_name=spec", { env: false });
            try {
                a.expect(pUrl.closed).toBe(false);
            } finally {
                pUrl.close();
            }

            const pUrlObj = new PostgreSQL({
                url: new URL("postgres://u:pw@127.0.0.1:" + sharedPg.port + "/db"),
                env: false,
            });
            try {
                a.expect(pUrlObj.closed).toBe(false);
            } finally {
                pUrlObj.close();
            }
        });

        t.it("rejects unknown keys, duplicate url, invalid enums, ca without tls, and bad URLs", (a) => {
            a.expect(() => new PostgreSQL({ host: "127.0.0.1", usr: "x" }))
                .toThrow({ type: TypeError, message: /unknown option "usr"/ });

            verify.rejectsAll(a, (fn) => fn(), [
                () => new PostgreSQL("postgres://127.0.0.1:5432/db", { url: "postgres://127.0.0.1:5432/db" }),
                () => new PostgreSQL({ host: "127.0.0.1", port: 1, ca: "/ca.pem", env: false }),
                () => new PostgreSQL({ host: "127.0.0.1", port: 1, sslNegotiation: "direct", env: false }),
                () => new PostgreSQL({ host: "127.0.0.1", port: 1, maxProtocolVersion: "3.1", env: false }),
                () => new PostgreSQL({ host: "127.0.0.1", port: 1, minProtocolVersion: "4.0", env: false }),
                () => new PostgreSQL({ host: "127.0.0.1", port: 1, sslNegotiation: "Direct", env: false }),
                () => new PostgreSQL({ url: "postgres://127.0.0.1:5432/db?bad_key=1", env: false }),
                () => new PostgreSQL({ url: "postgres://127.0.0.1:5432/db%00x", env: false }),
            ], TypeError);

            verify.rejectsAll(a, (opts) => {
                const p = new PostgreSQL({ host: "127.0.0.1", port: 1, env: false, ...opts });
                p.close();
            }, [
                { minProtocolVersion: "3.2", maxProtocolVersion: "3.0" },
                { targetSessionAttrs: "invalid-attr" },
                { loadBalanceHosts: "roundrobin" },
                { url: "postgres://127.0.0.1:5432/db?sslmode=prefer" },
                { url: "postgres://127.0.0.1:5432/db?sslmode=allow" },
            ], RangeError);
        });

        t.it("survives hostile arguments and throwing getters without crashing", (a) => {
            verify.hostileArgs(a, (arg) => {
                const p = new PostgreSQL(arg);
                p.close();
            });
            const boom = new Error("pg-getter-boom");
            const opts = { host: "127.0.0.1", port: 1, env: false };
            Object.defineProperty(opts, "password", {
                enumerable: true,
                get() { throw boom; },
            });
            a.expect(() => new PostgreSQL(opts)).toThrow(/pg-getter-boom/);
        });
    });

    c.fn("query", (t) => {
        t.it("runs simple and extended parameterized queries and enforces opts.maxRows", async (a) => {
            const p = new PostgreSQL({ host: "127.0.0.1", port: sharedPg.port, user: "u", env: false });
            try {
                const rSimple = await p.query("SELECT 1");
                a.expect(rSimple.rows).toEqual([{ v: 1 }]);
                a.expect(rSimple.command).toBe("SELECT 1");
                a.expect(rSimple.rowCount).toBe(1);

                const rExt = await p.query("SELECT_ECHO $1", ["hello-param"]);
                a.expect(rExt.rows).toEqual([{ val: "hello-param" }]);

                const rNull = await p.query("SELECT_ECHO $1", [null]);
                a.expect(rNull.rows).toEqual([{ val: null }]);

                await a.rejects(() => p.query("SELECT_MANY", undefined, { maxRows: 2 }), /maxRows/);
                // Connection remains usable after maxRows rejection
                const rAfter = await p.query("SELECT 1");
                a.expect(rAfter.rows).toEqual([{ v: 1 }]);

                // Server ERROR response rejects cleanly and leaves connection usable
                await a.rejects(() => p.query("SELECT_ERR"), /syntax error mock/);
                a.expect((await p.query("SELECT 1")).rowCount).toBe(1);
            } finally {
                p.close();
            }
        });

        t.it("decodes bigint, numeric, dates, json, arrays, ranges, bytes, and raw rows", async (a) => {
            class NumBox {
                constructor(text) {
                    this.text = text;
                }
            }
            const p = new PostgreSQL({
                host: "127.0.0.1",
                port: sharedPg.port,
                user: "u",
                env: false,
                textResults: true,
                bigint: true,
                numeric: NumBox,
                dates: "date",
                json: "parse",
                arrays: "array",
                ranges: "object",
                bytes: true,
            });
            const pRaw = new PostgreSQL({
                host: "127.0.0.1",
                port: sharedPg.port,
                user: "u",
                env: false,
                raw: true,
            });
            try {
                const res = await p.query("SELECT_TYPES");
                const row = res.rows[0];
                a.expect(row.i8).toBe(9007199254740993n);
                a.expect(row.num).toBeInstanceOf(NumBox);
                a.expect(row.num.text).toBe("123.45");
                a.expect(row.dt).toBeInstanceOf(Date);
                a.expect(row.dt.toISOString().slice(0, 10)).toBe("2026-01-15");
                a.expect(row.iv).toEqual({ months: 1, days: 2, microseconds: 3000000 });
                a.expect(row.js).toEqual({ ok: true });
                a.expect(row.arr).toEqual([1, 2, 3]);
                a.expect(row.rng).toEqual({
                    empty: false,
                    lower: 10,
                    upper: 20,
                    lowerInclusive: true,
                    upperInclusive: false,
                });
                a.expect(row.bin).toBeInstanceOf(Uint8Array);
                a.expect(td.decode(row.bin)).toBe("hi");

                const rawRes = await pRaw.query("SELECT 1");
                a.expect(rawRes.rows[0].v).toBe("1");
            } finally {
                p.close();
                pRaw.close();
            }
        });

        t.it("enforces insecureAuth for cleartext/MD5 and rejects skipped SCRAM final", async (a) => {
            const clearSrv = makePgBackend({ auth: "cleartext" });
            const md5Srv = makePgBackend({ auth: "md5" });
            const scramSrv = makePgBackend({ auth: "scram-skip-final" });
            const pClearRefused = new PostgreSQL({ host: "127.0.0.1", port: clearSrv.port, user: "u", password: "pw", env: false });
            const pClearOk = new PostgreSQL({ host: "127.0.0.1", port: clearSrv.port, user: "u", password: "pw", env: false, insecureAuth: true });
            const pMd5Refused = new PostgreSQL({ host: "127.0.0.1", port: md5Srv.port, user: "u", password: "pw", env: false });
            const pMd5Ok = new PostgreSQL({ host: "127.0.0.1", port: md5Srv.port, user: "u", password: "pw", env: false, insecureAuth: true });
            const pScramBad = new PostgreSQL({ host: "127.0.0.1", port: scramSrv.port, user: "u", password: "pw", env: false });
            try {
                await a.rejects(() => pClearRefused.query("SELECT 1"));
                a.expect((await pClearOk.query("SELECT 1")).rowCount).toBe(1);

                await a.rejects(() => pMd5Refused.query("SELECT 1"));
                a.expect((await pMd5Ok.query("SELECT 1")).rowCount).toBe(1);

                await a.rejects(() => pScramBad.query("SELECT 1"));
            } finally {
                pClearRefused.close();
                pClearOk.close();
                pMd5Refused.close();
                pMd5Ok.close();
                pScramBad.close();
                clearSrv.close();
                md5Srv.close();
                scramSrv.close();
            }
        });

        t.it("supports targetSessionAttrs failover and queryTimeoutMs", async (a) => {
            const roSrv = makePgBackend({ readOnly: true, inHotStandby: true });
            const rwSrv = makePgBackend({ readOnly: false, inHotStandby: false });
            const pFailover = new PostgreSQL({
                url: "postgresql://u@127.0.0.1:" + roSrv.port + ",127.0.0.1:" + rwSrv.port + "/db",
                env: false,
                targetSessionAttrs: "read-write",
                loadBalanceHosts: "disable",
            });
            const pSlow = new PostgreSQL({
                host: "127.0.0.1",
                port: sharedPg.port,
                user: "u",
                env: false,
                queryTimeoutMs: 150,
            });
            try {
                a.expect((await pFailover.query("SELECT 1")).rowCount).toBe(1);
                a.expect(rwSrv.log.queries.length).toBeGreaterThanOrEqual(1);
                await a.rejects(() => pSlow.query("SELECT_SLOW"), /timed out|timeout/i);
            } finally {
                pFailover.close();
                pSlow.close();
                roSrv.close();
                rwSrv.close();
            }
        });
    });

    c.fn("pipeline", (t) => {
        t.it("executes batched statements in one Sync and reports mid-pipeline errors", async (a) => {
            const p = new PostgreSQL({ host: "127.0.0.1", port: sharedPg.port, user: "u", env: false });
            try {
                const res = await p.pipeline([
                    ["SELECT_ECHO $1", ["first"]],
                    ["SELECT_ECHO $1", ["second"]],
                ]);
                a.expect(res.length).toBe(2);
                a.expect(res[0].rows).toEqual([{ val: "first" }]);
                a.expect(res[1].rows).toEqual([{ val: "second" }]);

                const errRes = await p.pipeline([
                    ["SELECT_ECHO $1", ["ok"]],
                    ["PIPE_ERR"],
                    ["SELECT_ECHO $1", ["skipped"]],
                ]);
                a.expect(errRes.length).toBe(3);
                a.expect(errRes[0].rows).toEqual([{ val: "ok" }]);
                a.expect(errRes[1]).toBeInstanceOf(Error);
                a.expect(errRes[2]).toBeInstanceOf(Error);

                a.expect(() => p.pipeline([])).toThrow(TypeError);
                a.expect(() => p.pipeline("SELECT 1")).toThrow(TypeError);
            } finally {
                p.close();
            }
        });
    });

    c.fn("cancel", (t) => {
        t.it("sends CancelRequest with backendPid and cancel key over a fresh connection", async (a) => {
            const srv = makePgBackend({ backendPid: 7777 });
            const p = new PostgreSQL({ host: "127.0.0.1", port: srv.port, user: "u", env: false });
            try {
                await p.query("SELECT 1");
                a.expect(p.backendPid).toBe(7777);
                p.cancel();
                let waited = 0;
                while (srv.log.cancels.length === 0 && waited < 2000) {
                    await new Promise((res) => {
                        let tm = null;
                        tm = setTimeout(() => {
                            clearTimeout(tm);
                            res();
                        }, 20);
                    });
                    waited += 20;
                }
                a.expect(srv.log.cancels.length).toBeGreaterThanOrEqual(1);
                a.expect(srv.log.cancels[0].pid).toBe(7777);
                a.expect(srv.log.cancels[0].keyLen).toBe(4);
            } finally {
                p.close();
                srv.close();
            }
        });
    });

    c.fn("on", (t) => {
        t.it("receives notice and notification events and returns this", async (a) => {
            const p = new PostgreSQL({ host: "127.0.0.1", port: sharedPg.port, user: "u", env: false });
            try {
                const notices = [];
                const notifications = [];
                a.expect(p.on("notice", (n) => notices.push(n))).toBe(p);
                a.expect(p.on("notification", (n) => notifications.push(n))).toBe(p);
                a.expect(p.on("error", () => {})).toBe(p);

                await p.query("NOTIFY_AND_NOTICE");
                a.expect(notices.length).toBe(1);
                a.expect(notifications.length).toBe(1);
                a.expect(notifications[0].channel).toBe("events");
                a.expect(notifications[0].payload).toBe("payload-1");

                verify.rejectsAll(a, (ev) => p.on(ev, () => {}), [
                    "unknown",
                    "data",
                ], RangeError);
                a.expect(() => p.on("notice")).toThrow(TypeError);
            } finally {
                p.close();
            }
        });
    });

    c.fn("queryIter", (t) => {
        t.it("streams cursor rows lazily with batch/maxRows and rolls back on break", async (a) => {
            const p = new PostgreSQL({ host: "127.0.0.1", port: sharedPg.port, user: "u", env: false });
            try {
                const all = [];
                for await (const row of p.queryIter("SELECT id FROM t", undefined, { batch: 2 })) {
                    all.push(row.id);
                }
                a.expect(all).toEqual([1, 2, 3, 4, 5]);
                a.expect(p.transactionStatus).toBe("I");

                const capped = [];
                for await (const row of p.queryIter("SELECT id FROM t", undefined, { batch: 2, maxRows: 3 })) {
                    capped.push(row.id);
                }
                a.expect(capped).toEqual([1, 2, 3]);
                a.expect(p.transactionStatus).toBe("I");

                const early = [];
                for await (const row of p.queryIter("SELECT id FROM t", undefined, { batch: 2 })) {
                    early.push(row.id);
                    if (early.length === 2) break;
                }
                a.expect(early).toEqual([1, 2]);
                a.expect(p.transactionStatus).toBe("I");
            } finally {
                p.close();
            }
        });
    });

    c.fn("copyFrom", (t) => {
        t.it("streams string, bytes, and async iterable sources and handles CopyFail", async (a) => {
            const srv = makePgBackend();
            const p = new PostgreSQL({ host: "127.0.0.1", port: srv.port, user: "u", env: false });
            try {
                const r1 = await p.copyFrom("COPY t FROM STDIN", "a\nb\n");
                a.expect(r1.command).toBe("COPY 1");
                a.expect(r1.rowCount).toBe(1);

                async function* gen() {
                    yield "c\n";
                    yield new TextEncoder().encode("d\n");
                }
                const r2 = await p.copyFrom("COPY t FROM STDIN", gen(), { highWaterMark: 4096 });
                a.expect(r2.command).toBe("COPY 2");
                a.expect(r2.rowCount).toBe(2);

                async function* badGen() {
                    yield "ok\n";
                    throw new Error("source-exploded");
                }
                await a.rejects(() => p.copyFrom("COPY t FROM STDIN", badGen()), /source-exploded/);
                // Connection remains usable after CopyFail
                a.expect((await p.query("SELECT 1")).rowCount).toBe(1);
            } finally {
                p.close();
                srv.close();
            }
        });
    });

    c.fn("copyTo", (t) => {
        t.it("streams COPY TO STDOUT chunks and rejects non-COPY SQL", async (a) => {
            const p = new PostgreSQL({ host: "127.0.0.1", port: sharedPg.port, user: "u", env: false });
            try {
                a.expect(() => p.copyTo("SELECT 1")).toThrow(TypeError);

                const chunks = [];
                for await (const chunk of p.copyTo("COPY t TO STDOUT", { highWaterMark: 4096 })) {
                    a.expect(chunk).toBeInstanceOf(Uint8Array);
                    chunks.push(td.decode(chunk));
                }
                a.expect(chunks).toEqual(["row1\n", "row2\n"]);

                // Early break discards remaining chunks cleanly
                const it = p.copyTo("COPY t TO STDOUT");
                const first = await it.next();
                a.expect(first.done).toBe(false);
                await it.return();
                a.expect((await p.query("SELECT 1")).rowCount).toBe(1);
            } finally {
                p.close();
            }
        });
    });

    c.fn("properties", (t) => {
        t.it("exposes ready, protocolVersion, statementCache, pending, backendPid, transactionStatus, and parameters", async (a) => {
            const srv32 = makePgBackend({ downgradeTo30: false, key32: true, backendPid: 9191 });
            const srvDown = makePgBackend({ downgradeTo30: true, backendPid: 9292 });
            const p = new PostgreSQL({
                host: "127.0.0.1",
                port: srv32.port,
                user: "u",
                env: false,
                maxProtocolVersion: "3.2",
                statementCacheSize: 8,
                prepareAfter: 2,
            });
            const pDown = new PostgreSQL({
                host: "127.0.0.1",
                port: srvDown.port,
                user: "u",
                env: false,
                maxProtocolVersion: "3.2",
            });
            try {
                a.expect(p.ready).toBe(false);
                a.expect(p.protocolVersion).toBeNull();

                // Run the same parameterized SQL 3 times to trigger prepared statement caching
                await p.query("SELECT_ECHO $1", ["a"]);
                await p.query("SELECT_ECHO $1", ["b"]);
                await p.query("SELECT_ECHO $1", ["c"]);

                a.expect(p.ready).toBe(true);
                a.expect(p.protocolVersion).toBe("3.2");
                a.expect(p.backendPid).toBe(9191);
                a.expect(p.transactionStatus).toBe("I");
                a.expect(p.pending).toBe(0);
                a.expect(p.parameters.server_version).toBe("18.1");
                a.expect(p.parameters.client_encoding).toBe("UTF8");

                const cache = p.statementCache;
                a.expect(cache.max).toBe(8);
                a.expect(cache.prepareAfter).toBe(2);
                a.expect(cache.size).toBeGreaterThanOrEqual(1);
                a.expect(cache.preparedHits).toBeGreaterThanOrEqual(1);
                a.expect(typeof cache.unnamed).toBe("number");

                // Protocol 3.2 -> 3.0 NegotiateProtocolVersion downgrade
                await pDown.query("SELECT 1");
                a.expect(pDown.protocolVersion).toBe("3.0");
                a.expect(pDown.backendPid).toBe(9292);
            } finally {
                p.close();
                pDown.close();
                srv32.close();
                srvDown.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, closed, and prototype integrity", (a) => {
            const p1 = new PostgreSQL({ host: "127.0.0.1", port: sharedPg.port, user: "u", env: false });
            a.expect(p1.closed).toBe(false);
            p1.close();
            a.expect(p1.closed).toBe(true);
            p1.close();
            a.expect(p1.closed).toBe(true);

            const p2 = new PostgreSQL({ host: "127.0.0.1", port: sharedPg.port, user: "u", env: false });
            p2.dispose();
            a.expect(p2.closed).toBe(true);

            const p3 = new PostgreSQL({ host: "127.0.0.1", port: sharedPg.port, user: "u", env: false });
            p3[Symbol.dispose]();
            a.expect(p3.closed).toBe(true);

            verify.prototypeIntegrity(a, () => {
                const p4 = new PostgreSQL({ host: "127.0.0.1", port: sharedPg.port, user: "u", env: false });
                p4.close();
            });
        });
    });
});

m.run();
