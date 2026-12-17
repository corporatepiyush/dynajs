// covers: integration dyna:http.fetch dyna:http.WsClient dyna:http.App dyna:http.HTTPServer dyna:net.TCPServer -- real Node.js, curl, TLS 1.3/mTLS, Proxy, Slowloris, and WebSocket interop
import { fetch, HTTPClient, WsClient, App, HTTPServer } from "dyna:http";
import { TCPServer } from "dyna:net";
import { SHA256Hex } from "dyna:hash";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live Node.js HTTP/WS interop";

const HTTP_URL = sys.getEnv("DYNA_INTEROP_HTTP_URL") || "http://127.0.0.1:18080";
const WS_URL = sys.getEnv("DYNA_INTEROP_WS_URL") || "ws://127.0.0.1:18080/ws";

function parseHostPort(urlStr) {
    const u = new URL(urlStr);
    return {
        host: u.hostname,
        port: Number(u.port || (u.protocol === "https:" ? "443" : "80")),
    };
}

async function readStreamText(stream) {
    const chunks = [];
    let total = 0;
    for await (const c of stream) {
        chunks.push(c);
        total += c.length;
    }
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return new TextDecoder().decode(out);
}

async function runCurl(args, timeoutMs = 10000) {
    const p = new sys.Spawn("curl", args, { timeoutMs });
    try {
        const [stdout, stderr, status] = await Promise.all([
            readStreamText(p.stdout),
            readStreamText(p.stderr),
            p.wait(),
        ]);
        return { code: status.code, signal: status.signal, timedOut: status.timedOut, stdout, stderr };
    } finally {
        if (!p.closed) p.close();
    }
}

function runOpenssl(args) {
    const r = sys.Exec("openssl", args, { timeoutMs: 10000 });
    if (r.code !== 0) {
        throw new Error(`openssl ${args[0]} failed (rc=${r.code}): ${r.stderr}`);
    }
    return r;
}

function makeMtlsFixtures(dir) {
    const caKey = `${dir}/ca.key`;
    const caCert = `${dir}/ca.crt`;
    const srvKey = `${dir}/srv.key`;
    const srvCsr = `${dir}/srv.csr`;
    const srvCert = `${dir}/srv.crt`;
    const srvExt = `${dir}/srv.ext`;
    const cliKey = `${dir}/cli.key`;
    const cliCsr = `${dir}/cli.csr`;
    const cliCert = `${dir}/cli.crt`;
    const badCaKey = `${dir}/bad_ca.key`;
    const badCaCert = `${dir}/bad_ca.crt`;
    const badCliKey = `${dir}/bad_cli.key`;
    const badCliCsr = `${dir}/bad_cli.csr`;
    const badCliCert = `${dir}/bad_cli.crt`;

    file.writeFile(srvExt, "subjectAltName=DNS:localhost,IP:127.0.0.1\n");

    // Trusted CA
    runOpenssl(["req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-keyout", caKey, "-out", caCert, "-days", "1", "-nodes", "-subj", "/CN=dyna-interop-ca"]);
    // Server cert signed by trusted CA
    runOpenssl(["req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-keyout", srvKey, "-out", srvCsr, "-nodes", "-subj", "/CN=localhost"]);
    runOpenssl(["x509", "-req", "-in", srvCsr, "-CA", caCert, "-CAkey", caKey,
        "-CAcreateserial", "-out", srvCert, "-days", "1", "-extfile", srvExt]);
    // Valid client cert signed by trusted CA
    runOpenssl(["req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-keyout", cliKey, "-out", cliCsr, "-nodes", "-subj", "/CN=dyna-client"]);
    runOpenssl(["x509", "-req", "-in", cliCsr, "-CA", caCert, "-CAkey", caKey,
        "-CAcreateserial", "-out", cliCert, "-days", "1"]);
    // Untrusted CA + wrong client cert
    runOpenssl(["req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-keyout", badCaKey, "-out", badCaCert, "-days", "1", "-nodes", "-subj", "/CN=untrusted-ca"]);
    runOpenssl(["req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-keyout", badCliKey, "-out", badCliCsr, "-nodes", "-subj", "/CN=rogue-client"]);
    runOpenssl(["x509", "-req", "-in", badCliCsr, "-CA", badCaCert, "-CAkey", badCaKey,
        "-CAcreateserial", "-out", badCliCert, "-days", "1"]);

    return { caCert, srvKey, srvCert, cliKey, cliCert, badCliKey, badCliCert };
}

function rawTcpExchange(host, port, rawReq, timeoutMs = 4000) {
    return new Promise((resolve, reject) => {
        const chunks = [];
        let settled = false;
        let client = null;
        const done = (fn, val) => {
            if (settled) return;
            settled = true;
            clearTimeout(timer);
            try { if (client && !client.closed) client.close(); } catch (e) {}
            fn(val);
        };
        const timer = setTimeout(() => {
            done(reject, new Error(`rawTcpExchange timeout after ${timeoutMs}ms`));
        }, timeoutMs);
        client = TCPServer.connect({ host, port }, {
            connect(conn, err) {
                if (err || !conn) {
                    done(reject, new Error(`connect failed: ${err}`));
                    return;
                }
                conn.write(rawReq);
            },
            data(conn, bytes) {
                chunks.push(bytes);
            },
            close() {
                let total = 0;
                for (const c of chunks) total += c.length;
                const out = new Uint8Array(total);
                let off = 0;
                for (const c of chunks) {
                    out.set(c, off);
                    off += c.length;
                }
                done(resolve, new TextDecoder().decode(out));
            },
        });
    });
}

const t = suite("interop_http");

t.test("fetch GET, POST JSON echo, and chunked transfer", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const health = await fetch(`${HTTP_URL}/health`);
    a.eq(health.status, 200);
    a.eq(await health.text(), "ok");

    const post = await fetch(`${HTTP_URL}/echo?client=dyna`, {
        method: "POST",
        headers: { "Content-Type": "text/plain", "X-Test-Token": "interop-42" },
        body: "hello-node-peer",
    });
    a.eq(post.status, 200);
    a.ok(String(post.headers.get("x-peer") || "").startsWith("node-"), "x-peer header from Node.js");
    const json = await post.json();
    a.eq(json.method, "POST");
    a.eq(json.query.client, "dyna");
    a.eq(json.headers["x-test-token"], "interop-42");
    a.eq(json.body, "hello-node-peer");

    const chunked = await fetch(`${HTTP_URL}/chunked`);
    a.eq(chunked.status, 200);
    a.eq(await chunked.text(), "chunk-1:chunk-2:chunk-3");
});

t.test("WsClient text and binary frame echo against Node.js", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const binPayload = new Uint8Array([1, 2, 3, 250, 251, 252]);
    const result = await new Promise((resolve, reject) => {
        const msgs = [];
        const timer = setTimeout(() => {
            ws.close();
            reject(new Error("WebSocket interop timeout"));
        }, 5000);
        const ws = new WsClient(WS_URL, {
            open(sock) {
                sock.send("hello-ws-text");
                sock.send(binPayload);
            },
            message(sock, data, isBinary) {
                msgs.push({ data, isBinary });
                if (msgs.length === 2) {
                    clearTimeout(timer);
                    sock.close();
                }
            },
            close() {
                clearTimeout(timer);
                resolve(msgs);
            },
        });
    });

    a.eq(result.length, 2);
    a.eq(result[0].isBinary, false);
    a.eq(result[0].data, "hello-ws-text");
    a.eq(result[1].isBinary, true);
    a.eq(result[1].data.length, binPayload.length);
    for (let i = 0; i < binPayload.length; i++) a.eq(result[1].data[i], binPayload[i]);
});

t.test("WsClient edge cases: 256 KiB binary, fragmented multi-frame, ping/pong, clean close 1000", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const bigBin = new Uint8Array(256 * 1024);
    for (let i = 0; i < bigBin.length; i++) bigBin[i] = (i * 31 + 7) & 0xff;
    const expectedHash = SHA256Hex(bigBin);

    const res = await new Promise((resolve, reject) => {
        let gotBig = null;
        let gotFrag = null;
        let gotPongOk = null;
        let closeCode = null;
        const timer = setTimeout(() => {
            try { ws.close(); } catch (e) {}
            reject(new Error(`WS edge-cases timeout (big=${!!gotBig}, frag=${!!gotFrag}, pong=${!!gotPongOk})`));
        }, 10000);
        const ws = new WsClient(WS_URL, {
            open(sock) {
                sock.send(bigBin);
            },
            message(sock, data, isBinary) {
                if (isBinary && !gotBig) {
                    gotBig = data;
                    sock.send("__frag__");
                    return;
                }
                if (!isBinary && data === "frag-1:frag-2:frag-3") {
                    gotFrag = data;
                    sock.send("__ping__");
                    return;
                }
                if (!isBinary && data === "pong-ok") {
                    gotPongOk = data;
                    sock.close();
                    return;
                }
            },
            close(sock, code) {
                closeCode = code;
                clearTimeout(timer);
                resolve({ gotBig, gotFrag, gotPongOk, closeCode });
            },
        });
    });

    a.ok(res.gotBig instanceof Uint8Array, "received 256 KiB binary frame");
    a.eq(res.gotBig.length, bigBin.length);
    a.eq(SHA256Hex(res.gotBig), expectedHash, "256 KiB binary frame SHA-256 matches");
    a.eq(res.gotFrag, "frag-1:frag-2:frag-3", "reassembled 3-frame fragmented text message");
    a.eq(res.gotPongOk, "pong-ok", "DynaJS WsClient auto-replied Pong to Node.js Ping");
    a.eq(res.closeCode, 1000, "clean WebSocket close code 1000");
});

t.test("Real curl <-> DynaJS App: unary, headers, streaming ReadableStream, and gzip compression", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!sys.Which("curl")) a.skip("curl not found in PATH");

    const bigText = "dyna-gzip-interop-payload-".repeat(256); // ~6.6 KiB, compressible
    const app = new App({ host: "127.0.0.1", port: 0, compress: true });
    app.post("/unary", (req) => ({
        status: 201,
        contentType: "application/json",
        headers: { "X-Server-Tag": "dyna-app" },
        body: JSON.stringify({
            reqHeader: req.headers["x-client-id"] || "",
            body: req.body,
        }),
    }));
    app.get("/stream", () => {
        const parts = ["stream-part-1|", "stream-part-2|", "stream-part-3"];
        let idx = 0;
        const stream = new ReadableStream({
            pull(ctrl) {
                if (idx < parts.length) {
                    ctrl.enqueue(new TextEncoder().encode(parts[idx++]));
                } else {
                    ctrl.close();
                }
            },
        });
        return { status: 200, contentType: "text/plain", headers: { "X-Streamed": "yes" }, stream };
    });
    app.get("/gzip", () => ({
        status: 200,
        contentType: "text/plain",
        body: bigText,
    }));
    app.start();

    try {
        const base = `http://127.0.0.1:${app.port}`;

        // 1. Unary POST with custom request/response headers
        const r1 = await runCurl(["-sS", "-D", "-", "-X", "POST", "-H", "X-Client-Id: curl-8",
            "--data", "hello-from-curl", `${base}/unary`]);
        a.eq(r1.code, 0, `curl unary failed: ${r1.stderr}`);
        const [hdr1, body1] = r1.stdout.split("\r\n\r\n");
        a.ok(hdr1.includes("201"), "unary status 201");
        a.ok(hdr1.toLowerCase().includes("x-server-tag: dyna-app"), "custom response header");
        const j1 = JSON.parse(body1);
        a.eq(j1.reqHeader, "curl-8");
        a.eq(j1.body, "hello-from-curl");

        // 2. Streaming chunked response
        const r2 = await runCurl(["-sS", "-D", "-", `${base}/stream`]);
        a.eq(r2.code, 0, `curl stream failed: ${r2.stderr}`);
        const [hdr2, body2] = r2.stdout.split("\r\n\r\n");
        a.ok(hdr2.toLowerCase().includes("transfer-encoding: chunked"), "streaming uses chunked transfer");
        a.ok(hdr2.toLowerCase().includes("x-streamed: yes"), "stream custom header");
        a.eq(body2, "stream-part-1|stream-part-2|stream-part-3");

        // 3. Gzip compression verified via curl --compressed + response header
        const r3 = await runCurl(["-sS", "--compressed", "-D", "-", `${base}/gzip`]);
        a.eq(r3.code, 0, `curl gzip failed: ${r3.stderr}`);
        const [hdr3, body3] = r3.stdout.split("\r\n\r\n");
        a.ok(hdr3.toLowerCase().includes("content-encoding: gzip"), "server negotiated Content-Encoding: gzip");
        a.eq(body3, bigText, "curl decompressed gzip payload matches byte-for-byte");
    } finally {
        app.close();
    }
});

t.test("Real curl <-> DynaJS TLS 1.3 + mTLS server (missing/wrong cert rejected, valid cert accepted)", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!sys.Which("curl") || !sys.Which("openssl")) a.skip("curl and openssl are required");

    const tmpBase = sys.getEnv("TMPDIR") || ".agent-work";
    const dir = `${tmpBase}/dyna_mtls_${sys.pid()}_${Math.floor(Math.random() * 1e6)}`;
    file.makeDir(new file.Path(dir), { recursive: true });

    let srv = null;
    try {
        const fx = makeMtlsFixtures(dir);
        srv = new TCPServer({
            port: 0,
            tls: {
                cert: fx.srvCert,
                key: fx.srvKey,
                ca: fx.caCert,
                requestCert: true,
                alpn: "http/1.1",
            },
        });
        srv.start({
            data(conn, bytes) {
                const text = new TextDecoder().decode(bytes);
                if (text.includes("\r\n\r\n")) {
                    conn.write(
                        "HTTP/1.1 200 OK\r\n" +
                        "Content-Type: text/plain\r\n" +
                        "Content-Length: 9\r\n" +
                        "Connection: close\r\n\r\n" +
                        "mtls-pass"
                    );
                    conn.end();
                }
            },
        });

        const url = `https://127.0.0.1:${srv.port}/secure`;

        // 1. Missing client cert -> TLS handshake rejected
        const noCert = await runCurl(["-sS", "--tlsv1.3", "--cacert", fx.caCert, url]);
        a.ok(noCert.code !== 0, `missing client cert must fail (got rc=${noCert.code})`);

        // 2. Wrong (untrusted CA) client cert -> TLS handshake rejected
        const wrongCert = await runCurl(["-sS", "--tlsv1.3", "--cacert", fx.caCert,
            "--cert", fx.badCliCert, "--key", fx.badCliKey, url]);
        a.ok(wrongCert.code !== 0, `untrusted client cert must fail (got rc=${wrongCert.code})`);

        // 3. Valid client cert + --http2 (clean ALPN negotiation to http/1.1 over TLS 1.3) -> 200 OK
        const okRes = await runCurl(["-sS", "--tlsv1.3", "--http2", "--cacert", fx.caCert,
            "--cert", fx.cliCert, "--key", fx.cliKey, "-w", "\n%{http_code}|%{ssl_verify_result}", url]);
        a.eq(okRes.code, 0, `valid mTLS cert failed: ${okRes.stderr}`);
        a.eq(okRes.stdout, "mtls-pass\n200|0");
    } finally {
        if (srv && !srv.closed) srv.close();
        try { file.remove(new file.Path(dir), { recursive: true }); } catch (e) {}
    }
});

t.test("DynaJS App.proxy to Node.js: X-Forwarded-Proto, 512 KiB stream, and CRLF injection rejection", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const { host, port } = parseHostPort(HTTP_URL);

    const proxy = new App({ host: "127.0.0.1", port: 0, compress: false });
    proxy.proxy("/up", { host, port, timeoutMs: 10000 });
    proxy.start();

    try {
        const base = `http://127.0.0.1:${proxy.port}`;

        // 1. Proxy forwards to Node.js with X-Forwarded-Proto: http
        const echoRes = await fetch(`${base}/up/echo?via=proxy`, {
            method: "POST",
            headers: { "Content-Type": "text/plain", "X-Custom": "proxied" },
            body: "proxy-body",
        });
        a.eq(echoRes.status, 200);
        const echoJson = await echoRes.json();
        a.eq(echoJson.headers["x-forwarded-proto"], "http", "X-Forwarded-Proto injected by App.proxy");
        a.ok(String(echoJson.headers["via"] || "").includes("dynajs"), "Via header injected by App.proxy");
        a.eq(echoJson.headers["x-custom"], "proxied");
        a.eq(echoJson.body, "proxy-body");

        // 2. Large 512 KiB response streamed through proxy
        const bigRes = await fetch(`${base}/up/large512k`);
        a.eq(bigRes.status, 200);
        const bigBuf = new Uint8Array(await bigRes.arrayBuffer());
        a.eq(bigBuf.length, 512 * 1024, "512 KiB proxied payload length");
        const expectedSha = bigRes.headers.get("x-payload-sha256");
        a.ok(!!expectedSha, "upstream provided X-Payload-Sha256");
        a.eq(SHA256Hex(bigBuf), expectedSha, "512 KiB proxied payload SHA-256 matches");

        // 3. CRLF header injection rejected on client (HTTPClient/fetch) AND on proxy wire
        let clientRejected = false;
        try {
            const hc = new HTTPClient();
            try {
                await hc.get(`${base}/up/health`, { "X-Evil": "ok\r\nX-Injected: pwn" });
            } finally {
                hc.close();
            }
        } catch (e) {
            clientRejected = true;
        }
        a.ok(clientRejected, "HTTPClient rejects CRLF header injection");

        // Raw wire smuggling attempt with bare CR inside header value
        const rawSmuggle = await rawTcpExchange(
            "127.0.0.1",
            proxy.port,
            "GET /up/health HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Bad: val\rX-Smuggled: 1\r\nConnection: close\r\n\r\n"
        );
        a.ok(rawSmuggle.startsWith("HTTP/1.1 400"), `proxy must reject malformed CR header with 400 (got: ${rawSmuggle.slice(0, 60)})`);
    } finally {
        proxy.close();
    }
});

t.test("HTTPServer Slowloris requestTimeoutMs closes stalled partial-header client", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const srv = new HTTPServer({
        host: "127.0.0.1",
        port: 0,
        requestTimeoutMs: 400,
        routes: { "/ok": "alive" },
    });
    srv.start();

    try {
        const t0 = Date.now();
        const closed = await new Promise((resolve, reject) => {
            let client = null;
            const timer = setTimeout(() => {
                try { if (client && !client.closed) client.close(); } catch (e) {}
                reject(new Error("HTTPServer did not close Slowloris client within 3000ms"));
            }, 3000);
            client = TCPServer.connect({ host: "127.0.0.1", port: srv.port }, {
                connect(conn, err) {
                    if (err || !conn) {
                        clearTimeout(timer);
                        reject(new Error(`connect failed: ${err}`));
                        return;
                    }
                    // Send incomplete HTTP request headers (no terminating \r\n\r\n) and stall
                    conn.write("GET /ok HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Slow: ");
                },
                close() {
                    clearTimeout(timer);
                    resolve(Date.now() - t0);
                },
            });
        });
        a.ok(closed >= 200 && closed < 2800, `Slowloris connection closed by requestTimeoutMs in ${closed}ms`);

        // Verify server remains healthy for normal requests afterward
        const res = await fetch(`http://127.0.0.1:${srv.port}/ok`);
        a.eq(res.status, 200);
        a.eq(await res.text(), "alive");
    } finally {
        srv.close();
    }
});

await t.run();
