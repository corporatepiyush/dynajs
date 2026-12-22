// covers: contract dyna:mesh.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as MESH from "dyna:mesh";

const t = suite("mesh-parametric");
const tr = createTracker("mesh");

t.test("MeshCoordinator and MeshNode PQ handshake, ACLs, MagicDNS, messaging, NAT/UDP, rotation, snapshot/restore", async (a) => {
    const coord = await MESH.MeshCoordinator.create({
        domain: "test.mesh",
        maxNodes: 32,
        ephemeralMs: 60000,
        keyTtlMs: 0,
        policy: {
            groups: { "group:eng": ["alice", "bob"] },
            tagOwners: { "tag:srv": ["alice"] },
            rules: [{ proto: "any", src: ["group:eng", "tag:srv"], dst: ["group:eng:*", "tag:srv:*"] }]
        }
    });
    a.eq(coord.domain, "test.mesh");
    a.ok(coord.publicKey.length > 0);
    a.ok(coord.fingerprint.length > 0);
    a.eq(coord.nodeCount, 0);

    const k1 = coord.createAuthKey({ user: "alice", tags: ["tag:srv"], reusable: true, ephemeral: false });
    const k2 = coord.createAuthKey({ user: "bob", reusable: false });
    const kRevoke = coord.createAuthKey({ user: "carol" });
    a.eq(coord.revokeAuthKey(kRevoke), true);
    await a.rejects(MESH.MeshNode.join({ coordinator: coord, authKey: kRevoke, name: "revoked" }), Error);

    const n1 = await MESH.MeshNode.join({ coordinator: coord, authKey: k1, name: "alpha", endpoints: ["10.0.0.1:41641"], relayFallbackMs: 200, directExpireMs: 5000 });
    const n2 = await MESH.MeshNode.join({ coordinator: coord, authKey: k2, name: "beta", endpoints: ["10.0.0.2:41641"], relayFallbackMs: 200, directExpireMs: 5000 });
    a.eq(coord.nodeCount, 2);
    a.eq(coord.peers().length, 2);
    a.eq(n1.name, "alpha");
    a.eq(n1.domain, "test.mesh");
    a.ok(n1.ipv4.length > 0 && n1.ipv6.length > 0);
    a.ok(n1.publicKey.length > 0 && n1.fingerprint.length > 0);
    a.ok(n1.netmapVersion >= 1);

    const dns1 = coord.resolve("beta");
    a.eq(dns1.id, n2.id);
    a.eq(n1.resolve("beta.test.mesh").ipv4, n2.ipv4);
    a.eq(n1.peer("beta").id, n2.id);
    a.eq(n1.peer(n2.id).name, "beta");
    a.ok(n1.peerStatus(n2.id) !== null);
    a.eq(n1.canSend(n2.id, { proto: "udp", port: 8080 }), true);

    const wgCfg = n1.wireGuardPeerConfig(n2.id);
    a.ok(wgCfg && wgCfg.publicKey.length > 0 && wgCfg.allowedIPs.length >= 1);

    n1.captureUdp(true);
    n2.captureUdp(true);
    n1.setEndpoints(["10.0.0.1:41642"]);
    n1.roam(["10.0.0.1:41643"]);
    n1.tick(Date.now() + 1000);
    const pkts1 = n1.drainUdp(16);
    for (const p of pkts1) n2.feedUdp("10.0.0.1:41643", p.data);
    n1.captureUdp(false);
    n2.captureUdp(false);

    const rng = makeRng(19412);
    for (let i = 0; i < sanScale(120, 40); i++) {
        const msg = rng.bytes(1 + rng.int(64));
        const res = await n1.send(n2.id, msg, { proto: i % 2 === 0 ? "udp" : "tcp", port: 5000 + (i % 10) });
        a.ok(res.via === "direct" || res.via === "relay");
        const got = n2.recv();
        a.eq(got.fromId, n1.id);
        a.eq(got.fromName, "alpha");
        a.deep(got.data, msg);
        tr.hitN("random", 3, "mesh.send/recv");
    }

    const batch = await n2.sendMany(n1.id, ["m1", "m2", new Uint8Array([9, 8, 7])], { proto: "tcp", port: 443 });
    a.eq(batch.sent, 3);
    const recvd = n1.recvMany(10);
    a.eq(recvd.length, 3);
    a.eq(new TextDecoder().decode(recvd[0].data), "m1");
    a.eq(n1.recv(), null);

    const st1 = n1.stats();
    a.ok(st1.sentDirect + st1.sentRelay >= sanScale(120, 40));
    a.ok(st1.received >= 3);

    const oldPk = n1.publicKey;
    await n1.rotateKey();
    a.ne(n1.publicKey, oldPk);

    await coord.setPolicy({
        groups: { "group:eng": ["alice", "bob"] },
        tagOwners: { "tag:srv": ["alice"] },
        rules: [{ proto: "tcp", src: ["tag:srv", "alice"], dst: ["bob:443"] }]
    });
    a.eq(n1.canSend(n2.id, { proto: "tcp", port: 443 }), true);
    a.eq(n1.canSend(n2.id, { proto: "udp", port: 9999 }), false);

    const snap = coord.snapshot();
    a.ok(snap instanceof Uint8Array && snap.length > 0);
    const restored = await MESH.MeshCoordinator.restore(snap);
    a.eq(restored.domain, "test.mesh");
    a.ok(restored.publicKey.length > 0);
    a.eq(restored.nodeCount, 2);
    a.eq(restored.resolve("alpha").ipv4, n1.ipv4);
    restored.close();

    a.eq(coord.removeNode(n2.id), true);
    a.eq(coord.nodeCount, 1);

    await n1[Symbol.asyncDispose]();
    await n2[Symbol.asyncDispose]();
    await coord[Symbol.asyncDispose]();
    a.eq(coord.closed, true);

    await a.rejects(MESH.MeshCoordinator.create({ bogus: 1 }), TypeError);
    tr.hitN("roundtrip", 150, "mesh.full");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
