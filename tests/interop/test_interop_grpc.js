// covers: integration dyna:grpc.GrpcServer -- real grpcurl HTTP/2 gRPC unary, streaming, errors, flow-control, and TLS interop
import { GrpcServer, GrpcMetadata, GrpcError, GrpcStatus } from "dyna:grpc";
import { Proto } from "dyna:protobuf";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live grpcurl interop";

const PROTO_SOURCE = `syntax = "proto3";
package interop;

message HelloRequest {
  string name = 1;
  int32 count = 2;
}

message HelloReply {
  string greeting = 1;
  int32 echo_count = 2;
}

message StreamReply {
  string greeting = 1;
  int32 seq = 2;
}

message UploadItem {
  string label = 1;
  int32 value = 2;
}

message UploadSummary {
  int32 count = 1;
  int32 sum = 2;
  string joined = 3;
}

message ChatMessage {
  string text = 1;
  int32 seq = 2;
}

message ErrorRequest {
  int32 code = 1;
  string message = 2;
}

message BlobMessage {
  string data = 1;
  int32 length = 2;
}

service Greeter {
  rpc SayHello (HelloRequest) returns (HelloReply);
  rpc StreamGreetings (HelloRequest) returns (stream StreamReply);
  rpc UploadItems (stream UploadItem) returns (UploadSummary);
  rpc Chat (stream ChatMessage) returns (stream ChatMessage);
  rpc FailWithCode (ErrorRequest) returns (HelloReply);
  rpc EchoBlob (BlobMessage) returns (BlobMessage);
}
`;

const HelloReqSchema = {
    fields: [
        { name: "name", number: 1, type: "string" },
        { name: "count", number: 2, type: "int32" },
    ],
};

const HelloReplySchema = {
    fields: [
        { name: "greeting", number: 1, type: "string" },
        { name: "echoCount", number: 2, type: "int32" },
    ],
};

const StreamReplySchema = {
    fields: [
        { name: "greeting", number: 1, type: "string" },
        { name: "seq", number: 2, type: "int32" },
    ],
};

const UploadItemSchema = {
    fields: [
        { name: "label", number: 1, type: "string" },
        { name: "value", number: 2, type: "int32" },
    ],
};

const UploadSummarySchema = {
    fields: [
        { name: "count", number: 1, type: "int32" },
        { name: "sum", number: 2, type: "int32" },
        { name: "joined", number: 3, type: "string" },
    ],
};

const ChatMessageSchema = {
    fields: [
        { name: "text", number: 1, type: "string" },
        { name: "seq", number: 2, type: "int32" },
    ],
};

const ErrorReqSchema = {
    fields: [
        { name: "code", number: 1, type: "int32" },
        { name: "message", number: 2, type: "string" },
    ],
};

const BlobMessageSchema = {
    fields: [
        { name: "data", number: 1, type: "string" },
        { name: "length", number: 2, type: "int32" },
    ],
};

const dec = new TextDecoder();
const enc = new TextEncoder();

async function readStreamText(stream) {
    const chunks = [];
    for await (const chunk of stream) {
        chunks.push(dec.decode(chunk, { stream: true }));
    }
    chunks.push(dec.decode());
    return chunks.join("");
}

function detectContainerRuntime() {
    const override = sys.getEnv("DYNA_INTEROP_CONTAINER_BIN");
    if (override) return override;
    if (sys.which("podman")) return "podman";
    if (sys.which("docker")) return "docker";
    return null;
}

async function runGrpcurl(runtime, protoDir, port, method, opts = {}) {
    const {
        payloadObj = null,
        stdinText = null,
        extraArgs = [],
        plaintext = true,
        timeoutMs = 30000,
    } = opts;
    const image = sys.getEnv("DYNA_INTEROP_GRPCURL_IMAGE") || "docker.io/fullstorydev/grpcurl:latest";
    const target = `host.containers.internal:${port}`;
    const args = ["run", "--rm"];
    if (stdinText !== null) args.push("-i");
    args.push("-v", `${protoDir}:/proto:ro`);
    // On Linux, host.containers.internal needs host-gateway; on macOS Podman VM it resolves automatically.
    if (sys.platform() === "linux") {
        args.push("--add-host=host.containers.internal:host-gateway");
    }
    args.push(image);
    if (plaintext) args.push("-plaintext");
    args.push(
        "-import-path", "/proto",
        "-proto", "interop.proto",
        ...extraArgs,
    );
    if (stdinText !== null) {
        args.push("-d", "@");
    } else if (payloadObj !== null) {
        args.push("-d", JSON.stringify(payloadObj));
    }
    args.push(target, method);

    const spawnOpts = {
        stdout: "pipe",
        stderr: "pipe",
        timeoutMs,
    };
    if (stdinText !== null) {
        spawnOpts.input = enc.encode(stdinText);
    }
    const proc = new sys.Spawn(runtime, args, spawnOpts);
    const [stdout, stderr, res] = await Promise.all([
        readStreamText(proc.stdout),
        readStreamText(proc.stderr),
        proc.wait(),
    ]);
    return { code: res.code, timedOut: res.timedOut, stdout, stderr };
}

function parseJsonObjects(text) {
    // grpcurl prints pretty-printed JSON objects concatenated by newlines (and surrounded by -v sections).
    const objs = [];
    let depth = 0;
    let inStr = false;
    let esc = false;
    let start = -1;
    for (let i = 0; i < text.length; i++) {
        const ch = text[i];
        if (inStr) {
            if (esc) { esc = false; }
            else if (ch === "\\") { esc = true; }
            else if (ch === "\"") { inStr = false; }
            continue;
        }
        if (ch === "\"") { inStr = true; continue; }
        if (ch === "{") {
            if (depth === 0) start = i;
            depth++;
        } else if (ch === "}") {
            depth--;
            if (depth === 0 && start >= 0) {
                const candidate = text.slice(start, i + 1);
                try {
                    objs.push(JSON.parse(candidate));
                } catch (_) {
                    // Ignore non-JSON brace blocks (e.g. proto descriptor in grpcurl -v output).
                }
                start = -1;
            }
        }
    }
    return objs;
}

function registerGreeterService(srv) {
    srv.addService("interop.Greeter", {
        SayHello: {
            kind: "unary",
            codec: {
                decode: (b) => Proto.decode(b, HelloReqSchema),
                encode: (v) => Proto.encode(v, HelloReplySchema),
            },
            handler: async (req, ctx) => {
                const tag = ctx.metadata.getFirst("x-client-tag") || "none";
                ctx.sendHeaders(new GrpcMetadata({ "x-server-tag": `dyna:${tag}` }));
                ctx.setTrailers(new GrpcMetadata({ "x-server-done": "yes", "x-echo-len": String((req.name || "").length) }));
                return {
                    greeting: `Hello, ${req.name}!`,
                    echoCount: (req.count || 0) + 1,
                };
            },
        },
        StreamGreetings: {
            kind: "serverStream",
            codec: {
                decode: (b) => Proto.decode(b, HelloReqSchema),
                encode: (v) => Proto.encode(v, StreamReplySchema),
            },
            handler: async (req, stream, ctx) => {
                ctx.sendHeaders(new GrpcMetadata({ "x-stream-mode": "server" }));
                ctx.setTrailers(new GrpcMetadata({ "x-stream-sent": String(req.count || 1) }));
                const n = req.count || 1;
                for (let i = 1; i <= n; i++) {
                    if (ctx.cancelled) break;
                    let greeting;
                    if (i === 1 && n >= 10) {
                        // Explicit empty string payload
                        greeting = "";
                    } else if (i === n && n >= 10) {
                        // Large 64 KiB payload on final stream message
                        greeting = "L".repeat(64 * 1024);
                    } else {
                        greeting = `Hello #${i}, ${req.name}!`;
                    }
                    await stream.send({ greeting, seq: i });
                }
            },
        },
        UploadItems: {
            kind: "clientStream",
            codec: {
                decode: (b) => Proto.decode(b, UploadItemSchema),
                encode: (v) => Proto.encode(v, UploadSummarySchema),
            },
            handler: async (stream, ctx) => {
                ctx.sendHeaders(new GrpcMetadata({ "x-upload-mode": "client-stream" }));
                let count = 0;
                let sum = 0;
                const labels = [];
                for await (const item of stream) {
                    count++;
                    sum += item.value || 0;
                    labels.push(item.label || "");
                }
                ctx.setTrailers(new GrpcMetadata({ "x-upload-count": String(count) }));
                return { count, sum, joined: labels.join(",") };
            },
        },
        Chat: {
            kind: "bidiStream",
            codec: {
                decode: (b) => Proto.decode(b, ChatMessageSchema),
                encode: (v) => Proto.encode(v, ChatMessageSchema),
            },
            handler: async (stream, ctx) => {
                ctx.sendHeaders(new GrpcMetadata({ "x-chat-mode": "bidi" }));
                let idx = 0;
                for await (const msg of stream) {
                    if (ctx.cancelled) break;
                    idx++;
                    await stream.send({
                        text: `echo:${msg.text}`,
                        seq: (msg.seq || 0) * 10 + idx,
                    });
                }
                ctx.setTrailers(new GrpcMetadata({ "x-chat-count": String(idx) }));
            },
        },
        FailWithCode: {
            kind: "unary",
            codec: {
                decode: (b) => Proto.decode(b, ErrorReqSchema),
                encode: (v) => Proto.encode(v, HelloReplySchema),
            },
            handler: async (req) => {
                throw new GrpcError(req.code, req.message || "error");
            },
        },
        EchoBlob: {
            kind: "unary",
            codec: {
                decode: (b) => Proto.decode(b, BlobMessageSchema),
                encode: (v) => Proto.encode(v, BlobMessageSchema),
            },
            handler: async (req, ctx) => {
                const data = req.data || "";
                ctx.sendHeaders(new GrpcMetadata({ "x-blob-received": String(data.length) }));
                ctx.setTrailers(new GrpcMetadata({ "x-blob-ok": "true" }));
                return { data, length: data.length };
            },
        },
    });
}

const t = suite("interop_grpc");
let server = null;
let tlsServer = null;
let protoDir = null;
let runtime = null;
let hasTlsCert = false;

t.before(async () => {
    if (!LIVE) return;
    runtime = detectContainerRuntime();
    if (!runtime) return;

    protoDir = `${sys.cwd()}/.agent-work/interop-grpc-${sys.pid()}-${Math.floor(Math.random() * 1e6)}`;
    file.makeDir(protoDir, { recursive: true });
    file.writeFile(`${protoDir}/interop.proto`, PROTO_SOURCE);

    // Cleartext h2c server
    server = new GrpcServer();
    registerGreeterService(server);
    await server.listen(0, "0.0.0.0");

    // Generate self-signed cert for TLS h2 server if openssl is available
    if (sys.which("openssl")) {
        const keyPath = `${protoDir}/server.key`;
        const certPath = `${protoDir}/server.crt`;
        const gen = sys.exec("openssl", [
            "req", "-x509",
            "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
            "-keyout", keyPath,
            "-out", certPath,
            "-days", "1",
            "-nodes",
            "-subj", "/CN=host.containers.internal",
            "-addext", "subjectAltName=DNS:host.containers.internal,DNS:localhost,IP:127.0.0.1",
        ], { timeoutMs: 10000 });
        if (gen.code === 0) {
            hasTlsCert = true;
            tlsServer = new GrpcServer({ tls: { cert: certPath, key: keyPath } });
            registerGreeterService(tlsServer);
            await tlsServer.listen(0, "0.0.0.0");
        }
    }
});

t.after(() => {
    if (server && !server.closed) server.close();
    if (tlsServer && !tlsServer.closed) tlsServer.close();
    if (protoDir && file.exists(protoDir)) {
        try { file.removeAll(protoDir); } catch (_) {}
    }
});

t.test("Unary RPC: request metadata, response headers, and response trailers (-v)", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!runtime) a.skip("neither podman nor docker available for grpcurl container");

    const res = await runGrpcurl(runtime, protoDir, server.port, "interop.Greeter/SayHello", {
        payloadObj: { name: "grpcurl", count: 41 },
        extraArgs: ["-v", "-H", "x-client-tag: real-peer"],
    });
    a.eq(res.timedOut, false, "unary grpcurl did not time out");
    a.eq(res.code, 0, `unary grpcurl exited 0 (stderr: ${res.stderr})`);
    a.ok(res.stdout.includes("x-server-tag: dyna:real-peer"), `response header present (stdout: ${res.stdout})`);
    a.ok(res.stdout.includes("x-server-done: yes"), `response trailer present (stdout: ${res.stdout})`);
    a.ok(res.stdout.includes("x-echo-len: 7"), `second response trailer present (stdout: ${res.stdout})`);
    const objs = parseJsonObjects(res.stdout);
    a.eq(objs.length, 1, `unary returned 1 JSON object (stdout: ${res.stdout})`);
    a.eq(objs[0].greeting, "Hello, grpcurl!");
    a.eq(objs[0].echoCount, 42);
});

t.test("Server-streaming RPC: 10 messages including empty and 64 KiB payloads", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!runtime) a.skip("neither podman nor docker available for grpcurl container");

    const res = await runGrpcurl(runtime, protoDir, server.port, "interop.Greeter/StreamGreetings", {
        payloadObj: { name: "stream-peer", count: 10 },
    });
    a.eq(res.timedOut, false, "server-streaming did not time out");
    a.eq(res.code, 0, `server-streaming exited 0 (stderr: ${res.stderr})`);
    const objs = parseJsonObjects(res.stdout);
    a.eq(objs.length, 10, `expected 10 streamed messages (got ${objs.length})`);
    // Message 1: empty string (proto3 omits empty string in JSON)
    a.eq(objs[0].seq, 1);
    a.eq(objs[0].greeting || "", "", "seq 1 greeting is empty");
    // Messages 2..9
    for (let i = 2; i <= 9; i++) {
        a.eq(objs[i - 1].seq, i);
        a.eq(objs[i - 1].greeting, `Hello #${i}, stream-peer!`);
    }
    // Message 10: 64 KiB payload
    a.eq(objs[9].seq, 10);
    a.eq(objs[9].greeting.length, 64 * 1024, "seq 10 greeting is 64 KiB");
    a.eq(objs[9].greeting[0], "L");
    a.eq(objs[9].greeting[64 * 1024 - 1], "L");
});

t.test("Client-streaming RPC: pipe multiple NDJSON messages into grpcurl -d @", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!runtime) a.skip("neither podman nor docker available for grpcurl container");

    const ndjson = [
        JSON.stringify({ label: "alpha", value: 10 }),
        JSON.stringify({ label: "beta", value: 20 }),
        JSON.stringify({ label: "gamma", value: 30 }),
        JSON.stringify({ label: "delta", value: 40 }),
        JSON.stringify({ label: "epsilon", value: 50 }),
    ].join("\n") + "\n";

    const res = await runGrpcurl(runtime, protoDir, server.port, "interop.Greeter/UploadItems", {
        stdinText: ndjson,
        extraArgs: ["-v"],
    });
    a.eq(res.timedOut, false, "client-streaming did not time out");
    a.eq(res.code, 0, `client-streaming exited 0 (stderr: ${res.stderr})`);
    a.ok(res.stdout.includes("x-upload-mode: client-stream"), "client-stream response header present");
    a.ok(res.stdout.includes("x-upload-count: 5"), "client-stream response trailer present");
    const objs = parseJsonObjects(res.stdout);
    a.eq(objs.length, 1, `client-streaming returned 1 summary object (stdout: ${res.stdout})`);
    a.eq(objs[0].count, 5);
    a.eq(objs[0].sum, 150);
    a.eq(objs[0].joined, "alpha,beta,gamma,delta,epsilon");
});

t.test("Bidi-streaming RPC: pipe multiple NDJSON messages and verify streamed responses", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!runtime) a.skip("neither podman nor docker available for grpcurl container");

    const ndjson = [
        JSON.stringify({ text: "one", seq: 1 }),
        JSON.stringify({ text: "two", seq: 2 }),
        JSON.stringify({ text: "three", seq: 3 }),
        JSON.stringify({ text: "four", seq: 4 }),
    ].join("\n") + "\n";

    const res = await runGrpcurl(runtime, protoDir, server.port, "interop.Greeter/Chat", {
        stdinText: ndjson,
    });
    a.eq(res.timedOut, false, "bidi-streaming did not time out");
    a.eq(res.code, 0, `bidi-streaming exited 0 (stderr: ${res.stderr})`);
    const objs = parseJsonObjects(res.stdout);
    a.eq(objs.length, 4, `bidi-streaming returned 4 objects (stdout: ${res.stdout})`);
    a.eq(objs[0].text, "echo:one");
    a.eq(objs[0].seq, 11);
    a.eq(objs[1].text, "echo:two");
    a.eq(objs[1].seq, 22);
    a.eq(objs[2].text, "echo:three");
    a.eq(objs[2].seq, 33);
    a.eq(objs[3].text, "echo:four");
    a.eq(objs[3].seq, 44);
});

t.test("gRPC Error Status Codes: INVALID_ARGUMENT (3), NOT_FOUND (5), PERMISSION_DENIED (7)", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!runtime) a.skip("neither podman nor docker available for grpcurl container");

    const cases = [
        { code: GrpcStatus.INVALID_ARGUMENT, canonical: "InvalidArgument", message: "field count must be positive" },
        { code: GrpcStatus.NOT_FOUND, canonical: "NotFound", message: "resource widget-42 not found" },
        { code: GrpcStatus.PERMISSION_DENIED, canonical: "PermissionDenied", message: "role viewer cannot mutate" },
    ];

    for (const c of cases) {
        const res = await runGrpcurl(runtime, protoDir, server.port, "interop.Greeter/FailWithCode", {
            payloadObj: { code: c.code, message: c.message },
        });
        a.eq(res.timedOut, false, `${c.canonical} did not time out`);
        a.ok(res.code !== 0, `${c.canonical} exited non-zero (got ${res.code})`);
        a.ok(
            res.stderr.includes(`Code: ${c.canonical}`),
            `stderr contains canonical code ${c.canonical} (stderr: ${res.stderr})`,
        );
        a.ok(
            res.stderr.includes(`Message: ${c.message}`),
            `stderr contains exact message "${c.message}" (stderr: ${res.stderr})`,
        );
    }
});

t.test("Large Message (> 512 KiB HTTP/2 flow-control window): 700 KiB bidirectional echo", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!runtime) a.skip("neither podman nor docker available for grpcurl container");

    const targetLen = 700 * 1024; // 716,800 bytes > 512 KiB window
    const chunk = "0123456789abcdefABCDEF-FLOW-CTRL"; // 32 bytes
    const payload = "START:" + chunk.repeat(Math.floor((targetLen - 10) / chunk.length)) + ":END";
    a.ok(payload.length > 512 * 1024, `payload exceeds 512 KiB (got ${payload.length})`);

    const res = await runGrpcurl(runtime, protoDir, server.port, "interop.Greeter/EchoBlob", {
        stdinText: JSON.stringify({ data: payload, length: payload.length }) + "\n",
        timeoutMs: 45000,
    });
    a.eq(res.timedOut, false, "700 KiB EchoBlob did not time out");
    a.eq(res.code, 0, `700 KiB EchoBlob exited 0 (stderr: ${res.stderr})`);
    const objs = parseJsonObjects(res.stdout);
    a.eq(objs.length, 1, "EchoBlob returned 1 JSON object");
    a.eq(objs[0].length, payload.length, "server reported exact received length");
    a.eq(objs[0].data.length, payload.length, "client received exact echoed length");
    a.ok(objs[0].data.startsWith("START:"), "echoed payload prefix matches");
    a.ok(objs[0].data.endsWith(":END"), "echoed payload suffix matches");
    a.eq(objs[0].data, payload, "full 700 KiB payload matches byte-for-byte");
});

t.test("TLS (ALPN h2 over TLS 1.3): GrpcServer with self-signed cert + grpcurl -insecure & -cacert", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!runtime) a.skip("neither podman nor docker available for grpcurl container");
    if (!hasTlsCert || !tlsServer) a.skip("openssl not available to generate self-signed TLS cert");

    // 1. Unary RPC with -insecure and -v (verifying headers & trailers over TLS h2)
    const tlsUnary = await runGrpcurl(runtime, protoDir, tlsServer.port, "interop.Greeter/SayHello", {
        plaintext: false,
        payloadObj: { name: "tls-peer", count: 99 },
        extraArgs: ["-insecure", "-v", "-H", "x-client-tag: tls-h2"],
    });
    a.eq(tlsUnary.timedOut, false, "TLS unary did not time out");
    a.eq(tlsUnary.code, 0, `TLS unary exited 0 (stderr: ${tlsUnary.stderr})`);
    a.ok(tlsUnary.stdout.includes("x-server-tag: dyna:tls-h2"), "TLS response header present");
    a.ok(tlsUnary.stdout.includes("x-server-done: yes"), "TLS response trailer present");
    const unaryObjs = parseJsonObjects(tlsUnary.stdout);
    a.eq(unaryObjs.length, 1);
    a.eq(unaryObjs[0].greeting, "Hello, tls-peer!");
    a.eq(unaryObjs[0].echoCount, 100);

    // 2. Server-streaming RPC with -cacert verifying real certificate validation
    const tlsStream = await runGrpcurl(runtime, protoDir, tlsServer.port, "interop.Greeter/StreamGreetings", {
        plaintext: false,
        payloadObj: { name: "tls-stream", count: 4 },
        extraArgs: ["-cacert", "/proto/server.crt"],
    });
    a.eq(tlsStream.timedOut, false, "TLS server-streaming did not time out");
    a.eq(tlsStream.code, 0, `TLS server-streaming exited 0 (stderr: ${tlsStream.stderr})`);
    const streamObjs = parseJsonObjects(tlsStream.stdout);
    a.eq(streamObjs.length, 4, `TLS server-streaming returned 4 objects`);
    a.eq(streamObjs[3].greeting, "Hello #4, tls-stream!");
    a.eq(streamObjs[3].seq, 4);
});

await t.run();
