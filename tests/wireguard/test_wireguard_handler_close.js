// covers: dyna:wireguard.WireGuard -- a listen or udp handler closes its own listener, socket or device while it runs
import { suite } from "../lib/kit.js";
import { WireGuard } from "dyna:wireguard";
import { closingHook } from "../lib/closing_hook.js";

const t = suite("wireguard-handler-close");
const open = [];
t.after(() => { for (const w of open) w.close(); });
const wait = (ms) => new Promise((r) => setTimeout(r, ms));

async function pair() {
    const ka = await WireGuard.generateKeyPair(), kb = await WireGuard.generateKeyPair();
    const b = await WireGuard.create({ privateKey: kb.privateKey, address: ["10.77.0.2/24"], peers: [{ publicKey: ka.publicKey, allowedIPs: ["10.77.0.1/32"] }] });
    const a = await WireGuard.create({ privateKey: ka.privateKey, address: ["10.77.0.1/24"], peers: [{ publicKey: kb.publicKey, allowedIPs: ["10.77.0.0/24"], endpoint: "127.0.0.1:" + b.listenPort }] });
    open.push(a, b);
    return [a, b];
}

async function until(seen) { for (let i = 0; i < 300 && !seen.calls; i++) await wait(10); await wait(30); }

for (const what of ["device", "listener"]) {
    t.test("a listen handler closes its " + what, async (a) => {
        const [A, B] = await pair();
        let l;
        const h = closingHook(() => (what === "device" ? B.close() : l.close()));
        l = B.listen(7, h.take());
        const dial = A.dial("10.77.0.2", 7).then((c) => c.close(), () => {});
        await until(h.seen);
        a.eq(h.seen.calls, 1);
        a.eq(h.seen.after, 3);
        A.close(); B.close();
        await Promise.race([dial, wait(500)]);
    });
}

for (const what of ["device", "socket"]) {
    t.test("a udp handler closes its " + what, async (a) => {
        const [A, B] = await pair();
        let u;
        const h = closingHook(() => (what === "device" ? B.close() : u.close()));
        u = B.udp(9, h.take());
        const out = A.udp(10, () => {});
        for (let i = 0; i < 300 && !h.seen.calls; i++) { out.send(new Uint8Array([i & 255]), "10.77.0.2", 9); await wait(10); }
        await until(h.seen);
        a.eq(h.seen.calls, 1);
        a.eq(h.seen.after, 3);
        A.close(); B.close();
    });
}

await t.run();
