// covers: contract dyna:wireguard.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as WG from "dyna:wireguard";
import * as E from "dyna:encoding";

const t = suite("wireguard-parametric");
const tr = createTracker("wireguard");

t.test("generateKeyPair, parseConfig parametric sweeps, and WireGuard device lifecycle", async (a) => {
    const rng = makeRng(8916);

    for (let i = 0; i < sanScale(120, 40); i++) {
        const kp = await WG.WireGuard.generateKeyPair();
        a.eq(E.base64Decode(kp.privateKey).length, 32);
        a.eq(E.base64Decode(kp.publicKey).length, 32);

        const mtu = 1280 + (i % 141);
        const port = 10000 + (i % 50000);
        const ini = [
            "[Interface]",
            `PrivateKey = ${kp.privateKey}`,
            `ListenPort = ${port}`,
            `Address = 10.0.0.${1 + (i % 200)}/24, fd00::${1 + (i % 200)}/64`,
            `MTU = ${mtu}`,
            "DNS = 1.1.1.1",
            "[Peer]",
            `PublicKey = ${kp.publicKey}`,
            `Endpoint = 127.0.0.1:${port + 1}`,
            "AllowedIPs = 10.0.0.2/32, fd00::2/128",
            `PersistentKeepalive = ${i % 60}`
        ].join("\n");
        const cfg = WG.WireGuard.parseConfig(ini);
        a.eq(cfg.privateKey, kp.privateKey);
        a.eq(cfg.listenPort, port);
        a.eq(cfg.mtu, mtu);
        a.eq(cfg.address.length, 2);
        a.eq(cfg.peers.length, 1);
        a.eq(cfg.peers[0].publicKey, kp.publicKey);
        a.eq(cfg.peers[0].allowedIPs.length, 2);
        tr.hitN("random", 4, "wg.keygen/parseConfig");
    }

    const kp1 = await WG.WireGuard.generateKeyPair();
    const kp2 = await WG.WireGuard.generateKeyPair();
    const kp3 = await WG.WireGuard.generateKeyPair();

    const wg = await WG.WireGuard.create({
        privateKey: kp1.privateKey,
        listenPort: 0,
        address: ["10.200.0.1/24", "fd00:200::1/64"],
        mtu: 1420,
        peers: [{ publicKey: kp2.publicKey, endpoint: "127.0.0.1:51820", allowedIPs: ["10.200.0.2/32"], persistentKeepalive: 0 }]
    });
    a.eq(wg.closed, false);
    a.eq(wg.publicKey, kp1.publicKey);
    a.ok(wg.listenPort > 0);
    a.eq(wg.tun, null);
    a.eq(wg.stats().peers, 1);

    await wg.addPeer({ publicKey: kp3.publicKey, allowedIPs: ["10.200.0.3/32"] });
    a.eq(wg.stats().peers, 2);
    a.eq(wg.removePeer(kp3.publicKey), true);
    a.eq(wg.removePeer(kp3.publicKey), false);
    a.eq(wg.stats().peers, 1);

    const listener = wg.listen(8080, () => {});
    a.eq(listener.port, 8080);
    a.throws(() => wg.listen(8080, () => {}), TypeError);
    listener.close();

    const udpSock = wg.udp(0, () => {});
    a.ok(udpSock.port > 0);
    a.eq(udpSock.send("hi", "192.0.2.99", 9999), false);
    a.throws(() => udpSock.send("hi", "not-an-ip", 9999), TypeError);
    udpSock.close();

    await a.rejects(wg.dial("192.0.2.99", 80), Error);

    await wg[Symbol.asyncDispose]();
    a.eq(wg.closed, true);

    a.throws(() => new WG.WireGuard(), TypeError);
    a.throws(() => WG.WireGuard.parseConfig("[Interface]\nBogusKey = 1\n"), SyntaxError);
    a.throws(() => WG.WireGuard.parseConfig("[Interface]\nMTU = 500\n"), SyntaxError);
    await a.rejects(WG.WireGuard.create({ privateKey: kp1.privateKey, bogus: 1 }), TypeError);
    await a.rejects(WG.WireGuard.create({ privateKey: "short", address: ["10.0.0.1/24"] }), TypeError);
    await a.rejects(WG.WireGuard.create({ privateKey: kp1.privateKey, address: ["10.0.0.1/24"], peers: [{ publicKey: kp2.publicKey, endpoint: "[::1]:51820", allowedIPs: ["10.0.0.2/32"] }] }), TypeError);
    tr.hitN("roundtrip", 40, "WireGuard.device");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
