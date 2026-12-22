// covers: contract dyna:mesh.* -- function-level spec for MeshCoordinator and MeshNode PQ mesh, ACL, DNS, NAT
import { describeModule, verify } from "dyna:test";
import { MeshCoordinator, MeshNode } from "dyna:mesh";

const m = describeModule("dyna:mesh");
const dec = new TextDecoder();

// ============================================================================
// MeshCoordinator
// ============================================================================

m.cls("MeshCoordinator", (c) => {
    c.fn("constructor", (t) => {
        t.it("is private and throws TypeError on direct construction", (a) => {
            a.expect(() => new MeshCoordinator()).toThrow(TypeError);
            a.expect(() => MeshCoordinator()).toThrow(TypeError);
        });
    });

    c.fn("create", (t) => {
        t.it("creates a coordinator with defaults and full option bag", async (a) => {
            const defCoord = await MeshCoordinator.create();
            try {
                a.expect(defCoord).toBeInstanceOf(MeshCoordinator);
                a.expect(defCoord.domain).toBe("mesh.internal");
                a.expect(defCoord.publicKey.length).toBe(44);
                a.expect(defCoord.fingerprint.length).toBe(44);
                a.expect(defCoord.nodeCount).toBe(0);
                a.expect(typeof defCoord.version).toBe("number");
                a.expect(defCoord.closed).toBe(false);
            } finally {
                defCoord.close();
            }

            const coord = await MeshCoordinator.create({
                domain: "corp.mesh",
                maxNodes: 32,
                ephemeralMs: 60000,
                keyTtlMs: 3600000,
                policy: {
                    groups: { "group:eng": ["alice@corp", "bob@corp"] },
                    tagOwners: { "tag:web": ["alice@corp"], "tag:db": ["alice@corp"] },
                    hosts: { "db-alias": "100.64.0.0/10" },
                    rules: [
                        { proto: "any", src: ["tag:web"], dst: ["tag:db:5432"] },
                        { proto: "tcp", src: ["group:eng"], dst: ["group:eng:443"] },
                        { proto: "udp", src: ["group:eng"], dst: ["group:eng:8080"] },
                        { proto: "icmp", src: ["*"], dst: ["*:*"] },
                        { proto: "icmp6", src: ["*"], dst: ["*:*"] },
                    ],
                },
            });
            try {
                a.expect(coord.domain).toBe("corp.mesh");
                a.expect(coord.nodeCount).toBe(0);
                a.expect(coord.version).toBeGreaterThanOrEqual(0);
                a.expect(coord.closed).toBe(false);
            } finally {
                coord.close();
            }
        });

        t.it("rejects unknown keys, symbol keys, NUL bytes, and invalid ranges", async (a) => {
            await a.rejects(() => MeshCoordinator.create({ bogus: 1 }), TypeError);
            await a.rejects(() => MeshCoordinator.create({ [Symbol("k")]: 1 }), TypeError);
            await a.rejects(() => MeshCoordinator.create({ domain: "bad\0dom" }), TypeError);
            await a.rejects(() => MeshCoordinator.create({ maxNodes: 0 }), RangeError);
            await a.rejects(() => MeshCoordinator.create({ maxNodes: 65536 }), RangeError);
            await a.rejects(() => MeshCoordinator.create({ maxNodes: Number.MAX_SAFE_INTEGER }), RangeError);
            await a.rejects(() => MeshCoordinator.create({ policy: { unknownPolicyKey: 1 } }), TypeError);
            await a.rejects(() => MeshCoordinator.create("not-an-object"), TypeError);
        });
    });

    c.fn("createAuthKey", (t) => {
        t.it("creates auth keys with user, tags, reusable, ephemeral, and expiresMs and rejects bad inputs", async (a) => {
            const coord = await MeshCoordinator.create({
                policy: {
                    tagOwners: { "tag:svc": ["ops@corp"] },
                    rules: [{ proto: "udp", src: ["*"], dst: ["*:9000"] }],
                },
            });
            try {
                const k1 = coord.createAuthKey({ user: "ops@corp" });
                const k2 = coord.createAuthKey({
                    user: "ops@corp",
                    tags: ["tag:svc"],
                    reusable: true,
                    ephemeral: true,
                    expiresMs: 60000,
                });
                a.expect(typeof k1).toBe("string");
                a.expect(k1.length).toBeGreaterThan(30);
                a.expect(k2).not.toBe(k1);

                verify.rejectsAll(a, (bad) => coord.createAuthKey(bad), [
                    null,
                    undefined,
                    42,
                    "str",
                    {},
                    { user: "a@b", extra: 1 },
                    { user: "a\0b" },
                    { [Symbol("s")]: 1, user: "a@b" },
                ], TypeError);

                verify.hostileArgs(a, (x) => coord.createAuthKey(x));

                // Hostile dispose-in-getter leaves coordinator intact
                a.expect(() => {
                    coord.createAuthKey({
                        get user() {
                            coord.close();
                            return "x@y";
                        },
                    });
                }).toThrow(TypeError);
                a.expect(coord.closed).toBe(false);
            } finally {
                coord.close();
            }
        });
    });

    c.fn("revokeAuthKey", (t) => {
        t.it("revokes existing keys, returns false for unknown keys, and blocks join", async (a) => {
            const coord = await MeshCoordinator.create();
            try {
                const k = coord.createAuthKey({ user: "eve@corp" });
                a.expect(coord.revokeAuthKey(k)).toBe(true);
                a.expect(coord.revokeAuthKey("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=")).toBe(false);
                await a.rejects(() => MeshNode.join({ coordinator: coord, authKey: k, name: "eve" }), Error);
            } finally {
                coord.close();
            }
        });
    });

    c.fn("setPolicy", (t) => {
        t.it("compiles and installs updated ACL policies and enforces them on existing nodes", async (a) => {
            const coord = await MeshCoordinator.create({
                policy: { rules: [{ proto: "udp", src: ["*"], dst: ["*:8080"] }] },
            });
            try {
                const k = coord.createAuthKey({ user: "u@corp", reusable: true });
                const n1 = await MeshNode.join({ coordinator: coord, authKey: k, name: "n1" });
                const n2 = await MeshNode.join({ coordinator: coord, authKey: k, name: "n2" });
                try {
                    const vBefore = coord.version;
                    a.expect(n1.canSend(n2.id, { proto: "udp", port: 8080 })).toBe(true);
                    a.expect(n1.canSend(n2.id, { proto: "udp", port: 7777 })).toBe(false);

                    await coord.setPolicy({ rules: [{ proto: "udp", src: ["*"], dst: ["*:7777"] }] });
                    a.expect(coord.version).toBeGreaterThan(vBefore);
                    a.expect(n1.canSend(n2.id, { proto: "udp", port: 8080 })).toBe(false);
                    a.expect(n1.canSend(n2.id, { proto: "udp", port: 7777 })).toBe(true);

                    await a.rejects(() => coord.setPolicy({ bogus: [] }), TypeError);
                } finally {
                    n1.close();
                    n2.close();
                }
            } finally {
                coord.close();
            }
        });
    });

    c.fn("peers", (t) => {
        t.it("returns MeshPeerInfo snapshots for all registered nodes", async (a) => {
            const coord = await MeshCoordinator.create({
                policy: {
                    tagOwners: { "tag:app": ["u@corp"] },
                    rules: [{ proto: "any", src: ["*"], dst: ["*:*"] }],
                },
            });
            try {
                a.expect(coord.peers()).toEqual([]);
                const kUser = coord.createAuthKey({ user: "u@corp", reusable: true });
                const kTag = coord.createAuthKey({ user: "u@corp", tags: ["tag:app"], reusable: true });
                const n1 = await MeshNode.join({
                    coordinator: coord,
                    authKey: kUser,
                    name: "alpha",
                    endpoints: ["198.51.100.1:51820"],
                });
                const n2 = await MeshNode.join({
                    coordinator: coord,
                    authKey: kTag,
                    name: "beta",
                    endpoints: ["198.51.100.2:51820"],
                });
                try {
                    const list = coord.peers();
                    a.expect(list.length).toBe(2);
                    const p1 = list.find((x) => x.id === n1.id);
                    const p2 = list.find((x) => x.id === n2.id);
                    a.expect(p1.name).toBe("alpha");
                    a.expect(p1.user).toBe("u@corp");
                    a.expect(p1.tags).toEqual([]);
                    a.expect(p1.ipv4).toBe(n1.ipv4);
                    a.expect(p1.ipv6).toBe(n1.ipv6);
                    a.expect(p1.publicKey).toBe(n1.publicKey);
                    a.expect(p1.fingerprint).toBe(n1.fingerprint);
                    a.expect(p1.online).toBe(true);
                    a.expect(p1.endpoints).toEqual(["198.51.100.1:51820"]);
                    a.expect(typeof p1.path).toBe("string");
                    a.expect(p2.name).toBe("beta");
                    a.expect(p2.tags).toEqual(["tag:app"]);
                } finally {
                    n2.close();
                    n1.close();
                }
            } finally {
                coord.close();
            }
        });
    });

    c.fn("removeNode", (t) => {
        t.it("removes an existing node and returns false for missing ids", async (a) => {
            const coord = await MeshCoordinator.create({ maxNodes: 2 });
            try {
                const k = coord.createAuthKey({ user: "u@corp", reusable: true });
                const n1 = await MeshNode.join({ coordinator: coord, authKey: k, name: "n1" });
                try {
                    a.expect(coord.nodeCount).toBe(1);
                    a.expect(coord.removeNode(n1.id)).toBe(true);
                    a.expect(coord.removeNode(n1.id)).toBe(false);
                    a.expect(coord.removeNode(999999)).toBe(false);
                    a.expect(coord.nodeCount).toBe(0);
                } finally {
                    n1.close();
                }
            } finally {
                coord.close();
            }
        });
    });

    c.fn("resolve", (t) => {
        t.it("resolves short names and FQDNs against MagicDNS and returns null for unknown names", async (a) => {
            const coord = await MeshCoordinator.create({ domain: "dns.mesh" });
            try {
                const k = coord.createAuthKey({ user: "u@dns" });
                const n1 = await MeshNode.join({ coordinator: coord, authKey: k, name: "web" });
                try {
                    const rShort = coord.resolve("web");
                    a.expect(rShort).not.toBeNull();
                    a.expect(rShort.id).toBe(n1.id);
                    a.expect(rShort.name).toBe("web");
                    a.expect(rShort.ipv4).toBe(n1.ipv4);
                    a.expect(rShort.ipv6).toBe(n1.ipv6);

                    const rFqdn = coord.resolve("web.dns.mesh");
                    a.expect(rFqdn).not.toBeNull();
                    a.expect(rFqdn.id).toBe(n1.id);

                    a.expect(coord.resolve("missing")).toBeNull();
                } finally {
                    n1.close();
                }
            } finally {
                coord.close();
            }
        });
    });

    c.fn("snapshot", (t) => {
        t.it("exports a binary snapshot and restores coordinator state with MeshCoordinator.restore", async (a) => {
            const coord = await MeshCoordinator.create({
                domain: "snap.mesh",
                policy: { rules: [{ proto: "udp", src: ["*"], dst: ["*:9000"] }] },
            });
            let n1 = null;
            let n2 = null;
            let restored = null;
            let n3 = null;
            try {
                const kReuse = coord.createAuthKey({ user: "u1@snap", reusable: true });
                const kOnce = coord.createAuthKey({ user: "u2@snap", reusable: false });
                n1 = await MeshNode.join({ coordinator: coord, authKey: kReuse, name: "n1" });
                n2 = await MeshNode.join({ coordinator: coord, authKey: kOnce, name: "n2" });

                const snap = coord.snapshot();
                a.expect(snap).toBeInstanceOf(Uint8Array);
                a.expect(snap.length).toBeGreaterThan(32);

                restored = await MeshCoordinator.restore(snap, {
                    maxNodes: 16,
                    ephemeralMs: 60000,
                    keyTtlMs: 0,
                    policy: { rules: [{ proto: "udp", src: ["*"], dst: ["*:9000"] }] },
                });
                a.expect(restored.domain).toBe("snap.mesh");
                a.expect(restored.publicKey.length).toBe(44);
                a.expect(restored.fingerprint.length).toBe(44);
                a.expect(restored.nodeCount).toBe(2);
                a.expect(restored.resolve("n2").id).toBe(n2.id);

                // Spent one-shot key stays spent; reusable key still works
                await a.rejects(() => MeshNode.join({ coordinator: restored, authKey: kOnce, name: "n3" }), Error);
                n3 = await MeshNode.join({ coordinator: restored, authKey: kReuse, name: "n3" });
                a.expect(restored.nodeCount).toBe(3);

                // Corrupt snapshot and unknown restore options rejected
                const corrupt = new Uint8Array(snap);
                corrupt[Math.floor(corrupt.length / 2)] ^= 0x40;
                await a.rejects(() => MeshCoordinator.restore(corrupt), TypeError);
                await a.rejects(() => MeshCoordinator.restore(snap, { bogus: 1 }), TypeError);
            } finally {
                if (n3) n3.close();
                if (restored) restored.close();
                if (n2) n2.close();
                if (n1) n1.close();
                coord.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, closed property, and post-close throws", async (a) => {
            const c1 = await MeshCoordinator.create();
            a.expect(c1.closed).toBe(false);
            c1.close();
            c1.close();
            a.expect(c1.closed).toBe(true);
            a.expect(() => c1.peers()).toThrow(TypeError);
            a.expect(() => c1.snapshot()).toThrow(TypeError);

            const c2 = await MeshCoordinator.create();
            c2.dispose();
            a.expect(c2.closed).toBe(true);

            const c3 = await MeshCoordinator.create();
            c3[Symbol.dispose]();
            a.expect(c3.closed).toBe(true);

            {
                using c4 = await MeshCoordinator.create();
                a.expect(c4.closed).toBe(false);
            }
        });
    });
});

// ============================================================================
// MeshNode
// ============================================================================

m.cls("MeshNode", (c) => {
    c.fn("constructor", (t) => {
        t.it("is private and throws TypeError on direct construction", (a) => {
            a.expect(() => new MeshNode()).toThrow(TypeError);
            a.expect(() => MeshNode()).toThrow(TypeError);
        });
    });

    c.fn("join", (t) => {
        t.it("joins a coordinator with full option bag, enforces one-shot keys and maxNodes", async (a) => {
            const coord = await MeshCoordinator.create({
                domain: "join.mesh",
                maxNodes: 2,
                policy: { rules: [{ proto: "udp", src: ["*"], dst: ["*:8080"] }] },
            });
            let n1 = null;
            let n2 = null;
            try {
                const kOnce = coord.createAuthKey({ user: "a@join", reusable: false });
                const kReuse = coord.createAuthKey({ user: "b@join", reusable: true });

                await a.rejects(() => MeshNode.join({ coordinator: coord, authKey: kOnce, name: "a", extra: 1 }), TypeError);
                await a.rejects(() => MeshNode.join({ coordinator: coord, authKey: kOnce, name: "a\0b" }), TypeError);
                await a.rejects(() => MeshNode.join({ coordinator: coord, authKey: kOnce, name: "a", endpoints: ["bad-ep"] }), TypeError);

                n1 = await MeshNode.join({
                    coordinator: coord,
                    authKey: kOnce,
                    name: "node1",
                    endpoints: ["198.51.100.10:51820"],
                    stunServers: ["198.51.100.250:3478"],
                    relayFallbackMs: 500,
                    directExpireMs: 2000,
                });
                a.expect(n1).toBeInstanceOf(MeshNode);
                a.expect(typeof n1.id).toBe("number");
                a.expect(n1.name).toBe("node1");
                a.expect(n1.ipv4.startsWith("100.64.")).toBe(true);
                a.expect(n1.ipv6.includes(":")).toBe(true);
                a.expect(n1.domain).toBe("join.mesh");
                a.expect(n1.publicKey.length).toBe(44);
                a.expect(n1.fingerprint.length).toBe(44);
                a.expect(n1.netmapVersion).toBeGreaterThanOrEqual(1);
                a.expect(n1.closed).toBe(false);

                // One-shot key cannot be reused
                await a.rejects(() => MeshNode.join({ coordinator: coord, authKey: kOnce, name: "dup" }), Error);

                n2 = await MeshNode.join({
                    coordinator: coord,
                    authKey: kReuse,
                    name: "node2",
                    endpoints: ["198.51.100.11:51820"],
                });
                a.expect(n2.id).not.toBe(n1.id);

                // maxNodes limit enforced
                await a.rejects(() => MeshNode.join({ coordinator: coord, authKey: kReuse, name: "node3" }), Error);
            } finally {
                if (n2) n2.close();
                if (n1) n1.close();
                coord.close();
            }
        });
    });

    c.fn("peers", (t) => {
        t.it("lists visible peers, resolves peer(idOrName), peerStatus, resolve, and wireGuardPeerConfig", async (a) => {
            const coord = await MeshCoordinator.create({
                domain: "view.mesh",
                policy: {
                    tagOwners: { "tag:db": ["ops@view"] },
                    rules: [{ proto: "any", src: ["*"], dst: ["*:*"] }],
                },
            });
            let alice = null;
            let bob = null;
            try {
                const kAlice = coord.createAuthKey({ user: "ops@view" });
                const kBob = coord.createAuthKey({ user: "ops@view", tags: ["tag:db"] });
                alice = await MeshNode.join({
                    coordinator: coord,
                    authKey: kAlice,
                    name: "alice",
                    endpoints: ["198.51.100.1:51820"],
                });
                bob = await MeshNode.join({
                    coordinator: coord,
                    authKey: kBob,
                    name: "bob",
                    endpoints: ["198.51.100.2:51820"],
                });

                const list = alice.peers();
                a.expect(list.length).toBe(1);
                a.expect(list[0].id).toBe(bob.id);
                a.expect(list[0].name).toBe("bob");
                a.expect(list[0].tags).toEqual(["tag:db"]);

                const byId = alice.peer(bob.id);
                a.expect(byId).not.toBeNull();
                a.expect(byId.name).toBe("bob");

                const byName = alice.peer("bob");
                a.expect(byName).not.toBeNull();
                a.expect(byName.id).toBe(bob.id);

                a.expect(alice.peer(999999)).toBeNull();
                a.expect(alice.peer("no-such-peer")).toBeNull();

                const nat = alice.peerStatus(bob.id);
                a.expect(nat).not.toBeNull();
                a.expect(nat.peerId).toBe(bob.id);
                a.expect(nat.state).toBe("direct");
                a.expect(nat.bestEndpoint).toBe("198.51.100.2:51820");
                a.expect(typeof nat.rttMs).toBe("number");
                a.expect(nat.endpoints).toBe(1);
                a.expect(alice.peerStatus(999999)).toBeNull();

                const dnsShort = alice.resolve("bob");
                a.expect(dnsShort).not.toBeNull();
                a.expect(dnsShort.id).toBe(bob.id);
                a.expect(dnsShort.ipv4).toBe(bob.ipv4);
                a.expect(dnsShort.ipv6).toBe(bob.ipv6);
                a.expect(alice.resolve("bob.view.mesh").id).toBe(bob.id);
                a.expect(alice.resolve("unknown")).toBeNull();

                const wg = alice.wireGuardPeerConfig(bob.id);
                a.expect(wg).not.toBeNull();
                a.expect(wg.publicKey).toBe(bob.publicKey);
                a.expect(wg.endpoint).toBe("198.51.100.2:51820");
                a.expect(wg.allowedIPs.length).toBe(2);
                a.expect(alice.wireGuardPeerConfig(999999)).toBeNull();
            } finally {
                if (bob) bob.close();
                if (alice) alice.close();
                coord.close();
            }
        });
    });

    c.fn("send", (t) => {
        t.it("seals and delivers strings, Uint8Array, SharedArrayBuffer views, boundary sizes, and enforces ACLs", async (a) => {
            const coord = await MeshCoordinator.create({
                policy: {
                    groups: { "group:eng": ["alice@s", "bob@s"] },
                    rules: [
                        { proto: "udp", src: ["group:eng"], dst: ["group:eng:8080"] },
                        { proto: "tcp", src: ["alice@s"], dst: ["bob@s:443"] },
                    ],
                },
            });
            let alice = null;
            let bob = null;
            try {
                const kA = coord.createAuthKey({ user: "alice@s" });
                const kB = coord.createAuthKey({ user: "bob@s" });
                alice = await MeshNode.join({
                    coordinator: coord,
                    authKey: kA,
                    name: "alice",
                    endpoints: ["198.51.100.21:51820"],
                });
                bob = await MeshNode.join({
                    coordinator: coord,
                    authKey: kB,
                    name: "bob",
                    endpoints: ["198.51.100.22:51820"],
                });

                a.expect(alice.canSend(bob.id, { proto: "udp", port: 8080 })).toBe(true);
                a.expect(alice.canSend(bob.id, { proto: "tcp", port: 443 })).toBe(true);
                a.expect(bob.canSend(alice.id, { proto: "tcp", port: 443 })).toBe(false);
                a.expect(() => alice.canSend(bob.id, { proto: "icmp" })).toThrow(TypeError);

                // String payload
                const r1 = await alice.send(bob.id, "hello-pq", { proto: "udp", port: 8080 });
                a.expect(r1.via).toBe("direct");
                const m1 = bob.recv();
                a.expect(m1).not.toBeNull();
                a.expect(m1.fromId).toBe(alice.id);
                a.expect(m1.fromName).toBe("alice");
                a.expect(m1.via).toBe("direct");
                a.expect(m1.port).toBe(8080);
                a.expect(m1.proto).toBe("udp");
                a.expect(dec.decode(m1.data)).toBe("hello-pq");
                a.expect(bob.recv()).toBeNull();

                // Binary TCP payload
                const r2 = await alice.send(bob.id, new Uint8Array([1, 2, 3, 4]), { proto: "tcp", port: 443 });
                a.expect(r2.via).toBe("direct");
                const m2 = bob.recv();
                a.expect(m2.proto).toBe("tcp");
                a.expect(m2.port).toBe(443);
                a.expect(Array.from(m2.data)).toEqual([1, 2, 3, 4]);

                // SharedArrayBuffer view
                const sab = new SharedArrayBuffer(16);
                const view = new Uint8Array(sab, 4, 4);
                view.set([9, 8, 7, 6]);
                await alice.send(bob.id, view, { proto: "udp", port: 8080 });
                const mSab = bob.recv();
                a.expect(Array.from(mSab.data)).toEqual([9, 8, 7, 6]);

                // Boundary payload sizes: 0, 1280, and 1281 (RangeError)
                await alice.send(bob.id, new Uint8Array(0), { proto: "udp", port: 8080 });
                a.expect(bob.recv().data.length).toBe(0);
                await alice.send(bob.id, new Uint8Array(1280), { proto: "udp", port: 8080 });
                a.expect(bob.recv().data.length).toBe(1280);
                await a.rejects(() => alice.send(bob.id, new Uint8Array(1281), { proto: "udp", port: 8080 }), RangeError);

                // ACL denials and unknown option
                await a.rejects(() => alice.send(bob.id, "no", { proto: "udp", port: 9999 }), Error);
                await a.rejects(() => bob.send(alice.id, "no", { proto: "tcp", port: 443 }), Error);
                await a.rejects(() => alice.send(bob.id, "no", { proto: "udp", port: 8080, bad: 1 }), TypeError);
            } finally {
                if (bob) bob.close();
                if (alice) alice.close();
                coord.close();
            }
        });
    });

    c.fn("sendMany", (t) => {
        t.it("sends batches via session cache, drains with recvMany, and updates stats", async (a) => {
            const coord = await MeshCoordinator.create({
                policy: { rules: [{ proto: "udp", src: ["*"], dst: ["*:9000"] }] },
            });
            let n1 = null;
            let n2 = null;
            try {
                const k = coord.createAuthKey({ user: "u@batch", reusable: true });
                n1 = await MeshNode.join({
                    coordinator: coord,
                    authKey: k,
                    name: "n1",
                    endpoints: ["198.51.100.31:51820"],
                });
                n2 = await MeshNode.join({
                    coordinator: coord,
                    authKey: k,
                    name: "n2",
                    endpoints: ["198.51.100.32:51820"],
                });

                // First send triggers PQ handshake; next sends hit session cache
                await n1.send(n2.id, "pkt0", { proto: "udp", port: 9000 });
                await n1.send(n2.id, "pkt1", { proto: "udp", port: 9000 });
                await n1.send(n2.id, "pkt2", { proto: "udp", port: 9000 });

                const st1 = n1.stats();
                a.expect(st1.pqHandshakes).toBe(1);
                a.expect(st1.sessionHits).toBe(2);
                a.expect(st1.sentDirect).toBe(3);
                a.expect(st1.sentRelay).toBe(0);
                a.expect(st1.peers).toBe(1);

                const st2 = n2.stats();
                a.expect(st2.received).toBe(3);
                a.expect(st2.inboxDepth).toBe(3);
                a.expect(st2.inboxDrops).toBe(0);

                const firstTwo = n2.recvMany(2);
                a.expect(firstTwo.length).toBe(2);
                a.expect(dec.decode(firstTwo[0].data)).toBe("pkt0");
                a.expect(dec.decode(firstTwo[1].data)).toBe("pkt1");
                const rest = n2.recvMany();
                a.expect(rest.length).toBe(1);
                a.expect(dec.decode(rest[0].data)).toBe("pkt2");
                a.expect(n2.recvMany()).toEqual([]);

                // Small and large batches
                const small = await n1.sendMany(n2.id, ["a", "b", "c"], { proto: "udp", port: 9000 });
                a.expect(small.sent).toBe(3);
                a.expect(small.via).toBe("direct");
                a.expect(n2.recvMany().length).toBe(3);

                const batch = Array.from({ length: 12 }, (_, i) => new Uint8Array([i, i ^ 0xff]));
                const big = await n1.sendMany(n2.id, batch, { proto: "udp", port: 9000 });
                a.expect(big.sent).toBe(12);
                const drained = n2.recvMany();
                a.expect(drained.length).toBe(12);
                a.expect(drained[11].data[0]).toBe(11);
            } finally {
                if (n2) n2.close();
                if (n1) n1.close();
                coord.close();
            }
        });
    });

    c.fn("nat", (t) => {
        t.it("supports setEndpoints, relay fallback/upgrade, tick, roam, captureUdp, drainUdp, and feedUdp", async (a) => {
            const coord = await MeshCoordinator.create({
                policy: { rules: [{ proto: "udp", src: ["*"], dst: ["*:9000"] }] },
            });
            let n1 = null;
            let n2 = null;
            try {
                const k = coord.createAuthKey({ user: "u@nat", reusable: true });
                n1 = await MeshNode.join({
                    coordinator: coord,
                    authKey: k,
                    name: "n1",
                    endpoints: ["198.51.100.41:51820"],
                    relayFallbackMs: 500,
                    directExpireMs: 2000,
                });
                n2 = await MeshNode.join({
                    coordinator: coord,
                    authKey: k,
                    name: "n2",
                    endpoints: ["198.51.100.42:51820"],
                    relayFallbackMs: 500,
                    directExpireMs: 2000,
                });

                // Clear endpoints -> relay fallback
                n2.setEndpoints([]);
                a.expect(n1.peerStatus(n2.id).state).toBe("relay");
                const rel = await n1.send(n2.id, "relayed", { proto: "udp", port: 9000 });
                a.expect(rel.via).toBe("relay");
                const relMsg = n2.recv();
                a.expect(relMsg.via).toBe("relay");
                a.expect(dec.decode(relMsg.data)).toBe("relayed");
                a.expect(n1.stats().sentRelay).toBeGreaterThanOrEqual(1);

                // Restore endpoint -> upgrade back to direct
                n2.setEndpoints(["198.51.100.52:51820"]);
                a.expect(n1.peerStatus(n2.id).state).toBe("direct");
                a.expect(n1.peerStatus(n2.id).bestEndpoint).toBe("198.51.100.52:51820");

                // Limits on setEndpoints and tick
                const tooMany = Array.from({ length: 17 }, (_, i) => `198.51.100.${i + 1}:51820`);
                a.expect(() => n1.setEndpoints(tooMany)).toThrow(RangeError);
                a.expect(() => n1.tick(Number.MAX_SAFE_INTEGER + 2)).toThrow(RangeError);

                // Hostile Proxy dispose-in-getter on setEndpoints
                a.expect(() => {
                    n1.setEndpoints(new Proxy([], {
                        get(target, key) {
                            if (key === "length") {
                                n1.close();
                                return 0;
                            }
                            return target[key];
                        },
                    }));
                }).toThrow(TypeError);
                a.expect(n1.closed).toBe(false);

                // tick advances NAT timers cleanly
                n1.tick(1000000);
                n1.tick(1003000);
                const stAfterTick = n1.peerStatus(n2.id).state;
                a.expect(stAfterTick === "direct" || stAfterTick === "relay").toBe(true);

                // captureUdp / roam / drainUdp / feedUdp
                a.expect(n1.captureUdp(true)).toBe(true);
                n1.roam(["198.51.100.99:51820"]);
                const pkts = n1.drainUdp(16);
                a.expect(pkts.length).toBeGreaterThanOrEqual(1);
                a.expect(typeof pkts[0].peerId).toBe("number");
                a.expect(typeof pkts[0].endpoint).toBe("string");
                a.expect(pkts[0].data).toBeInstanceOf(Uint8Array);
                for (const pkt of pkts) {
                    const fed = n2.feedUdp("198.51.100.99:51820", pkt.data);
                    a.expect(typeof fed).toBe("boolean");
                }
                a.expect(n1.captureUdp(false)).toBe(false);
            } finally {
                if (n2) n2.close();
                if (n1) n1.close();
                coord.close();
            }
        });
    });

    c.fn("rotateKey", (t) => {
        t.it("rotates hybrid PQ identity, invalidates session cache, and preserves messaging", async (a) => {
            const coord = await MeshCoordinator.create({
                policy: { rules: [{ proto: "udp", src: ["*"], dst: ["*:9000"] }] },
            });
            let n1 = null;
            let n2 = null;
            try {
                const k = coord.createAuthKey({ user: "u@rot", reusable: true });
                n1 = await MeshNode.join({ coordinator: coord, authKey: k, name: "n1" });
                n2 = await MeshNode.join({ coordinator: coord, authKey: k, name: "n2" });

                await n1.send(n2.id, "before", { proto: "udp", port: 9000 });
                a.expect(dec.decode(n2.recv().data)).toBe("before");
                a.expect(n1.stats().pqHandshakes).toBe(1);

                const oldPub = n1.publicKey;
                const oldFp = n1.fingerprint;
                await n1.rotateKey();
                a.expect(n1.publicKey).not.toBe(oldPub);
                a.expect(n1.fingerprint).not.toBe(oldFp);

                await n1.send(n2.id, "after", { proto: "udp", port: 9000 });
                a.expect(dec.decode(n2.recv().data)).toBe("after");
                a.expect(n1.stats().pqHandshakes).toBe(2);
            } finally {
                if (n2) n2.close();
                if (n1) n1.close();
                coord.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, prototypeIntegrity, and post-close throws", async (a) => {
            const coord = await MeshCoordinator.create();
            try {
                const k = coord.createAuthKey({ user: "u@cls", reusable: true });
                const n1 = await MeshNode.join({ coordinator: coord, authKey: k, name: "n1" });
                a.expect(n1.closed).toBe(false);
                verify.prototypeIntegrity(a, () => {
                    n1.peers();
                    n1.stats();
                });
                n1.close();
                n1.close();
                a.expect(n1.closed).toBe(true);
                a.expect(() => n1.peers()).toThrow(TypeError);
                a.expect(() => n1.stats()).toThrow(TypeError);

                const n2 = await MeshNode.join({ coordinator: coord, authKey: k, name: "n2" });
                n2.dispose();
                a.expect(n2.closed).toBe(true);

                const n3 = await MeshNode.join({ coordinator: coord, authKey: k, name: "n3" });
                n3[Symbol.dispose]();
                a.expect(n3.closed).toBe(true);
            } finally {
                coord.close();
            }
        });
    });
});

m.run();
