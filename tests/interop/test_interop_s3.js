// covers: integration dyna:s3.S3Client -- real MinIO S3 API wire interop (multipart, presign+curl, range, conditional ETag, pagination, special keys)
import { S3Client, S3Error } from "dyna:s3";
import { fetch } from "dyna:http";
import { hmac, hmacHex } from "dyna:crypto";
import { sha256Hex } from "dyna:hash";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live MinIO S3 interop";

const ENDPOINT = sys.getEnv("DYNA_INTEROP_S3_ENDPOINT") || "http://127.0.0.1:19000";
const ACCESS_KEY = sys.getEnv("DYNA_INTEROP_S3_KEY") || "dynakey";
const SECRET_KEY = sys.getEnv("DYNA_INTEROP_S3_SECRET") || "dynasecret123";
const BUCKET = sys.getEnv("DYNA_INTEROP_S3_BUCKET") || "dyna-interop";
const REGION = "us-east-1";

async function ensureBucket() {
    const now = new Date();
    const pad = (n) => String(n).padStart(2, "0");
    const dateStamp = `${now.getUTCFullYear()}${pad(now.getUTCMonth() + 1)}${pad(now.getUTCDate())}`;
    const amzDate = `${dateStamp}T${pad(now.getUTCHours())}${pad(now.getUTCMinutes())}${pad(now.getUTCSeconds())}Z`;
    const host = new URL(ENDPOINT).host;
    const payloadHash = sha256Hex("");
    const canonicalHeaders = `host:${host}\nx-amz-content-sha256:${payloadHash}\nx-amz-date:${amzDate}\n`;
    const signedHeaders = "host;x-amz-content-sha256;x-amz-date";
    const canonicalRequest = `PUT\n/${BUCKET}\n\n${canonicalHeaders}\n${signedHeaders}\n${payloadHash}`;
    const scope = `${dateStamp}/${REGION}/s3/aws4_request`;
    const stringToSign = `AWS4-HMAC-SHA256\n${amzDate}\n${scope}\n${SHA256Hex(canonicalRequest)}`;
    const kDate = hmac("sha256", `AWS4${SECRET_KEY}`, dateStamp);
    const kRegion = hmac("sha256", kDate, REGION);
    const kService = hmac("sha256", kRegion, "s3");
    const kSigning = hmac("sha256", kService, "aws4_request");
    const sig = hmacHex("sha256", kSigning, stringToSign);
    const auth = `AWS4-HMAC-SHA256 Credential=${ACCESS_KEY}/${scope}, SignedHeaders=${signedHeaders}, Signature=${sig}`;

    const res = await fetch(`${ENDPOINT}/${BUCKET}`, {
        method: "PUT",
        headers: {
            "x-amz-date": amzDate,
            "x-amz-content-sha256": payloadHash,
            Authorization: auth,
        },
    });
    if (res.status !== 200 && res.status !== 409) {
        throw new Error(`ensureBucket PUT /${BUCKET} failed: HTTP ${res.status} ${await res.text()}`);
    }
}

const t = suite("interop_s3");
let s3 = null;

t.before(async () => {
    if (!LIVE) return;
    await ensureBucket();
    s3 = new S3Client({
        endpoint: ENDPOINT,
        region: REGION,
        pathStyle: true,
        accessKeyId: ACCESS_KEY,
        secretAccessKey: SECRET_KEY,
        timeout: 15000,
    });
});

t.after(() => {
    if (s3 && !s3.closed) s3.close();
});

t.test("putObject, headObject, getObjectBytes, and deleteObject", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const key = `interop/${sys.pid()}_${Math.floor(Math.random() * 1e6)}/hello.txt`;
    const payload = "hello from dyna:s3 against real MinIO!";
    try {
        const put = await s3.putObject(BUCKET, key, payload, {
            contentType: "text/plain",
            metadata: { origin: "dynajs-interop" },
        });
        a.ok(!!put.etag, "putObject returns ETag");

        const head = await s3.headObject(BUCKET, key);
        a.eq(head.contentLength, payload.length);
        a.eq(head.contentType, "text/plain");
        a.eq(head.metadata?.origin, "dynajs-interop");

        const got = await s3.getObjectBytes(BUCKET, key);
        a.eq(new TextDecoder().decode(got.body), payload);

        const ranged = await s3.getObjectBytes(BUCKET, key, { range: "bytes=0-4" });
        a.eq(new TextDecoder().decode(ranged.body), "hello");
    } finally {
        await s3.deleteObject(BUCKET, key).catch(() => {});
    }
});

t.test("listObjectsV2, copyObject, and presigned GET URL", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const prefix = `interop/list_${sys.pid()}_${Math.floor(Math.random() * 1e6)}/`;
    const k1 = `${prefix}a.txt`;
    const k2 = `${prefix}b.txt`;
    try {
        await s3.putObject(BUCKET, k1, "alpha-body", { contentType: "text/plain" });
        await s3.copyObject(BUCKET, k2, { bucket: BUCKET, key: k1 });

        const page = await s3.listObjectsV2(BUCKET, { prefix });
        const keys = page.contents.map((o) => o.key).sort();
        a.eq(keys.length, 2);
        a.eq(keys[0], k1);
        a.eq(keys[1], k2);

        const url = await s3.presign("GET", BUCKET, k2, { expiresIn: 120 });
        const res = await fetch(url);
        a.eq(res.status, 200);
        a.eq(await res.text(), "alpha-body");
    } finally {
        await s3.deleteObjects(BUCKET, [k1, k2]).catch(() => {});
    }
});

t.test("multipart upload (>5 MiB part 1 + part 2) SHA-256 verify and separate multipart abort", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const runId = `${sys.pid()}_${Math.floor(Math.random() * 1e6)}`;
    const keyComplete = `interop/mpu_${runId}/complete.bin`;
    const keyAbort = `interop/mpu_${runId}/aborted.bin`;

    const p1Len = 5 * 1024 * 1024 + 1024; // >5 MiB minimum S3 part size
    const p2Len = 64 * 1024;
    const part1 = new Uint8Array(p1Len);
    const part2 = new Uint8Array(p2Len);
    for (let i = 0; i < p1Len; i++) part1[i] = (i * 17 + 3) & 0xff;
    for (let i = 0; i < p2Len; i++) part2[i] = (i * 29 + 11) & 0xff;

    const combined = new Uint8Array(p1Len + p2Len);
    combined.set(part1, 0);
    combined.set(part2, p1Len);
    const expectedSha = sha256Hex(combined);

    let abortUploadId = null;
    try {
        // 1. Complete multipart upload
        const created = await s3.createMultipartUpload(BUCKET, keyComplete, {
            contentType: "application/octet-stream",
            metadata: { kind: "multipart" },
        });
        a.ok(!!created.uploadId, "createMultipartUpload returns uploadId");

        const up1 = await s3.uploadPart(BUCKET, keyComplete, created.uploadId, 1, part1);
        const up2 = await s3.uploadPart(BUCKET, keyComplete, created.uploadId, 2, part2);
        a.ok(!!up1.etag && !!up2.etag, "uploadPart returns ETags");

        const listed = await s3.listParts(BUCKET, keyComplete, created.uploadId);
        a.eq(listed.parts.length, 2, "listParts sees both uploaded parts");

        const done = await s3.completeMultipartUpload(BUCKET, keyComplete, created.uploadId, [up1, up2]);
        a.ok(!!done.etag, "completeMultipartUpload returns composite ETag");

        const got = await s3.getObjectBytes(BUCKET, keyComplete);
        a.eq(got.body.length, combined.length, "downloaded multipart object size matches");
        a.eq(sha256Hex(got.body), expectedSha, "downloaded multipart object SHA-256 matches");
        a.eq(got.metadata?.kind, "multipart", "multipart custom metadata preserved");

        // 2. Abort multipart upload and verify cleanup
        const ab = await s3.createMultipartUpload(BUCKET, keyAbort);
        abortUploadId = ab.uploadId;
        await s3.uploadPart(BUCKET, keyAbort, abortUploadId, 1, new Uint8Array(1024));
        const active = await s3.listMultipartUploads(BUCKET, { prefix: `interop/mpu_${runId}/` });
        a.ok(active.uploads.some((u) => u.uploadId === abortUploadId), "in-progress upload visible before abort");

        await s3.abortMultipartUpload(BUCKET, keyAbort, abortUploadId);
        const afterAbort = await s3.listMultipartUploads(BUCKET, { prefix: `interop/mpu_${runId}/` });
        a.ok(!afterAbort.uploads.some((u) => u.uploadId === abortUploadId), "aborted upload cleaned up from listMultipartUploads");

        let listErr = null;
        try {
            await s3.listParts(BUCKET, keyAbort, abortUploadId);
        } catch (e) {
            listErr = e;
        }
        a.ok(listErr instanceof S3Error, "listParts after abort rejects with S3Error");
        abortUploadId = null;
    } finally {
        if (abortUploadId) await s3.abortMultipartUpload(BUCKET, keyAbort, abortUploadId).catch(() => {});
        await s3.deleteObject(BUCKET, keyComplete).catch(() => {});
    }
});

t.test("presigned SigV4 PUT and GET URLs executed directly by real curl", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!sys.which("curl")) a.skip("curl not found in PATH");

    const key = `interop/presign_${sys.pid()}_${Math.floor(Math.random() * 1e6)}/curl-sigv4.txt`;
    const body = "signed-with-dyna-sigv4-fetched-by-real-curl";
    try {
        const putUrl = await s3.presign("PUT", BUCKET, key, {
            expiresIn: 120,
            contentType: "text/plain",
        });
        const putRes = sys.exec("curl", [
            "-sS", "-w", "\n%{http_code}",
            "-X", "PUT",
            "-H", "Content-Type: text/plain",
            "--data-binary", body,
            putUrl,
        ], { timeoutMs: 10000 });
        a.eq(putRes.code, 0, `curl presigned PUT failed: ${putRes.stderr}`);
        const putStatus = putRes.stdout.trim().split("\n").pop();
        a.eq(putStatus, "200", `presigned PUT HTTP status (out=${putRes.stdout})`);

        const getUrl = await s3.presign("GET", BUCKET, key, { expiresIn: 120 });
        const getRes = sys.exec("curl", ["-sS", "-w", "\n%{http_code}", getUrl], { timeoutMs: 10000 });
        a.eq(getRes.code, 0, `curl presigned GET failed: ${getRes.stderr}`);
        const lines = getRes.stdout.split("\n");
        const getStatus = lines.pop();
        a.eq(getStatus, "200", "presigned GET HTTP status 200");
        a.eq(lines.join("\n"), body, "presigned GET body matches PUT payload");
    } finally {
        await s3.deleteObject(BUCKET, key).catch(() => {});
    }
});

t.test("range read (100-199), conditional ETag (304/412), pagination (maxKeys=2/5), special-char keys, metadata, copy, batch delete", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const prefix = `interop/deep_${sys.pid()}_${Math.floor(Math.random() * 1e6)}/`;
    const specialKey = `${prefix}dir/a b+c%20rocket.txt`;
    const copyKey = `${prefix}dir/copied.txt`;
    const pageKeys = [0, 1, 2, 3, 4].map((i) => `${prefix}page/item-${i}.txt`);
    const allKeys = [specialKey, copyKey, ...pageKeys];

    // 300-byte deterministic payload for range bytes=100-199
    let payload = "";
    for (let i = 0; i < 300; i++) payload += String.fromCharCode(65 + (i % 26));

    try {
        // 1. Special-char key + custom metadata
        const put = await s3.putObject(BUCKET, specialKey, payload, {
            contentType: "text/plain",
            metadata: { env: "interop", tag: "special-key" },
        });
        const etag = put.etag;
        a.ok(!!etag, "special-char key putObject returns ETag");

        const head = await s3.headObject(BUCKET, specialKey);
        a.eq(head.contentLength, 300);
        a.eq(head.metadata?.env, "interop");
        a.eq(head.metadata?.tag, "special-key");

        // 2. Range read bytes=100-199 (100 bytes inclusive)
        const ranged = await s3.getObjectBytes(BUCKET, specialKey, { range: "bytes=100-199" });
        a.eq(ranged.body.length, 100);
        a.eq(new TextDecoder().decode(ranged.body), payload.slice(100, 200));

        // 3. Conditional ETag: If-None-Match matching -> 304, If-Match mismatch -> 412, If-Match matching -> 200
        let err304 = null;
        try {
            await s3.getObjectBytes(BUCKET, specialKey, { ifNoneMatch: etag });
        } catch (e) {
            err304 = e;
        }
        a.ok(err304 instanceof S3Error && err304.status === 304, `If-None-Match must reject 304 (got ${err304?.status}/${err304?.code})`);

        let err412 = null;
        try {
            await s3.getObjectBytes(BUCKET, specialKey, { ifMatch: '"00000000000000000000000000000000"' });
        } catch (e) {
            err412 = e;
        }
        a.ok(err412 instanceof S3Error && err412.status === 412, `If-Match mismatch must reject 412 (got ${err412?.status}/${err412?.code})`);

        const okMatch = await s3.getObjectBytes(BUCKET, specialKey, { ifMatch: etag });
        a.eq(okMatch.body.length, 300, "If-Match with real ETag succeeds");

        // 4. copyObject from special-char key with metadata REPLACE
        await s3.copyObject(BUCKET, copyKey, { bucket: BUCKET, key: specialKey }, {
            metadataDirective: "REPLACE",
            contentType: "text/plain",
            metadata: { copied: "true" },
        });
        const copyHead = await s3.headObject(BUCKET, copyKey);
        a.eq(copyHead.contentLength, 300);
        a.eq(copyHead.metadata?.copied, "true");

        // 5. List pagination: 5 objects with maxKeys: 2 -> 3 pages (2 + 2 + 1)
        for (let i = 0; i < pageKeys.length; i++) {
            await s3.putObject(BUCKET, pageKeys[i], `item-${i}`, { contentType: "text/plain" });
        }
        const collected = [];
        let pages = 0;
        for await (const pg of s3.paginateObjects(BUCKET, { prefix: `${prefix}page/`, maxKeys: 2 })) {
            pages++;
            a.ok(pg.contents.length <= 2, `page ${pages} respects maxKeys=2`);
            for (const o of pg.contents) collected.push(o.key);
        }
        a.eq(pages, 3, "5 objects with maxKeys=2 yields 3 pages");
        a.eq(collected.sort().join(","), pageKeys.slice().sort().join(","), "paginated keys match all 5 objects");

        // 6. Batch delete (deleteObjects)
        const delRes = await s3.deleteObjects(BUCKET, allKeys);
        a.eq(delRes.errors.length, 0, "batch deleteObjects has zero errors");
        a.eq(delRes.deleted.length, allKeys.length, "batch deleteObjects deleted all keys");

        const afterDel = await s3.listObjectsV2(BUCKET, { prefix });
        a.eq(afterDel.contents.length, 0, "bucket prefix empty after batch delete");
    } finally {
        await s3.deleteObjects(BUCKET, allKeys).catch(() => {});
    }
});

await t.run();
