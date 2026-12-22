// covers: contract dyna:s3.* -- function-level spec for S3Client, S3Pager, S3Error, SigV4, multipart, presign
import { describeModule, verify } from "dyna:test";
import { S3Client, S3Error, S3Pager } from "dyna:s3";
import { makeTempDir, removeAll, writeFile } from "dyna:file";
import { fakeS3, AK, SK, enc, text, concat, checksum, verifyAuth, requestOfUrl } from "./s3_fake.js";

const m = describeModule("dyna:s3");

let tmpRoot = "";
let srv = null;

function makeClient(opts = {}) {
    return new S3Client({
        endpoint: srv.url,
        accessKeyId: AK,
        secretAccessKey: SK,
        region: "us-east-1",
        ...opts,
    });
}

async function readStream(rs) {
    const parts = [];
    for await (const ch of rs) {
        parts.push(ch.slice());
    }
    return concat(parts);
}

function makeStream(chunks) {
    let i = 0;
    return new ReadableStream({
        pull(ctrl) {
            if (i < chunks.length) {
                ctrl.enqueue(chunks[i++]);
            } else {
                ctrl.close();
            }
        },
    });
}

function makePattern(n, seed = 11) {
    const u = new Uint8Array(n);
    let x = seed >>> 0 || 1;
    for (let i = 0; i < n; i++) {
        x = (x * 1103515245 + 12345) >>> 0;
        u[i] = x >>> 16;
    }
    return u;
}

m.beforeAll(() => {
    tmpRoot = String(makeTempDir("dyna_s3_spec_"));
    srv = fakeS3();
});

m.afterAll(() => {
    if (srv) {
        srv.close();
        srv = null;
    }
    if (tmpRoot) {
        try {
            removeAll(tmpRoot);
        } catch {}
    }
});

// ============================================================================
// S3Error
// ============================================================================

m.cls("S3Error", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs S3Error with code and message and extends Error", (a) => {
            const e1 = new S3Error("NoSuchKey", "key missing");
            a.expect(e1).toBeInstanceOf(Error);
            a.expect(e1).toBeInstanceOf(S3Error);
            a.expect(e1.code).toBe("NoSuchKey");
            a.expect(e1.message).toBe("key missing");
            a.expect(e1.name).toBe("S3Error");
            a.expect(e1.status).toBe(0);

            const e2 = new S3Error();
            a.expect(e2).toBeInstanceOf(S3Error);
            a.expect(e2.code).toBe("UnknownError");
            a.expect(e2.status).toBe(0);
        });
    });
});

// ============================================================================
// S3Client
// ============================================================================

m.cls("S3Client", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts full option bag, dyna meta options, anonymous mode, and rejects invalid options", (a) => {
            const c1 = new S3Client({
                region: "auto",
                endpoint: srv.url,
                pathStyle: true,
                accessKeyId: AK,
                secretAccessKey: SK,
                sessionToken: "tok-1",
                maxAttempts: 2,
                timeout: 5000,
                dyna: {
                    checksum: "CRC32C",
                    verifyChecksum: true,
                    payloadSigning: "unsigned",
                    partSize: 5 * 1024 * 1024,
                    concurrency: 2,
                },
            });
            try {
                a.expect(c1).toBeInstanceOf(S3Client);
                a.expect(c1.closed).toBe(false);
            } finally {
                c1.close();
            }

            const cAnon = new S3Client({
                endpoint: srv.url,
                credentials: "anonymous",
                dyna: { checksum: false },
            });
            try {
                a.expect(cAnon.closed).toBe(false);
            } finally {
                cAnon.close();
            }

            verify.rejectsAll(a, (bad) => new S3Client(bad), [
                42,
                "str",
                { unknownOpt: 1 },
                { endpoint: "ftp://bad" },
                { endpoint: "http://127.0.0.1:9000/with-path" },
                { region: "BAD REGION!" },
                { accessKeyId: AK, secretAccessKey: SK, credentials: "anonymous" },
                { credentials: "bogus" },
                { dyna: { bogus: 1 } },
                { dyna: { checksum: "MD5" } },
                { dyna: { payloadSigning: "maybe" } },
            ], TypeError);

            verify.rejectsAll(a, (bad) => new S3Client(bad), [
                { maxAttempts: 0 },
                { maxAttempts: 21 },
                { timeout: -1 },
                { dyna: { partSize: 1024 } },
                { dyna: { concurrency: 0 } },
                { dyna: { concurrency: 65 } },
            ], RangeError);

            verify.hostileArgs(a, (x) => new S3Client(x));
        });
    });

    c.fn("putObject", (t) => {
        t.it("puts string, Uint8Array, and ReadableStream bodies with checksums, metadata, and SSE-C", async (a) => {
            const c = makeClient();
            try {
                const r1 = await c.putObject("b-put", "k-str", "hello s3", {
                    contentType: "text/plain",
                    cacheControl: "max-age=60",
                    contentDisposition: "inline",
                    contentLanguage: "en-US",
                    storageClass: "STANDARD_IA",
                    tagging: "env=test&team=core",
                    metadata: { Owner: "alice" },
                    serverSideEncryption: "AES256",
                    expectedBucketOwner: "123456789012",
                    requestPayer: "requester",
                });
                a.expect(typeof r1.etag).toBe("string");
                a.expect(r1.checksumCRC32).toBe(checksum("crc32", enc.encode("hello s3")));

                // All supported checksum algorithms
                for (const [alg, field, fk] of [
                    ["CRC32C", "checksumCRC32C", "crc32c"],
                    ["CRC64NVME", "checksumCRC64NVME", "crc64nvme"],
                    ["SHA1", "checksumSHA1", "sha1"],
                    ["SHA256", "checksumSHA256", "sha256"],
                ]) {
                    const data = enc.encode("alg-" + alg);
                    const res = await c.putObject("b-put", "k-" + alg, data, { checksum: alg });
                    a.expect(res[field]).toBe(checksum(fk, data));
                }

                // ReadableStream body with contentLength (aws-chunked + trailer checksum)
                const chunks = [enc.encode("chunk-one-"), enc.encode("chunk-two")];
                const totalLen = chunks[0].byteLength + chunks[1].byteLength;
                const rStream = await c.putObject("b-put", "k-stream", makeStream(chunks), {
                    contentLength: totalLen,
                    checksum: "CRC32",
                });
                a.expect(rStream.checksumCRC32).toBe(checksum("crc32", enc.encode("chunk-one-chunk-two")));

                // SSE-C round-trip
                const sseKey = makePattern(32, 77);
                await c.putObject("b-put", "k-ssec", "secret-body", { sseCustomerKey: sseKey });
                const gotSsec = await c.getObjectBytes("b-put", "k-ssec", { sseCustomerKey: sseKey });
                a.expect(text(gotSsec.body)).toBe("secret-body");

                // body and SSE-C key are string | BufferSource: non-shared views and buffers work, shared or detached ones are TypeError
                {
                    const bodyOf = async (k, v) => { await c.putObject("b-put", k, v); return Array.from((await c.getObjectBytes("b-put", k)).body); };
                    a.expect(await bodyOf("k-u8", new Uint8Array([1, 2, 3]))).toEqual([1, 2, 3]);
                    a.expect(await bodyOf("k-wide", new Int16Array([0x0201]))).toEqual([1, 2]);
                    a.expect(await bodyOf("k-dv", new DataView(new Uint8Array([9, 8, 7, 6]).buffer, 1, 2))).toEqual([8, 7]);
                    a.expect(await bodyOf("k-ab", new Uint8Array([5, 6]).buffer)).toEqual([5, 6]);
                    a.expect(await bodyOf("k-empty", new ArrayBuffer(0))).toEqual([]);
                    const refused = (v) => { try { c.putObject("b-put", "k-bad-body", v).catch(() => {}); return false; } catch (e) { return e instanceof TypeError; } };
                    a.expect(refused(new SharedArrayBuffer(4))).toBe(true);
                    a.expect(refused(new Uint8Array(new SharedArrayBuffer(4)))).toBe(true);
                    const detBody = new ArrayBuffer(4);
                    detBody.transfer();
                    a.expect(refused(detBody)).toBe(true);
                    const keyRefused = (k) => { try { c.putObject("b-put", "k-bad-key", "x", { sseCustomerKey: k }).catch(() => {}); return false; } catch (e) { return e instanceof TypeError; } };
                    a.expect(keyRefused(new Uint8Array(new SharedArrayBuffer(32)))).toBe(true);
                    a.expect(keyRefused(5)).toBe(true);
                    const dvKey = new DataView(makePattern(32, 77).buffer);
                    await c.putObject("b-put", "k-ssec-dv", "dv-secret", { sseCustomerKey: dvKey });
                    a.expect(text((await c.getObjectBytes("b-put", "k-ssec-dv", { sseCustomerKey: sseKey })).body)).toBe("dv-secret");
                }

                // Conditional ifNoneMatch: "*" refuses overwrite (412)
                await a.rejects(
                    () => c.putObject("b-put", "k-str", "overwrite", { ifNoneMatch: "*" }),
                    S3Error,
                );

                // Strict option validation
                a.expect(() => c.putObject("b-put", "k-bad", "x", { bogusOpt: 1 })).toThrow(TypeError);
                a.expect(() => c.putObject("b-put", "k-bad", makeStream([enc.encode("x")]))).toThrow(TypeError);
            } finally {
                c.close();
            }
        });
    });

    c.fn("getObject", (t) => {
        t.it("streams object body, range reads, response overrides, and conditional headers", async (a) => {
            const c = makeClient();
            try {
                const putRes = await c.putObject("b-get", "doc.txt", "0123456789", {
                    contentType: "text/plain",
                    metadata: { tag: "v1" },
                });
                const g = await c.getObject("b-get", "doc.txt", {
                    ifMatch: putRes.etag,
                    responseContentType: "application/octet-stream",
                    responseContentDisposition: "attachment",
                });
                a.expect(g.body).toBeInstanceOf(ReadableStream);
                a.expect(text(await readStream(g.body))).toBe("0123456789");
                a.expect(g.contentLength).toBe(10);
                a.expect(g.metadata.tag).toBe("v1");

                // Range read
                const rg = await c.getObject("b-get", "doc.txt", { range: "bytes=2-5" });
                a.expect(text(await readStream(rg.body))).toBe("2345");
                a.expect(rg.contentRange).toMatch(/^bytes 2-5\/10$/);

                // Conditional 304 NotModified
                await a.rejects(
                    () => c.getObject("b-get", "doc.txt", { ifNoneMatch: putRes.etag }),
                    S3Error,
                );
            } finally {
                c.close();
            }
        });
    });

    c.fn("getObjectBytes", (t) => {
        t.it("returns Uint8Array body, enforces maxBytes, and reports S3Error on missing key", async (a) => {
            const c = makeClient();
            try {
                await c.putObject("b-bytes", "item", "abcdefghij");
                const gb = await c.getObjectBytes("b-bytes", "item");
                a.expect(gb.body).toBeInstanceOf(Uint8Array);
                a.expect(text(gb.body)).toBe("abcdefghij");
                a.expect(gb.contentLength).toBe(10);

                // maxBytes limit triggers ResponseTooLarge
                let tooBig = null;
                try {
                    await c.getObjectBytes("b-bytes", "item", { maxBytes: 4 });
                } catch (e) {
                    tooBig = e;
                }
                a.expect(tooBig).toBeInstanceOf(S3Error);
                a.expect(tooBig.code).toBe("ResponseTooLarge");

                // Missing key rejects with S3Error NoSuchKey
                let notFound = null;
                try {
                    await c.getObjectBytes("b-bytes", "missing");
                } catch (e) {
                    notFound = e;
                }
                a.expect(notFound).toBeInstanceOf(S3Error);
                a.expect(notFound.code).toBe("NoSuchKey");
                a.expect(notFound.status).toBe(404);
            } finally {
                c.close();
            }
        });
    });

    c.fn("headObject", (t) => {
        t.it("returns S3Head metadata without body and rejects 404 with NotFound", async (a) => {
            const c = makeClient();
            try {
                await c.putObject("b-head", "meta.txt", "hello", {
                    contentType: "text/plain",
                    metadata: { env: "spec" },
                });
                const h = await c.headObject("b-head", "meta.txt");
                a.expect(h.contentLength).toBe(5);
                a.expect(h.contentType).toBe("text/plain");
                a.expect(h.metadata.env).toBe("spec");
                a.expect(h.lastModified).toBeInstanceOf(Date);
                a.expect(h.body).toBeUndefined();

                let err = null;
                try {
                    await c.headObject("b-head", "nope");
                } catch (e) {
                    err = e;
                }
                a.expect(err).toBeInstanceOf(S3Error);
                a.expect(err.code).toBe("NotFound");
                a.expect(err.status).toBe(404);
            } finally {
                c.close();
            }
        });
    });

    c.fn("putFile", (t) => {
        t.it("uploads a local file and round-trips byte-for-byte", async (a) => {
            const c = makeClient();
            const fpath = tmpRoot + "/put_file.bin";
            const data = makePattern(65537, 23);
            writeFile(fpath, data);
            try {
                const res = await c.putFile("b-file", "f1.bin", fpath, { contentType: "application/octet-stream" });
                a.expect(typeof res.etag).toBe("string");
                const got = await c.getObjectBytes("b-file", "f1.bin");
                a.expect(got.body).toEqual(data);
            } finally {
                c.close();
            }
        });
    });

    c.fn("upload", (t) => {
        t.it("handles single-part and parallel multipart uploads", async (a) => {
            const c = makeClient({ dyna: { partSize: 5 * 1024 * 1024, concurrency: 2 } });
            try {
                // Small payload uses single PutObject
                const small = await c.upload("b-up", "small.txt", "tiny-upload");
                a.expect(typeof small.etag).toBe("string");
                a.expect(text((await c.getObjectBytes("b-up", "small.txt")).body)).toBe("tiny-upload");

                // Large payload (> 5 MiB) uses parallel multipart upload
                const big = makePattern(5 * 1024 * 1024 + 123, 31);
                const multi = await c.upload("b-up", "big.bin", big, {
                    partSize: 5 * 1024 * 1024,
                    concurrency: 2,
                });
                a.expect(typeof multi.etag).toBe("string");
                const gotBig = await c.getObjectBytes("b-up", "big.bin");
                a.expect(gotBig.body.byteLength).toBe(big.byteLength);
                a.expect(gotBig.body[0]).toBe(big[0]);
                a.expect(gotBig.body[big.byteLength - 1]).toBe(big[big.byteLength - 1]);
            } finally {
                c.close();
            }
        });
    });

    c.fn("uploadFile", (t) => {
        t.it("uploads a local file through uploadFile()", async (a) => {
            const c = makeClient();
            const fpath = tmpRoot + "/upload_file.txt";
            writeFile(fpath, "file-via-uploadFile");
            try {
                const res = await c.uploadFile("b-upf", "uf.txt", fpath, { contentType: "text/plain" });
                a.expect(typeof res.etag).toBe("string");
                a.expect(text((await c.getObjectBytes("b-upf", "uf.txt")).body)).toBe("file-via-uploadFile");
            } finally {
                c.close();
            }
        });
    });

    c.fn("deleteObject", (t) => {
        t.it("deletes unversioned objects and creates delete markers on versioned buckets", async (a) => {
            const c = makeClient();
            try {
                const p = await c.putObject("b-del", "d1", "gone");
                await c.deleteObject("b-del", "d1", { ifMatch: p.etag });
                await a.rejects(() => c.headObject("b-del", "d1"), S3Error);

                // Versioned bucket produces deleteMarker + versionId
                const vp = await c.putObject("versioned-del", "v1", "ver1");
                a.expect(typeof vp.versionId).toBe("string");
                const dm = await c.deleteObject("versioned-del", "v1");
                a.expect(dm.deleteMarker).toBe(true);
                a.expect(typeof dm.versionId).toBe("string");
            } finally {
                c.close();
            }
        });
    });

    c.fn("deleteObjects", (t) => {
        t.it("batch deletes keys (string and object forms) and supports quiet mode", async (a) => {
            const c = makeClient();
            try {
                await c.putObject("b-delm", "a", "1");
                await c.putObject("b-delm", "b", "2");
                await c.putObject("b-delm", "c", "3");
                const res = await c.deleteObjects("b-delm", ["a", { key: "b" }]);
                a.expect(res.deleted.length).toBe(2);
                a.expect(res.errors.length).toBe(0);

                const quietRes = await c.deleteObjects("b-delm", ["c"], { quiet: true });
                a.expect(quietRes.errors.length).toBe(0);
                a.expect(quietRes.deleted.length).toBe(0);
                await a.rejects(() => c.headObject("b-delm", "c"), S3Error);
            } finally {
                c.close();
            }
        });
    });

    c.fn("copyObject", (t) => {
        t.it("copies objects with COPY and REPLACE metadataDirective", async (a) => {
            const c = makeClient();
            try {
                const src = await c.putObject("b-copy", "src.txt", "copy-me", {
                    contentType: "text/plain",
                    metadata: { origin: "one" },
                });
                const cp1 = await c.copyObject(
                    "b-copy",
                    "dst1.txt",
                    { bucket: "b-copy", key: "src.txt" },
                    { metadataDirective: "COPY", copySourceIfMatch: src.etag },
                );
                a.expect(typeof cp1.etag).toBe("string");
                const h1 = await c.headObject("b-copy", "dst1.txt");
                a.expect(h1.metadata.origin).toBe("one");

                await c.copyObject(
                    "b-copy",
                    "dst2.txt",
                    { bucket: "b-copy", key: "src.txt" },
                    { metadataDirective: "REPLACE", metadata: { origin: "two" } },
                );
                const h2 = await c.headObject("b-copy", "dst2.txt");
                a.expect(h2.metadata.origin).toBe("two");
            } finally {
                c.close();
            }
        });
    });

    c.fn("createMultipartUpload", (t) => {
        t.it("creates a multipart upload and returns uploadId", async (a) => {
            const c = makeClient();
            try {
                const mp = await c.createMultipartUpload("b-mp", "mp1.bin", { contentType: "application/octet-stream" });
                a.expect(typeof mp.uploadId).toBe("string");
                a.expect(mp.bucket).toBe("b-mp");
                a.expect(mp.key).toBe("mp1.bin");
                await c.abortMultipartUpload("b-mp", "mp1.bin", mp.uploadId);
            } finally {
                c.close();
            }
        });
    });

    c.fn("uploadPart", (t) => {
        t.it("uploads parts and returns partNumber and etag", async (a) => {
            const c = makeClient();
            try {
                const mp = await c.createMultipartUpload("b-mp", "mp2.bin");
                const p1 = await c.uploadPart("b-mp", "mp2.bin", mp.uploadId, 1, "part-one");
                a.expect(p1.partNumber).toBe(1);
                a.expect(typeof p1.etag).toBe("string");
                await c.abortMultipartUpload("b-mp", "mp2.bin", mp.uploadId);
            } finally {
                c.close();
            }
        });
    });

    c.fn("uploadPartCopy", (t) => {
        t.it("copies a source byte range into a multipart upload part", async (a) => {
            const c = makeClient();
            try {
                await c.putObject("b-mp", "source.bin", "0123456789");
                const mp = await c.createMultipartUpload("b-mp", "copied.bin", { checksum: false });
                const p1 = await c.uploadPartCopy(
                    "b-mp",
                    "copied.bin",
                    mp.uploadId,
                    1,
                    { bucket: "b-mp", key: "source.bin" },
                    { range: "bytes=2-6" },
                );
                a.expect(typeof p1.etag).toBe("string");
                await c.completeMultipartUpload("b-mp", "copied.bin", mp.uploadId, [{ ...p1, partNumber: 1 }]);
                a.expect(text((await c.getObjectBytes("b-mp", "copied.bin")).body)).toBe("23456");
            } finally {
                c.close();
            }
        });
    });

    c.fn("completeMultipartUpload", (t) => {
        t.it("completes a multipart upload in ascending partNumber order", async (a) => {
            const c = makeClient();
            try {
                const mp = await c.createMultipartUpload("b-mp", "joined.bin");
                const part1Data = makePattern(5 * 1024 * 1024, 5);
                const part2Data = enc.encode("tail-part");
                const p1 = await c.uploadPart("b-mp", "joined.bin", mp.uploadId, 1, part1Data);
                const p2 = await c.uploadPart("b-mp", "joined.bin", mp.uploadId, 2, part2Data);
                const done = await c.completeMultipartUpload("b-mp", "joined.bin", mp.uploadId, [p1, p2]);
                a.expect(typeof done.etag).toBe("string");
                const joined = (await c.getObjectBytes("b-mp", "joined.bin")).body;
                a.expect(joined.byteLength).toBe(part1Data.byteLength + part2Data.byteLength);
                a.expect(text(joined.subarray(part1Data.byteLength))).toBe("tail-part");
            } finally {
                c.close();
            }
        });
    });

    c.fn("abortMultipartUpload", (t) => {
        t.it("aborts an in-progress multipart upload", async (a) => {
            const c = makeClient();
            try {
                const mp = await c.createMultipartUpload("b-mp", "aborted.bin");
                await c.uploadPart("b-mp", "aborted.bin", mp.uploadId, 1, "temp");
                await c.abortMultipartUpload("b-mp", "aborted.bin", mp.uploadId);
                await a.rejects(() => c.listParts("b-mp", "aborted.bin", mp.uploadId), S3Error);
            } finally {
                c.close();
            }
        });
    });

    c.fn("listObjectsV2", (t) => {
        t.it("lists objects with prefix, delimiter, maxKeys, and continuationToken", async (a) => {
            const c = makeClient();
            try {
                for (const k of ["p/a", "p/b", "p/c", "p/sub/x", "q/y"]) {
                    await c.putObject("b-list", k, k);
                }
                const page1 = await c.listObjectsV2("b-list", { prefix: "p/", delimiter: "/", maxKeys: 2 });
                a.expect(page1.bucket).toBe("b-list");
                a.expect(page1.isTruncated).toBe(true);
                a.expect(typeof page1.nextContinuationToken).toBe("string");
                a.expect(page1.contents.length).toBe(2);

                const page2 = await c.listObjectsV2("b-list", {
                    prefix: "p/",
                    delimiter: "/",
                    maxKeys: 2,
                    continuationToken: page1.nextContinuationToken,
                });
                a.expect(page2.isTruncated).toBe(false);
                const allKeys = [...page1.contents, ...page2.contents].map((o) => o.key);
                a.expect(allKeys).toEqual(["p/a", "p/b", "p/c"]);
                const allPrefixes = [...page1.commonPrefixes, ...page2.commonPrefixes];
                a.expect(allPrefixes).toContain("p/sub/");
            } finally {
                c.close();
            }
        });
    });

    c.fn("listObjectVersions", (t) => {
        t.it("lists object versions and deleteMarkers on a versioned bucket", async (a) => {
            const c = makeClient();
            try {
                await c.putObject("versioned-list", "k1", "v1");
                await c.putObject("versioned-list", "k1", "v2");
                await c.deleteObject("versioned-list", "k1");
                const page = await c.listObjectVersions("versioned-list", { prefix: "k1" });
                a.expect(page.bucket).toBe("versioned-list");
                a.expect(page.versions.length).toBe(2);
                a.expect(page.deleteMarkers.length).toBe(1);
            } finally {
                c.close();
            }
        });
    });

    c.fn("listParts", (t) => {
        t.it("lists uploaded parts with maxParts and partNumberMarker", async (a) => {
            const c = makeClient();
            try {
                const mp = await c.createMultipartUpload("b-lp", "f.bin");
                try {
                    await c.uploadPart("b-lp", "f.bin", mp.uploadId, 1, "aaa");
                    await c.uploadPart("b-lp", "f.bin", mp.uploadId, 2, "bbb");
                    await c.uploadPart("b-lp", "f.bin", mp.uploadId, 3, "ccc");
                    const p1 = await c.listParts("b-lp", "f.bin", mp.uploadId, { maxParts: 2 });
                    a.expect(p1.parts.length).toBe(2);
                    a.expect(p1.isTruncated).toBe(true);
                    const p2 = await c.listParts("b-lp", "f.bin", mp.uploadId, {
                        maxParts: 2,
                        partNumberMarker: p1.nextPartNumberMarker,
                    });
                    a.expect(p2.parts.length).toBe(1);
                    a.expect(p2.isTruncated).toBe(false);
                } finally {
                    await c.abortMultipartUpload("b-lp", "f.bin", mp.uploadId);
                }
            } finally {
                c.close();
            }
        });
    });

    c.fn("listMultipartUploads", (t) => {
        t.it("lists active multipart uploads with prefix and maxUploads", async (a) => {
            const c = makeClient();
            try {
                const u1 = await c.createMultipartUpload("b-lu", "dir/a");
                const u2 = await c.createMultipartUpload("b-lu", "dir/b");
                try {
                    const page = await c.listMultipartUploads("b-lu", { prefix: "dir/", maxUploads: 10 });
                    a.expect(page.bucket).toBe("b-lu");
                    a.expect(page.uploads.map((u) => u.key)).toContain("dir/a");
                    a.expect(page.uploads.map((u) => u.key)).toContain("dir/b");
                } finally {
                    await c.abortMultipartUpload("b-lu", "dir/a", u1.uploadId);
                    await c.abortMultipartUpload("b-lu", "dir/b", u2.uploadId);
                }
            } finally {
                c.close();
            }
        });
    });

    c.fn("paginateObjects", (t) => {
        t.it("iterates object pages via S3Pager async iterator and supports close/dispose", async (a) => {
            const c = makeClient();
            try {
                for (const k of ["k1", "k2", "k3"]) {
                    await c.putObject("b-pg", k, k);
                }
                const keys = [];
                const pager = c.paginateObjects("b-pg", { maxKeys: 2 });
                try {
                    verify.prototypeIntegrity(a, () => {
                        void pager.closed;
                    });
                    for await (const page of pager) {
                        for (const o of page.contents) keys.push(o.key);
                    }
                } finally {
                    pager.close();
                }
                a.expect(keys).toEqual(["k1", "k2", "k3"]);
                a.expect(pager.closed).toBe(true);

                // Early return() and Symbol.dispose
                const p2 = c.paginateObjects("b-pg", { maxKeys: 1 });
                const first = await p2.next();
                a.expect(first.done).toBe(false);
                const ret = await p2.return();
                a.expect(ret.done).toBe(true);
                p2[Symbol.dispose]();
                a.expect(p2.closed).toBe(true);
            } finally {
                c.close();
            }
        });
    });

    c.fn("paginateVersions", (t) => {
        t.it("iterates version pages via S3Pager", async (a) => {
            const c = makeClient();
            try {
                await c.putObject("versioned-pg", "a", "1");
                await c.putObject("versioned-pg", "a", "2");
                let count = 0;
                const pager = c.paginateVersions("versioned-pg", { maxKeys: 1 });
                try {
                    for await (const page of pager) {
                        count += page.versions.length;
                    }
                } finally {
                    pager.dispose();
                }
                a.expect(count).toBe(2);
            } finally {
                c.close();
            }
        });
    });

    c.fn("paginateParts", (t) => {
        t.it("iterates part pages via S3Pager", async (a) => {
            const c = makeClient();
            try {
                const mp = await c.createMultipartUpload("b-pgp", "obj");
                try {
                    await c.uploadPart("b-pgp", "obj", mp.uploadId, 1, "111");
                    await c.uploadPart("b-pgp", "obj", mp.uploadId, 2, "222");
                    const nums = [];
                    const pager = c.paginateParts("b-pgp", "obj", mp.uploadId, { maxParts: 1 });
                    try {
                        for await (const page of pager) {
                            for (const p of page.parts) nums.push(p.partNumber);
                        }
                    } finally {
                        pager.close();
                    }
                    a.expect(nums).toEqual([1, 2]);
                } finally {
                    await c.abortMultipartUpload("b-pgp", "obj", mp.uploadId);
                }
            } finally {
                c.close();
            }
        });
    });

    c.fn("paginateUploads", (t) => {
        t.it("iterates multipart upload pages via S3Pager", async (a) => {
            const c = makeClient();
            try {
                const u1 = await c.createMultipartUpload("b-pgu", "u1");
                const u2 = await c.createMultipartUpload("b-pgu", "u2");
                try {
                    const keys = [];
                    const pager = c.paginateUploads("b-pgu", { maxUploads: 1 });
                    try {
                        for await (const page of pager) {
                            for (const u of page.uploads) keys.push(u.key);
                        }
                    } finally {
                        pager.close();
                    }
                    a.expect(keys).toEqual(["u1", "u2"]);
                } finally {
                    await c.abortMultipartUpload("b-pgu", "u1", u1.uploadId);
                    await c.abortMultipartUpload("b-pgu", "u2", u2.uploadId);
                }
            } finally {
                c.close();
            }
        });
    });

    c.fn("presign", (t) => {
        t.it("generates valid SigV4 query-signed URLs for GET/PUT/HEAD/DELETE/POST and validates options", async (a) => {
            const c = makeClient();
            const creds = new Map([[AK, { secret: SK }]]);
            try {
                for (const method of ["GET", "PUT", "HEAD", "DELETE", "POST"]) {
                    const url = await c.presign(method, "b-pre", "dir/file.txt", {
                        expiresIn: 300,
                        contentType: method === "PUT" ? "text/plain" : undefined,
                        responseContentType: method === "GET" ? "text/plain" : undefined,
                    });
                    const headers = method === "PUT" ? { "content-type": "text/plain" } : {};
                    const auth = verifyAuth(requestOfUrl(method, url, headers), creds);
                    a.expect(auth.error).toBeUndefined();
                    a.expect(auth.ak).toBe(AK);
                }

                // Live fetch against fakeS3 using a presigned GET URL
                await c.putObject("b-pre", "live.txt", "presigned-ok");
                const getUrl = await c.presign("GET", "b-pre", "live.txt", { expiresIn: 60 });
                const resp = await fetch(getUrl);
                a.expect(resp.status).toBe(200);
                a.expect(await resp.text()).toBe("presigned-ok");

                // Invalid method / expiresIn / unknown option
                a.expect(() => c.presign("PATCH", "b-pre", "k")).toThrow(TypeError);
                a.expect(() => c.presign("GET", "b-pre", "k", { expiresIn: 0 })).toThrow(RangeError);
                a.expect(() => c.presign("GET", "b-pre", "k", { expiresIn: 604801 })).toThrow(RangeError);
                a.expect(() => c.presign("GET", "b-pre", "k", { unknownOpt: 1 })).toThrow(TypeError);
            } finally {
                c.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, prototypeIntegrity, and post-close throws", (a) => {
            const c1 = makeClient();
            try {
                verify.prototypeIntegrity(a, () => {
                    void c1.closed;
                });
            } finally {
                c1.close();
                c1.close();
            }
            a.expect(c1.closed).toBe(true);
            a.expect(() => c1.headObject("b", "k")).toThrow(TypeError);

            const c2 = makeClient();
            c2.dispose();
            a.expect(c2.closed).toBe(true);

            const c3 = makeClient();
            c3[Symbol.dispose]();
            a.expect(c3.closed).toBe(true);
        });
    });
});

m.cls("S3Pager", (c) => {
    c.fn("lifecycle", (t) => {
        t.it("cannot be constructed directly, exposes instanceof S3Pager, and rejects concurrent next()", async (a) => {
            a.expect(() => new S3Pager()).toThrow(TypeError);
            const cl = makeClient();
            try {
                const b = "b-pg-cls";
                await cl.putObject(b, "a", "1");
                await cl.putObject(b, "b", "2");
                const pager = cl.paginateObjects(b, { maxKeys: 1 });
                try {
                    a.expect(pager).toBeInstanceOf(S3Pager);
                    const p1 = pager.next();
                    await a.rejects(() => pager.next(), TypeError);
                    const r1 = await p1;
                    a.expect(r1.done).toBe(false);
                } finally {
                    pager.close();
                }
                a.expect(pager.closed).toBe(true);
            } finally {
                cl.close();
            }
        });
    });
});

m.run();
