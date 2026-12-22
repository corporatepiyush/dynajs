/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:mesh
/** dyna:mesh — Tailscale-style peer mesh with post-quantum hybrid control plane (X25519 + ML-KEM-768 + ML-DSA-65),
 *  NAT traversal (disco probing, STUN srflx, relay fallback/upgrade), MagicDNS and ACL policies. */
declare module "dyna:mesh" {
    /** ACL policy rule: allows traffic matching proto ("any"|"tcp"|"udp"|"icmp"|"icmp6") from src to dst selectors. */
    interface MeshAclRule {
        proto?: "any" | "tcp" | "udp" | "icmp" | "icmp6";
        src: string[];
        dst: string[];
    }
    /** MeshCoordinator ACL policy; unknown keys reject TypeError. */
    interface MeshPolicy {
        groups?: Record<string, string[]>;
        tagOwners?: Record<string, string[]>;
        hosts?: Record<string, string>;
        rules?: MeshAclRule[];
    }
    /** MeshCoordinator.create options; unknown keys reject TypeError. */
    interface MeshCoordinatorOptions {
        /** MagicDNS suffix (default "mesh.internal"). */
        domain?: string;
        /** Maximum registered nodes, 1..65535 (default 1024). */
        maxNodes?: number;
        /** Ephemeral node grace window in ms (default 300000). */
        ephemeralMs?: number;
        /** Node key lifetime in ms; 0 disables expiry (default 0). */
        keyTtlMs?: number;
        /** Optional initial ACL policy (default denies all until setPolicy is called). */
        policy?: MeshPolicy;
    }
    /** MeshCoordinator.createAuthKey options; unknown keys reject TypeError. */
    interface MeshAuthKeyOptions {
        user: string;
        tags?: string[];
        reusable?: boolean;
        ephemeral?: boolean;
        expiresMs?: number;
    }
    /** MeshNode.join options; unknown keys reject TypeError. */
    interface MeshNodeOptions {
        coordinator: MeshCoordinator;
        authKey: string;
        name: string;
        /** Initial "ip:port" UDP endpoints for direct probing. */
        endpoints?: string[];
        /** Optional STUN server "ip:port" endpoints for srflx discovery. */
        stunServers?: string[];
        /** Milliseconds before falling back to relay (default 1500). */
        relayFallbackMs?: number;
        /** Milliseconds before an idle direct endpoint expires (default 15000). */
        directExpireMs?: number;
    }
    /** MeshNode.send options; unknown keys reject TypeError. */
    interface MeshSendOptions {
        proto?: "tcp" | "udp";
        port?: number;
    }
    interface MeshDnsRecord {
        id: number;
        name: string;
        ipv4: string;
        ipv6: string;
    }
    interface MeshNatStatus {
        peerId: number;
        state: "none" | "probing" | "direct" | "relay";
        bestEndpoint: string | null;
        rttMs: number;
        endpoints: number;
    }
    interface MeshPeerInfo {
        id: number;
        name: string;
        user: string;
        tags: string[];
        ipv4: string;
        ipv6: string;
        publicKey: string;
        fingerprint: string;
        online: boolean;
        endpoints: string[];
        path: "none" | "probing" | "direct" | "relay";
        bestEndpoint: string | null;
    }
    interface MeshMessage {
        fromId: number;
        fromName: string;
        via: "direct" | "relay";
        port: number;
        proto: "tcp" | "udp";
        data: Uint8Array;
    }
    interface MeshWireGuardPeer {
        publicKey: string;
        endpoint?: string;
        allowedIPs: string[];
    }
    interface MeshSendBatchResult {
        sent: number;
        via: "direct" | "relay";
    }
    interface MeshUdpPacket {
        peerId: number;
        endpoint: string;
        data: Uint8Array;
    }
    interface MeshNodeStats {
        sentDirect: number;
        sentRelay: number;
        received: number;
        pqHandshakes: number;
        sessionHits: number;
        inboxDrops: number;
        inboxDepth: number;
        peers: number;
    }
    /** MeshCoordinator.restore options; unknown keys reject TypeError. */
    interface MeshCoordinatorRestoreOptions {
        maxNodes?: number;
        ephemeralMs?: number;
        keyTtlMs?: number;
        policy?: MeshPolicy;
    }
    /** Coordination server: issues auth keys, enforces ACL policy, distributes netmaps and relays traffic. */
    class MeshCoordinator implements DynResource {
        private constructor();
        /** Generates a post-quantum hybrid identity (X25519 + ML-KEM-768 + ML-DSA-65) off the JS thread. */
        static create(opts?: MeshCoordinatorOptions): Promise<MeshCoordinator>;
        /** Restores coordinator state from a snapshot created by snapshot(). */
        static restore(snapshot: BufferSource, opts?: MeshCoordinatorRestoreOptions): Promise<MeshCoordinator>;
        readonly publicKey: string;
        readonly fingerprint: string;
        readonly domain: string;
        readonly nodeCount: number;
        readonly version: number;
        /** Creates a 32-byte base64 auth key bound to user/tags. */
        createAuthKey(opts: MeshAuthKeyOptions): string;
        /** Revokes an auth key; returns true when it existed. */
        revokeAuthKey(key: string): boolean;
        /** Compiles and installs an ACL policy off the JS thread, pushing updated netmaps and filters. */
        setPolicy(policy: MeshPolicy): Promise<void>;
        /** Snapshot of all registered nodes. */
        peers(): MeshPeerInfo[];
        /** Removes a node by id; returns true when it existed. */
        removeNode(id: number): boolean;
        /** Resolves a short or FQDN name against MagicDNS. */
        resolve(name: string): MeshDnsRecord | null;
        /** Exports authenticated coordinator state as a compact binary snapshot. */
        snapshot(): Uint8Array;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
    /** A peer node joined to a MeshCoordinator with hybrid PQ identity, NAT traversal and ACL filtering. */
    class MeshNode implements DynResource {
        private constructor();
        /** Runs the hybrid PQ Noise IK+pqIK handshake, ML-DSA proof and registration off the JS thread. */
        static join(opts: MeshNodeOptions): Promise<MeshNode>;
        readonly id: number;
        readonly name: string;
        readonly ipv4: string;
        readonly ipv6: string;
        readonly domain: string;
        readonly publicKey: string;
        readonly fingerprint: string;
        readonly netmapVersion: number;
        /** Peers visible to this node under the active ACL policy, with NAT path state. */
        peers(): MeshPeerInfo[];
        /** Look up a visible peer by numeric id or hostname. */
        peer(idOrName: number | string): MeshPeerInfo | null;
        /** Current NAT traversal state for a visible peer. */
        peerStatus(peerId: number): MeshNatStatus | null;
        /** Resolves a short or FQDN name against this node's MagicDNS view. */
        resolve(name: string): MeshDnsRecord | null;
        /** Updates local "ip:port" UDP endpoints, pushes to coordinator and refreshes NAT probes. */
        setEndpoints(endpoints: string[]): void;
        /** Advances NAT traversal timers (probing, relay fallback, upgrade-to-direct, expiry). */
        tick(nowMs?: number): void;
        /** Seals data in a hybrid PQ box off the JS thread and delivers direct or via relay if ACL permits. */
        send(peerId: number, data: BufferSource | string, opts?: MeshSendOptions): Promise<{ via: "direct" | "relay" }>;
        /** Dequeues the next received message, or null when empty. */
        recv(): MeshMessage | null;
        /** Sends a batch of payloads to a peer, reusing the PQ-derived ChaCha20-Poly1305 session. */
        sendMany(peerId: number, payloads: (BufferSource | string)[], opts?: MeshSendOptions): Promise<MeshSendBatchResult>;
        /** Dequeues up to max buffered messages in a single call. */
        recvMany(max?: number): MeshMessage[];
        /** Fast zero-allocation ACL check for traffic toward peerId. */
        canSend(peerId: number, opts?: MeshSendOptions): boolean;
        /** Triggers NAT roaming and re-probes endpoints (optionally replacing local endpoints first). */
        roam(endpoints?: string[]): void;
        /** Feeds an external UDP disco/STUN packet from "ip:port" into the node's NAT engine. */
        feedUdp(fromEndpoint: string, data: BufferSource): boolean;
        /** Toggles capturing outbound NAT UDP packets into the lockless UDP ring. */
        captureUdp(enabled?: boolean): boolean;
        /** Drains captured outbound UDP packets queued in the lockless UDP ring. */
        drainUdp(max?: number): MeshUdpPacket[];
        /** Lockless atomic counters and inbox depth telemetry. */
        stats(): MeshNodeStats;
        /** Rotates this node's hybrid PQ identity with coordinator proof off the JS thread. */
        rotateKey(): Promise<void>;
        /** Returns a WireGuardPeer-compatible config for dyna:wireguard, or null if peer is unknown. */
        wireGuardPeerConfig(peerId: number): MeshWireGuardPeer | null;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
