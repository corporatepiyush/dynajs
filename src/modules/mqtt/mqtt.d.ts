/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:mqtt
/** dyna:mqtt — MQTT 3.1.1 and 5.0 client over TCP/TLS with QoS 0/1/2, keepalive, LWT, and topic matching. */
declare module "dyna:mqtt" {
    /** Last Will and Testament configuration for MQTT CONNECT. */
    interface MQTTWill {
        /** Valid MQTT topic name (non-empty, no wildcards or NUL). */
        topic: string;
        /** Will message payload (UTF-8 string, Uint8Array, or ArrayBuffer). */
        payload?: string | Uint8Array | ArrayBuffer;
        /** Delivery QoS level: 0 (default), 1, or 2. */
        qos?: 0 | 1 | 2;
        /** Retain flag for the will message (default false). */
        retain?: boolean;
    }

    /** MQTTClient constructor options. */
    interface MQTTOptions {
        /** Broker URL (mqtt:// or mqtts://) with optional credentials and port. */
        url?: string;
        /** Broker hostname or IP address (default "127.0.0.1"). */
        host?: string;
        /** Broker TCP port (default 1883, or 8883 when TLS is enabled). */
        port?: number;
        /** Enable TLS transport (default false, or true for mqtts:// URLs). */
        tls?: boolean;
        /** PEM CA bundle file path for TLS verification; requires tls: true. */
        ca?: string;
        /** PEM client certificate file path for mTLS; requires tls: true. */
        cert?: string;
        /** PEM client private key file path for mTLS; requires tls: true. */
        key?: string;
        /** Skip TLS certificate verification when true (default false). */
        insecure?: boolean;
        /** MQTT client identifier (default ""). */
        clientId?: string;
        /** Username for MQTT authentication. */
        username?: string;
        /** Password for MQTT authentication (wiped from memory on close). */
        password?: string | Uint8Array | ArrayBuffer;
        /** MQTT protocol version: 4 (MQTT 3.1.1) or 5 (MQTT 5.0, default). */
        protocolVersion?: 4 | 5;
        /** Clean Session (3.1.1) / Clean Start (5.0) flag (default true). */
        clean?: boolean;
        /** Keepalive interval in seconds, 0..65535 (default 60; 0 disables). */
        keepAlive?: number;
        /** Optional Last Will and Testament message. */
        will?: MQTTWill;
        /** TCP/TLS/CONNACK timeout in milliseconds (default 10000; 0 disables). */
        connectTimeoutMs?: number;
        /** Maximum control packet size in bytes (default 16 MiB). */
        maxPacketBytes?: number;
    }

    /** Result resolved by MQTTClient.connect() on successful CONNACK. */
    interface MQTTConnAck {
        sessionPresent: boolean;
        reasonCode: number;
    }

    /** Options for MQTTClient.publish(). */
    interface MQTTPublishOptions {
        /** Delivery QoS level: 0 (default), 1, or 2. */
        qos?: 0 | 1 | 2;
        /** Broker retain flag (default false). */
        retain?: boolean;
        /** Duplicate delivery flag (default false; must be false for QoS 0). */
        dup?: boolean;
        /** MQTT 5.0 Response Topic property. */
        responseTopic?: string;
        /** MQTT 5.0 Content Type property. */
        contentType?: string;
        /** MQTT 5.0 Message Expiry Interval property in seconds. */
        messageExpiry?: number;
    }

    /** Options for MQTTClient.subscribe(). */
    interface MQTTSubscribeOptions {
        /** Maximum QoS requested for the subscription(s): 0 (default), 1, or 2. */
        qos?: 0 | 1 | 2;
    }

    /** Incoming PUBLISH message dispatched to "message" listeners. */
    interface MQTTMessage {
        topic: string;
        payload: Uint8Array;
        qos: 0 | 1 | 2;
        retain: boolean;
        dup: boolean;
        packetId: number;
        responseTopic?: string;
        contentType?: string;
    }

    /** Error thrown or rejected by MQTT operations. */
    class MQTTError extends Error {
        readonly code: string;
        readonly reasonCode: number;
        constructor(message?: string, code?: string, reasonCode?: number);
    }

    /** MQTT 3.1.1 / 5.0 client; call connect() after constructing to establish the broker session. */
    class MQTTClient implements DynResource {
        constructor(url: string, opts?: MQTTOptions);
        constructor(opts?: MQTTOptions);
        /** Opens the TCP/TLS connection, sends CONNECT, and resolves on CONNACK. */
        connect(): Promise<MQTTConnAck>;
        /** Publishes a message; QoS 0 resolves immediately, QoS 1 on PUBACK, QoS 2 on PUBCOMP. */
        publish(topic: string, payload: string | Uint8Array | ArrayBuffer, opts?: MQTTPublishOptions): Promise<void>;
        /** Subscribes to one or more topic filters and resolves with SUBACK reason/QoS codes. */
        subscribe(filter: string | string[], opts?: MQTTSubscribeOptions): Promise<number[]>;
        /** Unsubscribes from one or more topic filters and resolves on UNSUBACK. */
        unsubscribe(filter: string | string[]): Promise<void>;
        /** Sends PINGREQ and resolves on PINGRESP. */
        ping(): Promise<void>;
        /** Sends DISCONNECT (optional MQTT 5.0 reason code) and closes the connection. */
        disconnect(reasonCode?: number): Promise<void>;
        /** Registers a listener for "message", "error", or "close"; returns this. */
        on(event: "message", handler: (msg: MQTTMessage) => void): this;
        on(event: "error", handler: (err: MQTTError) => void): this;
        on(event: "close", handler: () => void): this;
        /** Removes a listener (or all listeners when handler is omitted); returns this. */
        off(event: "message" | "error" | "close", handler?: (...args: unknown[]) => void): this;
        readonly connected: boolean;
        readonly clientId: string;
        readonly protocolVersion: number;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }

    /** Matches an MQTT topic name against a topic filter per MQTT section 4.7 (including $-topic rules). */
    function topicMatch(filter: string, topic: string): boolean;
    /** Returns true if topic is a valid MQTT topic name (non-empty, <= 65535 bytes, no NUL/wildcards). */
    function isValidTopic(topic: string): boolean;
    /** Returns true if filter is a valid MQTT topic filter per MQTT section 4.7. */
    function isValidFilter(filter: string): boolean;
}
