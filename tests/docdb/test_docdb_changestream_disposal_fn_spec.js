// covers: contract dyna:docdb.ChangeStream -- DynResource close/dispose/closed/Symbol.dispose/Symbol.asyncDispose contract
import { Database, ChangeStream } from "dyna:docdb";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-changestream-disposal");

m.fn("ChangeStream.DynResource", (t) => {
    t.it("supports close, dispose, closed, using, await using, idempotency, and bad receiver", async (a) => {
        const db = new Database();
        const col = db.collection("items");

        const s1 = col.watch();
        a.expect(s1.closed).toBe(false);
        const pending = s1.next();
        s1.dispose();
        s1.dispose();
        s1.close();
        a.expect(s1.closed).toBe(true);
        const r = await pending;
        a.expect(r.done).toBe(true);

        let s2ref;
        {
            using s2 = col.watch();
            s2ref = s2;
            a.expect(s2.closed).toBe(false);
        }
        a.expect(s2ref.closed).toBe(true);

        let s3ref;
        {
            await using s3 = col.watch();
            s3ref = s3;
            a.expect(s3.closed).toBe(false);
        }
        a.expect(s3ref.closed).toBe(true);

        // col.drop() invalidation with 2 pending waiters + $match filtering drop must not leak async_users
        const dc = db.collection("dropme");
        await dc.insertOne({ a: 1 });
        const ws1 = dc.watch();
        const wp1 = ws1.next();
        const wp2 = ws1.next();
        const wsF = dc.watch([{ $match: { operationType: "insert" } }]);
        const wpF = wsF.next();
        dc.drop();
        const [wr1, wr2, wrF] = await Promise.all([wp1, wp2, wpF]);
        a.expect(wr1.value.operationType).toBe("drop");
        a.expect(wr2.value.operationType).toBe("invalidate");
        a.expect(wrF.value.operationType).toBe("invalidate");
        a.expect(ws1.closed).toBe(true);
        a.expect(wsF.closed).toBe(true);

        const idle = col.watch();
        a.expect(idle.closed).toBe(false);

        // Pending waiter AND already-closed stream collected alongside their databases (GC cycle safety)
        for (let i = 0; i < 3; i++) {
            (() => {
                const db2 = new Database();
                const s4 = db2.collection("c").watch();
                s4.next();
            })();
            (() => {
                const db3 = new Database();
                const s5 = db3.collection("c").watch();
                s5.close();
            })();
        }
        if (typeof globalThis.gc === "function") globalThis.gc();

        a.expect(() => ChangeStream.prototype.dispose.call({})).toThrow(TypeError);
        a.expect(() => ChangeStream.prototype[Symbol.dispose].call({})).toThrow(TypeError);
        a.expect(() => ChangeStream.prototype[Symbol.asyncDispose].call({})).toThrow(TypeError);
        a.expect(() => Object.getOwnPropertyDescriptor(ChangeStream.prototype, "closed").get.call({})).toThrow(TypeError);
        db.close();
        a.expect(idle.closed).toBe(true);
    });
});

m.run();
