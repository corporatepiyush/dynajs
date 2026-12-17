// s3_fake.js -- in-process S3, STS and instance-metadata fake for the dyna:s3 suites. It verifies SigV4 (header,
// query, aws-chunked signed/unsigned with trailers), payload hashes, Content-MD5 and x-amz-checksum-* with its own
// implementation over dyna:hash/dyna:crypto, so the client's core signer is never its own oracle.
import { TCPServer } from "dyna:net";
import { HMAC } from "dyna:crypto";
import { SHA256Hex, SHA256, SHA1, MD5, CRC32, CRC32C } from "dyna:hash";

export const enc = new TextEncoder();
const dec = new TextDecoder();
export const text = (u8) => dec.decode(u8);
export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
export const AK = "AKIDFAKE", SK = "fake/secret+key", REGION = "us-east-1";

const hex = (u8) => Array.from(u8, (b) => b.toString(16).padStart(2, "0")).join("");
export const b64 = (u8) => { let s = ""; for (let i = 0; i < u8.length; i += 8192) s += String.fromCharCode.apply(null, u8.subarray(i, i + 8192)); return btoa(s); };
const unb64 = (s) => Uint8Array.from(atob(s), (c) => c.charCodeAt(0));
const be32 = (v) => new Uint8Array([v >>> 24, v >>> 16, v >>> 8, v]);

const CRC64_TAB = (() => {
    const t = [];
    for (let i = 0; i < 256; i++) { let c = BigInt(i); for (let k = 0; k < 8; k++) c = c & 1n ? (c >> 1n) ^ 0x9a6c9329ac4bc9b5n : c >> 1n; t.push(c); }
    return t;
})();
export function crc64nvme(d) {
    let c = 0xffffffffffffffffn;
    for (let i = 0; i < d.length; i++) c = CRC64_TAB[Number((c ^ BigInt(d[i])) & 255n)] ^ (c >> 8n);
    return c ^ 0xffffffffffffffffn;
}
export function checksum(alg, data) {
    if (alg === "crc32") return b64(be32(CRC32(data)));
    if (alg === "crc32c") return b64(be32(CRC32C(data)));
    if (alg === "sha1") return b64(SHA1(data));
    if (alg === "sha256") return b64(SHA256(data));
    const v = crc64nvme(data), o = new Uint8Array(8);
    for (let i = 0; i < 8; i++) o[i] = Number((v >> BigInt(56 - 8 * i)) & 255n);
    return b64(o);
}

const uriEncode = (s, slash) => Array.from(enc.encode(s), (b) => {
    const c = String.fromCharCode(b);
    return /[A-Za-z0-9._~-]/.test(c) || (slash && c === "/") ? c : "%" + b.toString(16).toUpperCase().padStart(2, "0");
}).join("");
const xmlEsc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
const xmlUn = (s) => s.replace(/&#x([0-9A-Fa-f]+);|&#(\d+);|&(amp|lt|gt|quot|apos);/g, (_, h, d, n) => h ? String.fromCodePoint(parseInt(h, 16)) : d ? String.fromCodePoint(+d) : { amp: "&", lt: "<", gt: ">", quot: '"', apos: "'" }[n]);
const tag = (n, v) => `<${n}>${xmlEsc(v)}</${n}>`;
const urlKey = (s) => uriEncode(s, true).replace(/%20/g, "+");

function sigKey(secret, date, region, service) {
    let k = HMAC("sha256", "AWS4" + secret, date);
    for (const x of [region, service, "aws4_request"]) k = HMAC("sha256", k, x);
    return k;
}

const unq = (s) => decodeURIComponent(s.replace(/\+/g, "%20"));
const canonicalPath = (p) => p.split("/").map((seg) => uriEncode(decodeURIComponent(seg), false)).join("/");
function canonicalQuery(raw, skip) {
    const pairs = raw ? raw.split("&").filter((p) => p).map((p) => { const i = p.indexOf("="); return i < 0 ? [unq(p), ""] : [unq(p.slice(0, i)), unq(p.slice(i + 1))]; }) : [];
    return pairs.filter(([k]) => k !== skip).map(([k, v]) => [uriEncode(k, false), uriEncode(v, false)])
        .sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : a[1] < b[1] ? -1 : a[1] > b[1] ? 1 : 0).map((p) => p.join("=")).join("&");
}
export function requestOfUrl(method, url, headers = {}) {
    const m = /^https?:\/\/([^/?]+)(\/[^?]*)?(?:\?(.*))?$/.exec(url);
    const rawQuery = m[3] || "", query = {};
    for (const p of rawQuery.split("&")) if (p) { const i = p.indexOf("="); query[unq(i < 0 ? p : p.slice(0, i))] = i < 0 ? "" : unq(p.slice(i + 1)); }
    return { method, path: m[2] || "/", rawQuery, query, headers: { host: m[1], ...headers } };
}

export function verifyAuth(req, creds) {
    const q = req.query;
    let ak, scope, signed, sig, date, payload, query;
    const auth = req.headers["authorization"];
    if (auth) {
        const m = /^AWS4-HMAC-SHA256 Credential=([^/]+)\/([^,]+), SignedHeaders=([^,]+), Signature=([0-9a-f]{64})$/.exec(auth);
        if (!m) return { error: "AuthorizationHeaderMalformed" };
        [, ak, scope, signed, sig] = m;
        date = req.headers["x-amz-date"];
        payload = req.headers["x-amz-content-sha256"];
        query = canonicalQuery(req.rawQuery);
    } else if (q["X-Amz-Signature"]) {
        [ak] = q["X-Amz-Credential"].split("/");
        scope = q["X-Amz-Credential"].slice(ak.length + 1);
        signed = q["X-Amz-SignedHeaders"];
        sig = q["X-Amz-Signature"];
        date = q["X-Amz-Date"];
        payload = "UNSIGNED-PAYLOAD";
        query = canonicalQuery(req.rawQuery, "X-Amz-Signature");
        if (Date.now() > Date.UTC(+date.slice(0, 4), +date.slice(4, 6) - 1, +date.slice(6, 8), +date.slice(9, 11), +date.slice(11, 13), +date.slice(13, 15)) + 1000 * +q["X-Amz-Expires"]) return { error: "AccessDenied" };
    } else return { anonymous: true };
    const c = creds.get(ak);
    if (!c) return { error: "InvalidAccessKeyId" };
    if (c.token && (req.headers["x-amz-security-token"] || q["X-Amz-Security-Token"]) !== c.token) return { error: "InvalidToken" };
    const names = signed.split(";");
    if (!names.includes("host") || (auth && !names.includes("x-amz-content-sha256"))) return { error: "SignatureDoesNotMatch" };
    for (const h of Object.keys(req.headers)) if (h.startsWith("x-amz-") && !names.includes(h) && auth) return { error: "UnsignedHeader:" + h };
    if (names.some((n, i) => i && names[i - 1] > n)) return { error: "SignatureDoesNotMatch" };
    const canon = names.map((n) => n + ":" + String(req.headers[n] ?? "").trim().replace(/[ \t]+/g, " ") + "\n").join("");
    const cr = [req.method, canonicalPath(req.path), query, canon, signed, payload].join("\n");
    const sts = ["AWS4-HMAC-SHA256", date, scope, SHA256Hex(cr)].join("\n");
    const [d8, region, service] = scope.split("/");
    if (!date.startsWith(d8)) return { error: "SignatureDoesNotMatch" };
    const key = sigKey(c.secret, d8, region, service);
    const want = hex(HMAC("sha256", key, sts));
    if (want !== sig) return { error: "SignatureDoesNotMatch" };
    return { ak, key, date, scope, seed: sig, payload, region };
}

function decodeChunked(req, auth, st) {
    const signed = req.headers["x-amz-content-sha256"].startsWith("STREAMING-AWS4");
    const trailerName = req.headers["x-amz-trailer"];
    const b = req.body;
    let at = 0, prev = auth.seed;
    const parts = [];
    const line = () => { let e = at; while (e < b.length && !(b[e] === 13 && b[e + 1] === 10)) e++; if (e >= b.length) throw new Error("unterminated line"); const s = text(b.subarray(at, e)); at = e + 2; return s; };
    for (;;) {
        const m = /^([0-9a-f]+)(?:;chunk-signature=([0-9a-f]{64}))?$/.exec(line());
        if (!m) throw new Error("bad chunk head");
        const n = parseInt(m[1], 16), data = b.subarray(at, at + n);
        if (data.length !== n) throw new Error("short chunk");
        if (signed) {
            const sts = ["AWS4-HMAC-SHA256-PAYLOAD", auth.date, auth.scope, prev, SHA256Hex(""), SHA256Hex(data)].join("\n");
            prev = hex(HMAC("sha256", auth.key, sts));
            if (prev !== m[2]) throw new Error("chunk signature");
        } else if (m[2]) throw new Error("unexpected chunk signature");
        if (!n) break;
        st.chunks.push(n);
        parts.push(data);
        at += n;
        if (b[at] !== 13 || b[at + 1] !== 10) throw new Error("chunk crlf");
        at += 2;
    }
    const data = concat(parts);
    let trailer = null;
    if (trailerName) {
        const t = line(), i = t.indexOf(":");
        if (t.slice(0, i) !== trailerName) throw new Error("trailer name");
        trailer = t.slice(i + 1);
        if (checksum(trailerName.slice("x-amz-checksum-".length), data) !== trailer) throw new Error("trailer checksum");
        if (signed) {
            const m = /^x-amz-trailer-signature:([0-9a-f]{64})$/.exec(line());
            const sts = ["AWS4-HMAC-SHA256-TRAILER", auth.date, auth.scope, prev, SHA256Hex(trailerName + ":" + trailer + "\n")].join("\n");
            if (!m || hex(HMAC("sha256", auth.key, sts)) !== m[1]) throw new Error("trailer signature");
        }
    }
    if (line() !== "" || at !== b.length) throw new Error("trailing bytes");
    if (String(data.length) !== req.headers["x-amz-decoded-content-length"]) throw new Error("decoded length");
    return { data, trailer: trailer && { name: trailerName, value: trailer } };
}

export function concat(parts) {
    let n = 0;
    for (const p of parts) n += p.length;
    const out = new Uint8Array(n);
    let at = 0;
    for (const p of parts) { out.set(p, at); at += p.length; }
    return out;
}

const STORED = ["content-type", "cache-control", "content-disposition", "content-encoding", "content-language", "expires", "x-amz-storage-class", "x-amz-server-side-encryption", "x-amz-server-side-encryption-aws-kms-key-id"];
const CODES = { 200: "OK", 204: "No Content", 206: "Partial Content", 301: "Moved Permanently", 304: "Not Modified", 400: "Bad Request", 403: "Forbidden", 404: "Not Found", 405: "Method Not Allowed", 409: "Conflict", 412: "Precondition Failed", 416: "Range Not Satisfiable", 500: "Internal Server Error", 501: "Not Implemented", 503: "Service Unavailable" };

export function fakeS3(o = {}) {
    const st = {
        log: [], conns: 0, chunks: [], faults: [], creds: new Map([[AK, { secret: SK }]]), buckets: new Map(), uploads: new Map(), seq: 0,
        imds: { calls: [], expires: 3600 }, sts: [], maxInFlight: 0, inFlight: 0,
    };
    const bucket = (name) => { let b = st.buckets.get(name); if (!b) st.buckets.set(name, (b = new Map())); return b; };
    st.bucket = bucket;
    const latest = (b, key, vid) => {
        const vs = b.get(key);
        if (!vs) return null;
        return vid ? vs.find((v) => v.vid === vid) || null : vs[vs.length - 1];
    };
    const etagOf = (data) => '"' + hex(MD5(data)) + '"';
    const put = (bn, key, obj) => {
        const b = bucket(bn);
        const versioned = bn.startsWith("versioned");
        obj.vid = versioned ? "v" + ++st.seq : undefined;
        obj.mtime = new Date(Date.UTC(2026, 0, 2, 3, 4, 5));
        if (versioned && b.get(key)) b.get(key).push(obj); else b.set(key, [obj]);
        return obj;
    };
    st.put = (bn, key, data, headers = {}) => put(bn, key, { data: typeof data === "string" ? enc.encode(data) : data, headers, etag: etagOf(typeof data === "string" ? enc.encode(data) : data), meta: {}, sums: {} });
    st.get = (bn, key) => { const v = latest(bucket(bn), key); return v && !v.marker ? v : null; };

    const ending = new Set();
    const dead = new WeakSet();
    const finish = (c) => { dead.add(c); if (c.bufferedAmount) ending.add(c); else c.end(); };
    const reply = (c, req, status, headers = {}, body = null) => {
        const data = body === null ? new Uint8Array(0) : typeof body === "string" ? enc.encode(body) : body;
        const h = { "x-amz-request-id": "REQ" + st.log.length, "x-amz-id-2": "HOST2", date: new Date(st.now || Date.now()).toUTCString(), ...headers };
        if (!("content-length" in h) && !req.noLength && status !== 204 && status !== 304) h["content-length"] = data.length;
        let head = `HTTP/1.1 ${status} ${CODES[status] || "X"}\r\n`;
        for (const [k, v] of Object.entries(h)) head += `${k}: ${v}\r\n`;
        head += "\r\n";
        const out = req.method === "HEAD" || status === 204 || status === 304 ? enc.encode(head) : concat([enc.encode(head), data]);
        try {
            if (req.cut !== undefined) { c.write(out.subarray(0, out.length - req.cut)); finish(c); return; }
            c.write(out);
            if (req.headers["connection"] === "close" || req.closeAfter) finish(c);
        } catch (e) {}
    };
    const fail = (c, req, status, code, msg = code, extra = {}) => reply(c, req, status, { "content-type": "application/xml", ...extra },
        `<?xml version="1.0" encoding="UTF-8"?>\n<Error><Code>${code}</Code><Message>${xmlEsc(msg)}</Message><RequestId>RID</RequestId><HostId>HID</HostId><Resource>${xmlEsc(req.path)}</Resource></Error>`);
    const xml = (c, req, body, headers = {}) => reply(c, req, 200, { "content-type": "application/xml", ...headers }, '<?xml version="1.0" encoding="UTF-8"?>\n' + body);

    const objectHeaders = (v, req) => {
        const h = { etag: v.etag, "last-modified": v.mtime.toUTCString(), "accept-ranges": "bytes", ...v.headers };
        if (v.vid) h["x-amz-version-id"] = v.vid;
        for (const [k, x] of Object.entries(v.meta)) h["x-amz-meta-" + k] = x;
        if (req.headers["x-amz-checksum-mode"] === "ENABLED")
            for (const [k, x] of Object.entries(v.sums)) h["x-amz-checksum-" + k] = x;
        if (v.sumType) h["x-amz-checksum-type"] = v.sumType;
        return h;
    };
    const conditional = (req, v, prefix = "") => {
        const im = req.headers[prefix + "if-match"], inm = req.headers[prefix + "if-none-match"];
        if (im !== undefined && (!v || (im !== "*" && im !== v.etag))) return 412;
        if (inm !== undefined && v && (inm === "*" || inm === v.etag)) return prefix || req.method === "PUT" || req.method === "POST" ? 412 : 304;
        const um = req.headers[prefix + "if-unmodified-since"], ms = req.headers[prefix + "if-modified-since"];
        if (um && v && v.mtime > new Date(um)) return 412;
        if (ms && v && v.mtime <= new Date(ms) && inm === undefined) return prefix ? 412 : 304;
        return 0;
    };
    const copySource = (req) => {
        const [p, q] = req.headers["x-amz-copy-source"].split("?versionId=");
        const [, bn, ...rest] = p.split("/");
        const v = latest(bucket(decodeURIComponent(bn)), rest.map(decodeURIComponent).join("/"), q && decodeURIComponent(q));
        return v && !v.marker ? v : null;
    };
    const range = (h, n) => {
        const m = /^bytes=(\d*)-(\d*)$/.exec(h);
        let a, b;
        if (m[1] === "") { a = Math.max(0, n - +m[2]); b = n - 1; } else { a = +m[1]; b = m[2] === "" ? n - 1 : Math.min(+m[2], n - 1); }
        return a < n && a <= b ? [a, b] : null;
    };

    const sums = (req, data) => {
        const out = {};
        for (const [k, v] of Object.entries(req.headers)) {
            const m = /^x-amz-checksum-(crc32|crc32c|crc64nvme|sha1|sha256)$/.exec(k);
            if (!m) continue;
            if (checksum(m[1], data) !== v) throw new Error("BadDigest");
            out[m[1]] = v;
        }
        if (req.trailer) out[req.trailer.name.slice(15)] = req.trailer.value;
        if (req.headers["content-md5"] && req.headers["content-md5"] !== b64(MD5(data))) throw new Error("BadDigest");
        return out;
    };

    function listPage(c, req, bn, q) {
        const b = bucket(bn), max = q["max-keys"] === undefined ? 1000 : +q["max-keys"], prefix = q.prefix || "", delim = q.delimiter || "";
        const url = q["encoding-type"] === "url";
        const k = (s) => url ? urlKey(s) : s;
        const versions = q.versions !== undefined;
        const keys = [...b.keys()].filter((x) => x.startsWith(prefix)).sort();
        const after = versions ? q["key-marker"] || "" : q["continuation-token"] ? atob(q["continuation-token"]) : q["start-after"] || "";
        const out = [], prefixes = [];
        let count = 0, last = "", truncated = false;
        for (const key of keys) {
            if (key <= after) continue;
            const d = delim ? key.indexOf(delim, prefix.length) : -1;
            const group = d >= 0 ? key.slice(0, d + delim.length) : null;
            if (group && after && group <= after && after.startsWith(group)) continue;
            if (group && prefixes.includes(group)) { last = key; continue; }
            const all = b.get(key), cur = all[all.length - 1];
            if (!group && !versions && cur.marker) continue;
            if (count >= max) { truncated = true; break; }
            count++;
            last = key;
            if (group) { prefixes.push(group); continue; }
            if (!versions) out.push(`<Contents>${tag("Key", k(key))}<LastModified>2026-01-02T03:04:05.000Z</LastModified>${tag("ETag", cur.etag)}<Size>${cur.data.length}</Size><StorageClass>STANDARD</StorageClass>${q["fetch-owner"] === "true" ? "<Owner><ID>o1</ID><DisplayName>me</DisplayName></Owner>" : ""}</Contents>`);
            else for (const v of [...all].reverse()) {
                const el = v.marker ? "DeleteMarker" : "Version";
                out.push(`<${el}>${tag("Key", k(key))}${tag("VersionId", v.vid || "null")}<IsLatest>${v === cur}</IsLatest><LastModified>2026-01-02T03:04:05.000Z</LastModified>${v.marker ? "" : tag("ETag", v.etag) + `<Size>${v.data.length}</Size>`}</${el}>`);
            }
        }
        const cps = prefixes.map((p) => `<CommonPrefixes>${tag("Prefix", k(p))}</CommonPrefixes>`).join("");
        const name = versions ? "ListVersionsResult" : "ListBucketResult";
        const next = !truncated ? "" : versions ? tag("NextKeyMarker", k(last)) + tag("NextVersionIdMarker", "x") : tag("NextContinuationToken", btoa(last));
        xml(c, req, `<${name} xmlns="http://s3.amazonaws.com/doc/2006-03-01/">${tag("Name", bn)}${tag("Prefix", k(prefix))}${delim ? tag("Delimiter", k(delim)) : ""}<KeyCount>${count}</KeyCount><MaxKeys>${max}</MaxKeys>${url ? "<EncodingType>url</EncodingType>" : ""}<IsTruncated>${truncated}</IsTruncated>${next}${out.join("")}${cps}</${name}>`);
    }

    function handle(c, req) {
        const q = req.query, h = req.headers;
        st.log.push(req);
        for (const f of st.faults) {
            if (f.times <= 0 || (f.match && !f.match(req))) continue;
            f.times--;
            if (f.drop) { c.close(); return; }
            if (f.silent) return;
            if (f.cut !== undefined) { req.cut = f.cut; break; }
            if (f.closeAfter) { req.closeAfter = true; break; }
            if (f.raw) { c.write(enc.encode(f.raw)); finish(c); return; }
            if (f.status === 200) return xml(c, req, `<Error><Code>${f.code}</Code><Message>embedded</Message></Error>`);
            return fail(c, req, f.status, f.code, f.msg || f.code, f.headers);
        }
        if (req.path === "/latest/api/token" && req.method === "PUT") {
            st.imds.calls.push("token");
            if (!h["x-aws-ec2-metadata-token-ttl-seconds"]) return reply(c, req, 400);
            return reply(c, req, 200, {}, "IMDSTOKEN");
        }
        if (req.path.startsWith("/latest/meta-data/iam/security-credentials/")) {
            st.imds.calls.push(req.path);
            if (h["x-aws-ec2-metadata-token"] !== "IMDSTOKEN") return reply(c, req, 403);
            const role = req.path.slice("/latest/meta-data/iam/security-credentials/".length);
            if (!role) return reply(c, req, 200, {}, "my-role\nother");
            st.creds.set("AKIDIMDS", { secret: "imds-secret", token: "imds-token" });
            return reply(c, req, 200, {}, JSON.stringify({ Code: "Success", AccessKeyId: "AKIDIMDS", SecretAccessKey: "imds-secret", Token: "imds-token", Expiration: new Date(Date.now() + st.imds.expires * 1000).toISOString() }, null, 2));
        }
        if (req.method === "POST" && req.path === "/sts") {
            const f = Object.fromEntries(text(req.body).split("&").map((p) => p.split("=").map(decodeURIComponent)));
            st.sts.push(f);
            if (f.Action !== "AssumeRoleWithWebIdentity" || f.WebIdentityToken !== "web.identity.token") return fail(c, req, 400, "InvalidIdentityToken");
            st.creds.set("AKIDWEB", { secret: "web-secret", token: "web-token" });
            return xml(c, req, `<AssumeRoleWithWebIdentityResponse><AssumeRoleWithWebIdentityResult><Credentials><AccessKeyId>AKIDWEB</AccessKeyId><SecretAccessKey>web-secret</SecretAccessKey><SessionToken>web-token</SessionToken><Expiration>${new Date(Date.now() + 3600000).toISOString()}</Expiration></Credentials></AssumeRoleWithWebIdentityResult></AssumeRoleWithWebIdentityResponse>`);
        }
        const auth = verifyAuth(req, st.creds);
        if (auth.error) return fail(c, req, 403, auth.error.split(":")[0], auth.error);
        if (auth.anonymous && !o.anonymous) return fail(c, req, 403, "AccessDenied");
        req.auth = auth;
        const sha = h["x-amz-content-sha256"];
        try {
            if (sha && sha.startsWith("STREAMING-")) {
                if (h["content-encoding"] === undefined || !h["content-encoding"].startsWith("aws-chunked")) throw new Error("no aws-chunked");
                const d = decodeChunked(req, auth, st);
                req.wire = req.body.length;
                req.body = d.data;
                req.trailer = d.trailer;
            } else if (sha && sha !== "UNSIGNED-PAYLOAD" && sha !== SHA256Hex(req.body)) {
                return fail(c, req, 400, "XAmzContentSHA256Mismatch");
            }
            route(c, req);
        } catch (e) {
            fail(c, req, 400, e.message === "BadDigest" ? "BadDigest" : "InvalidRequest", e.message);
        }
    }

    function route(c, req) {
        const q = req.query, h = req.headers;
        let [, bn, ...rest] = req.path.split("/");
        bn = decodeURIComponent(bn || "");
        let key = rest.length ? rest.map(decodeURIComponent).join("/") : null;
        const host = h.host.split(":")[0];
        if (host.startsWith("vbkt.")) { key = req.path.length > 1 ? decodeURIComponent(req.path.slice(1)) : null; bn = "vbkt"; }
        if (bn === "missing") return fail(c, req, 404, "NoSuchBucket", "no bucket", { "x-amz-bucket-region": "eu-west-1" });
        const b = bucket(bn);
        if (key === null) {
            if (req.method === "GET" && q.uploads !== undefined) {
                const all = [...st.uploads.values()].filter((u) => u.bucket === bn && u.key.startsWith(q.prefix || "")).sort((a, z) => a.key < z.key ? -1 : a.key > z.key ? 1 : a.id < z.id ? -1 : 1);
                const from = all.filter((u) => !q["key-marker"] || u.key > q["key-marker"] || (u.key === q["key-marker"] && u.id > (q["upload-id-marker"] || "")));
                const max = +(q["max-uploads"] || 1000), page = from.slice(0, max), more = from.length > page.length;
                const url = q["encoding-type"] === "url", k = (s) => url ? urlKey(s) : s;
                return xml(c, req, `<ListMultipartUploadsResult>${tag("Bucket", bn)}${url ? "<EncodingType>url</EncodingType>" : ""}<IsTruncated>${more}</IsTruncated>${more ? tag("NextKeyMarker", k(page.at(-1).key)) + tag("NextUploadIdMarker", page.at(-1).id) : ""}${page.map((u) => `<Upload>${tag("Key", k(u.key))}${tag("UploadId", u.id)}<Initiated>2026-01-02T03:04:05.000Z</Initiated></Upload>`).join("")}</ListMultipartUploadsResult>`);
            }
            if (req.method === "GET" && (q["list-type"] === "2" || q.versions !== undefined)) return listPage(c, req, bn, q);
            if (req.method === "POST" && q.delete !== undefined) {
                sums(req, req.body);
                if (!h["content-md5"]) return fail(c, req, 400, "InvalidRequest", "Content-MD5 required");
                const body = text(req.body), quiet = body.includes("<Quiet>true</Quiet>");
                let out = "";
                for (const m of body.matchAll(/<Object><Key>([\s\S]*?)<\/Key>(?:<VersionId>([\s\S]*?)<\/VersionId>)?<\/Object>/g)) {
                    const k = xmlUn(m[1]);
                    if (k.startsWith("locked/")) { out += `<Error>${tag("Key", k)}<Code>AccessDenied</Code><Message>locked</Message></Error>`; continue; }
                    b.delete(k);
                    if (!quiet) out += `<Deleted>${tag("Key", k)}${m[2] ? tag("VersionId", xmlUn(m[2])) : ""}</Deleted>`;
                }
                return xml(c, req, `<DeleteResult>${out}</DeleteResult>`);
            }
            return fail(c, req, 501, "NotImplemented");
        }
        if (req.method === "POST" && q.uploads !== undefined) {
            const id = "up+/=" + ++st.seq;
            const meta = {}, headers = {};
            for (const n of STORED) if (h[n] !== undefined) headers[n] = h[n];
            for (const [k, v] of Object.entries(h)) if (k.startsWith("x-amz-meta-")) meta[k.slice(11)] = v;
            st.uploads.set(id, { id, bucket: bn, key, parts: new Map(), headers, meta, algo: h["x-amz-checksum-algorithm"], type: h["x-amz-checksum-type"], req });
            return xml(c, req, `<InitiateMultipartUploadResult>${tag("Bucket", bn)}${tag("Key", key)}${tag("UploadId", id)}</InitiateMultipartUploadResult>`);
        }
        if (q.uploadId !== undefined) {
            const up = st.uploads.get(q.uploadId);
            if (!up || up.key !== key) return fail(c, req, 404, "NoSuchUpload");
            if (req.method === "PUT") {
                let data = req.body;
                if (h["x-amz-copy-source"]) {
                    const src = copySource(req);
                    if (!src) return fail(c, req, 404, "NoSuchKey");
                    const r = h["x-amz-copy-source-range"] ? range(h["x-amz-copy-source-range"], src.data.length) : null;
                    data = r ? src.data.subarray(r[0], r[1] + 1) : src.data;
                }
                const s = sums(req, req.body);
                if (up.algo && !h["x-amz-copy-source"] && !s[up.algo.toLowerCase()]) return fail(c, req, 400, "InvalidRequest", "part checksum missing");
                const part = { data: data.slice(), etag: etagOf(data), sums: s };
                up.parts.set(+q.partNumber, part);
                if (h["x-amz-copy-source"]) return xml(c, req, `<CopyPartResult>${tag("ETag", part.etag)}<LastModified>2026-01-02T03:04:05.000Z</LastModified></CopyPartResult>`);
                const out = { etag: part.etag };
                for (const [k, v] of Object.entries(s)) out["x-amz-checksum-" + k] = v;
                return reply(c, req, 200, out);
            }
            if (req.method === "DELETE") { st.uploads.delete(q.uploadId); st.aborted = (st.aborted || 0) + 1; return reply(c, req, 204); }
            if (req.method === "GET") {
                const max = +(q["max-parts"] || 1000), after = +(q["part-number-marker"] || 0);
                const nums = [...up.parts.keys()].sort((a, z) => a - z).filter((n) => n > after);
                const page = nums.slice(0, max), more = nums.length > page.length;
                return xml(c, req, `<ListPartsResult>${tag("Bucket", bn)}${tag("Key", key)}<IsTruncated>${more}</IsTruncated>${more ? `<NextPartNumberMarker>${page.at(-1)}</NextPartNumberMarker>` : ""}${page.map((n) => `<Part><PartNumber>${n}</PartNumber><LastModified>2026-01-02T03:04:05.000Z</LastModified>${tag("ETag", up.parts.get(n).etag)}<Size>${up.parts.get(n).data.length}</Size></Part>`).join("")}</ListPartsResult>`);
            }
            if (req.method === "POST") {
                const body = text(req.body);
                const parts = [...body.matchAll(/<Part>([\s\S]*?)<\/Part>/g)].map((m) => ({
                    n: +/<PartNumber>(\d+)<\/PartNumber>/.exec(m[1])[1],
                    etag: xmlUn(/<ETag>([\s\S]*?)<\/ETag>/.exec(m[1])[1]),
                    sum: (/<Checksum(CRC32C|CRC32|CRC64NVME|SHA1|SHA256)>([^<]*)</.exec(m[1]) || [])[2],
                }));
                let prev = 0;
                for (const p of parts) {
                    if (p.n <= prev) return fail(c, req, 400, "InvalidPartOrder");
                    prev = p.n;
                    const s = up.parts.get(p.n);
                    if (!s || s.etag !== p.etag) return fail(c, req, 400, "InvalidPart");
                    if (up.algo && s.sums[up.algo.toLowerCase()] !== p.sum && Object.keys(s.sums).length) return fail(c, req, 400, "BadDigest", "complete checksum");
                }
                if (parts.slice(0, -1).some((p) => up.parts.get(p.n).data.length < (o.minPart ?? 5 * 1048576))) return fail(c, req, 400, "EntityTooSmall");
                const data = concat(parts.map((p) => up.parts.get(p.n).data));
                const cur = latest(b, key);
                const cond = conditional(req, cur && !cur.marker ? cur : null);
                if (cond) return fail(c, req, cond, "PreconditionFailed");
                const etag = '"' + hex(MD5(concat(parts.map((p) => MD5(up.parts.get(p.n).data))))) + "-" + parts.length + '"';
                const v = put(bn, key, { data, headers: up.headers, meta: up.meta, etag, sums: {}, partCount: parts.length });
                let extra = "";
                if (up.algo === "CRC64NVME") { v.sums = { crc64nvme: checksum("crc64nvme", data) }; v.sumType = "FULL_OBJECT"; }
                else if (up.algo) { const a = up.algo.toLowerCase(); v.sums = { [a]: checksum(a, concat(parts.map((p) => unb64(up.parts.get(p.n).sums[a])))) + "-" + parts.length }; v.sumType = "COMPOSITE"; }
                for (const [k, x] of Object.entries(v.sums)) extra += tag("Checksum" + k.toUpperCase(), x);
                st.uploads.delete(q.uploadId);
                return xml(c, req, `<CompleteMultipartUploadResult>${tag("Location", "http://x/" + bn + "/" + key)}${tag("Bucket", bn)}${tag("Key", key)}${tag("ETag", etag)}${extra}</CompleteMultipartUploadResult>`, v.vid ? { "x-amz-version-id": v.vid } : {});
            }
        }
        const found = latest(b, key, q.versionId);
        const obj = found && !found.marker ? found : null;
        if (req.method === "GET" || req.method === "HEAD") {
            if (!obj) return fail(c, req, 404, "NoSuchKey", "The specified key does not exist.", found ? { "x-amz-delete-marker": "true", "x-amz-version-id": found.vid } : {});
            const cond = conditional(req, obj);
            if (cond === 304) return reply(c, req, 304, { etag: obj.etag });
            if (cond) return fail(c, req, cond, "PreconditionFailed");
            if (obj.ssec && h["x-amz-server-side-encryption-customer-key-md5"] !== obj.ssec) return fail(c, req, 403, "AccessDenied", "SSE-C key");
            const headers = objectHeaders(obj, req);
            if (obj.ssec) headers["x-amz-server-side-encryption-customer-algorithm"] = "AES256";
            for (const [k, v] of Object.entries(q)) if (k.startsWith("response-")) headers[k.slice(9)] = v;
            let data = obj.data;
            if (obj.corrupt) { data = data.slice(); data[data.length >> 1] ^= 1; }
            if (h.range) {
                const r = range(h.range, data.length);
                if (!r) return fail(c, req, 416, "InvalidRange");
                headers["content-range"] = `bytes ${r[0]}-${r[1]}/${data.length}`;
                return reply(c, req, 206, headers, req.method === "HEAD" ? null : data.subarray(r[0], r[1] + 1));
            }
            if (req.method === "HEAD") headers["content-length"] = data.length;
            if (obj.chunked) {
                const parts = [];
                for (let i = 0; i < data.length; i += 7000) { const s = data.subarray(i, i + 7000); parts.push(enc.encode(s.length.toString(16) + "\r\n"), s, enc.encode("\r\n")); }
                parts.push(enc.encode("0\r\n\r\n"));
                req.noLength = true;
                return reply(c, req, 200, { ...headers, "transfer-encoding": "chunked" }, concat(parts));
            }
            return reply(c, req, 200, headers, data);
        }
        if (req.method === "PUT") {
            const cond = conditional({ ...req, headers: h["x-amz-copy-source"] ? {} : h }, latest(b, key) && !latest(b, key).marker ? latest(b, key) : null);
            if (cond) return fail(c, req, cond, "PreconditionFailed");
            const headers = {}, meta = {};
            for (const n of STORED) if (h[n] !== undefined) headers[n] = n === "content-encoding" ? h[n].replace(/^aws-chunked,? ?/, "") : h[n];
            if (headers["content-encoding"] === "") delete headers["content-encoding"];
            for (const [k, v] of Object.entries(h)) if (k.startsWith("x-amz-meta-")) meta[k.slice(11)] = v;
            const ssec = h["x-amz-server-side-encryption-customer-key-md5"];
            if (h["x-amz-server-side-encryption-customer-key"] && b64(MD5(unb64(h["x-amz-server-side-encryption-customer-key"]))) !== ssec) return fail(c, req, 400, "InvalidArgument", "SSE-C md5");
            if (h["x-amz-copy-source"]) {
                const src = copySource(req);
                if (!src) return fail(c, req, 404, "NoSuchKey");
                const sc = conditional(req, src, "x-amz-copy-source-");
                if (sc) return fail(c, req, sc, "PreconditionFailed");
                const replace = h["x-amz-metadata-directive"] === "REPLACE";
                const v = put(bn, key, { data: src.data, headers: replace ? headers : src.headers, meta: replace ? meta : src.meta, etag: src.etag, sums: src.sums });
                return xml(c, req, `<CopyObjectResult>${tag("ETag", v.etag)}<LastModified>2026-01-02T03:04:05.000Z</LastModified></CopyObjectResult>`, v.vid ? { "x-amz-version-id": v.vid } : {});
            }
            const s = sums(req, req.body);
            const v = put(bn, key, { data: req.body.slice(), headers, meta, etag: etagOf(req.body), sums: s, ssec });
            const out = { etag: v.etag };
            if (v.vid) out["x-amz-version-id"] = v.vid;
            for (const [k, x] of Object.entries(s)) out["x-amz-checksum-" + k] = x;
            if (headers["x-amz-server-side-encryption"]) out["x-amz-server-side-encryption"] = headers["x-amz-server-side-encryption"];
            return reply(c, req, 200, out);
        }
        if (req.method === "DELETE") {
            if (h["if-match"] !== undefined && (!obj || h["if-match"] !== obj.etag)) return fail(c, req, 412, "PreconditionFailed");
            if (q.versionId) { const vs = b.get(key); if (vs) b.set(key, vs.filter((v) => v.vid !== q.versionId)); }
            else if (bn.startsWith("versioned") && obj) { const m = put(bn, key, { marker: true, data: new Uint8Array(0), headers: {}, meta: {}, sums: {}, etag: "" }); return reply(c, req, 204, { "x-amz-delete-marker": "true", "x-amz-version-id": m.vid }); }
            else b.delete(key);
            return reply(c, req, 204);
        }
        return fail(c, req, 405, "MethodNotAllowed");
    }

    function feed(c, s, bytes) {
        s.parts.push(bytes);
        s.len += bytes.length;
        for (;;) {
            if (!s.head) {
                const all = concat(s.parts);
                s.parts = [all];
                let end = -1;
                for (let i = 0; i + 3 < all.length; i++) if (all[i] === 13 && all[i + 1] === 10 && all[i + 2] === 13 && all[i + 3] === 10) { end = i; break; }
                if (end < 0) return;
                const lines = text(all.subarray(0, end)).split("\r\n");
                const [method, target] = lines[0].split(" ");
                const headers = {};
                for (const l of lines.slice(1)) { const i = l.indexOf(":"); const k = l.slice(0, i).toLowerCase(), v = l.slice(i + 1).trim(); headers[k] = k in headers ? headers[k] + "," + v : v; }
                const qm = target.indexOf("?");
                const rawQuery = qm < 0 ? "" : target.slice(qm + 1);
                const query = {};
                for (const p of rawQuery.split("&")) if (p) { const i = p.indexOf("="); query[decodeURIComponent(i < 0 ? p : p.slice(0, i))] = i < 0 ? "" : decodeURIComponent(p.slice(i + 1)); }
                s.head = { method, target, path: qm < 0 ? target : target.slice(0, qm), rawQuery, query, headers, conn: s.id, lines };
                s.need = +(headers["content-length"] || 0);
                s.parts = [all.subarray(end + 4)];
                s.len = s.parts[0].length;
                st.inFlight++;
                st.maxInFlight = Math.max(st.maxInFlight, st.inFlight);
            }
            if (s.len < s.need) return;
            const all = concat(s.parts);
            const req = s.head;
            req.body = all.slice(0, s.need);
            s.parts = [all.slice(s.need)];
            s.len = s.parts[0].length;
            s.head = null;
            const run = () => { st.inFlight--; try { handle(c, req); } catch (e) { print("fake S3 crashed: " + e + "\n" + e.stack); c.close(); } };
            if (o.delay) setTimeout(run, o.delay); else run();
            if (!s.len) return;
        }
    }

    const srv = new TCPServer({ port: 0, highWaterMark: 1 << 28, ...(o.tls ? { tls: o.tls } : {}) });
    const state = new Map();
    srv.start({
        connect(c) { st.conns++; state.set(c, { parts: [], len: 0, head: null, need: 0, id: st.conns }); },
        data(c, bytes) { if (dead.has(c)) return c.close(); feed(c, state.get(c), bytes.slice()); },
        drain(c) { if (ending.delete(c)) c.end(); },
        close(c) { state.delete(c); ending.delete(c); },
        error() {},
    });
    const url = `${o.tls ? "https://localhost" : "http://127.0.0.1"}:${srv.port}`;
    return { st, url, port: srv.port, close: () => srv.close() };
}
