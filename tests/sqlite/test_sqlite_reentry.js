// covers: contract dyna:sqlite.SQLite -- reentrancy sweep (tests/lib/check_reentry.js): parameter arrays, rows,
// coercions and row getters close the database or run another statement mid-call
// timeout: 300
import { reentry } from "../lib/check_reentry.js";
import { SQLite } from "dyna:sqlite";

const db = (h) => {
    const d = new SQLite(":memory:");
    d.exec("create table t(a, b, c)");
    d.exec("insert into t values(1, 'x', x'00ff')");
    return { d, close: () => d.close(), actions: { query: () => d.query("select * from t"), insert: () => d.exec("insert into t values(2, 'y', null)"), drop: () => d.exec("drop table t") } };
};

await reentry("test_sqlite_reentry", {
    "query and exec parameters": async (h) => {
        const k = db(h), blob = h.buf(new Uint8Array(64).fill(7));
        return {
            run: () => {
                k.d.query(h.str("sql", "select * from t where a = ? or b = ? or c = ?"), h.w("params", [1, "x", blob]));
                k.d.exec("insert into t values(?, ?, ?)", h.w("ins", [3, "z", blob]));
            },
            close: k.close, actions: k.actions, expect: ["sql", "params[]"],
        };
    },
    // execMany refuses rows with accessors or proxies, so only the sql coercion can run code
    "execMany rows": async (h) => {
        const k = db(h), blob = h.buf(new Uint8Array(64).fill(9));
        const rows = [[1, "a", blob], [2, "b", blob]];
        return {
            run: () => k.d.execMany(h.str("sql", "insert into t values(?, ?, ?)"), rows),
            close: k.close, actions: k.actions, expect: ["sql"],
        };
    },
    "query rows behind a then on Object.prototype": async (h) => {
        const k = db(h);
        return { run: () => { h.armThen(); return Promise.resolve(k.d.query("select * from t")[0]); }, close: k.close, actions: k.actions };
    },
});
