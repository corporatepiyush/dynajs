// covers: dyna:wireguard.WireGuard.addPeer
// test_wireguard_close_in_getter.js -- close() from a peer option getter inside addPeer() is refused.
import { WireGuard } from "dyna:wireguard";
import { suite } from "../lib/kit.js";
import { trap, onGet, refused } from "../lib/inhook.js";

const t = suite("test_wireguard_close_in_getter");

t.test("addPeer: close from a peer getter is refused", async (a) => {
    const key = await WireGuard.generateKeyPair(), peer = await WireGuard.generateKeyPair();
    const wg = await WireGuard.create({ privateKey: key.privateKey, address: ["10.78.0.1/24"] });
    const h = trap(() => wg.close());
    const p = wg.addPeer(onGet(h, "publicKey", peer.publicKey, { allowedIPs: ["10.78.0.2/32"] }));
    refused(a, h);
    await p;
    wg.close();
}, { timeoutMs: 30000 });

await t.run();
