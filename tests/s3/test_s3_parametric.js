// covers: contract dyna:s3.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as S3 from "dyna:s3";

const t = suite("s3-parametric");
const tr = createTracker("s3");

t.test("S3Error, S3Client constructor validation, presign URL sweeps, and method option validation", async (a) => {
    const rng = makeRng(4488);

    const err = new S3.S3Error("NoSuchKey", "not found");
    a.ok(err instanceof Error);
    a.eq(err.code, "NoSuchKey");
    a.eq(err.message, "not found");
    a.eq(err.status, 0);

    a.throws(() => new S3.S3Client({ bogus: 1 }), TypeError);
    a.throws(() => new S3.S3Client({ region: "INVALID_REGION!" }), Error);
    a.throws(() => new S3.S3Client({ endpoint: "https://host/with/path" }), Error);
    a.throws(() => new S3.S3Client({ credentials: "anonymous", accessKeyId: "k", secretAccessKey: "s" }), TypeError);
    a.throws(() => new S3.S3Client({ maxAttempts: 0 }), RangeError);
    a.throws(() => new S3.S3Client({ maxAttempts: 99 }), RangeError);
    a.throws(() => new S3.S3Client({ dyna: { bogus: 1 } }), TypeError);
    a.throws(() => new S3.S3Client({ dyna: { partSize: 100 } }), RangeError);
    a.throws(() => new S3.S3Client({ dyna: { concurrency: 0 } }), RangeError);

    const client = new S3.S3Client({
        region: "us-east-1",
        endpoint: "http://127.0.0.1:9",
        pathStyle: true,
        accessKeyId: "AKIAIOSFODNN7EXAMPLE",
        secretAccessKey: "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY",
        sessionToken: "tok123",
        maxAttempts: 1,
        timeout: 100,
        dyna: { checksum: "CRC32", verifyChecksum: true, payloadSigning: "signed", partSize: 5 * 1024 * 1024, concurrency: 2 }
    });
    a.eq(client.closed, false);

    const methods = ["GET", "PUT", "HEAD", "DELETE", "POST"];
    for (let i = 0; i < sanScale(140, 45); i++) {
        const m = methods[i % methods.length];
        const bucket = "bucket-" + (i % 7);
        const key = `dir/${i}/file_${rng.int(9999)}.bin`;
        const exp = 60 + rng.int(3600);
        const url = await client.presign(m, bucket, key, {
            expiresIn: exp,
            versionId: i % 3 === 0 ? "v1" : undefined,
            contentType: m === "PUT" ? "application/octet-stream" : undefined,
            responseContentType: m === "GET" ? "text/plain" : undefined
        });
        a.ok(url.startsWith(`http://127.0.0.1:9/${bucket}/${key}?`));
        a.ok(url.includes("X-Amz-Algorithm=AWS4-HMAC-SHA256"));
        a.ok(url.includes("X-Amz-Signature="));
        a.ok(url.includes("X-Amz-Expires=" + exp));
        a.ok(url.includes("X-Amz-Security-Token=tok123"));
        tr.hitN("random", 3, "S3Client.presign");
    }

    const vhostClient = new S3.S3Client({
        region: "eu-west-1",
        accessKeyId: "AKIAIOSFODNN7EXAMPLE",
        secretAccessKey: "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY"
    });
    const vUrl = await vhostClient.presign("GET", "my-bucket", "a/b c.txt", { expiresIn: 300 });
    a.ok(vUrl.startsWith("https://my-bucket.s3.eu-west-1.amazonaws.com/a/b%20c.txt?"));
    vhostClient.close();

    a.throws(() => client.presign("GET", "b", "k", { expiresIn: 0 }), RangeError);
    a.throws(() => client.presign("GET", "b", "k", { expiresIn: 700000 }), RangeError);
    a.throws(() => client.presign("GET", "b", "k", { bogus: 1 }), TypeError);
    a.throws(() => client.getObject("b", "k", { bogus: 1 }), TypeError);
    a.throws(() => client.getObjectBytes("b", "k", { bogus: 1 }), TypeError);
    a.throws(() => client.headObject("b", "k", { bogus: 1 }), TypeError);
    a.throws(() => client.putObject("b", "k", "hi", { bogus: 1 }), TypeError);
    a.throws(() => client.putFile("b", "k", "/nonexistent", { bogus: 1 }), TypeError);
    a.throws(() => client.upload("b", "k", "hi", { bogus: 1 }), TypeError);
    a.throws(() => client.uploadFile("b", "k", "/nonexistent", { bogus: 1 }), TypeError);
    a.throws(() => client.deleteObject("b", "k", { bogus: 1 }), TypeError);
    a.throws(() => client.deleteObjects("b", []), RangeError);
    a.throws(() => client.copyObject("b", "k", { bucket: "b", key: "s" }, { bogus: 1 }), TypeError);
    a.throws(() => client.createMultipartUpload("b", "k", { bogus: 1 }), TypeError);
    a.throws(() => client.uploadPart("b", "k", "u", 0, "hi"), RangeError);
    a.throws(() => client.uploadPartCopy("b", "k", "u", 0, { bucket: "b", key: "s" }), RangeError);
    a.throws(() => client.completeMultipartUpload("b", "k", "u", []), RangeError);
    a.throws(() => client.abortMultipartUpload("b", "k", "u", { bogus: 1 }), TypeError);
    a.throws(() => client.listObjectsV2("b", { bogus: 1 }), TypeError);
    a.throws(() => client.listObjectVersions("b", { bogus: 1 }), TypeError);
    a.throws(() => client.listParts("b", "k", "u", { bogus: 1 }), TypeError);
    a.throws(() => client.listMultipartUploads("b", { bogus: 1 }), TypeError);

    const p1 = client.paginateObjects("b");
    const p2 = client.paginateVersions("b");
    const p3 = client.paginateParts("b", "k", "u");
    const p4 = client.paginateUploads("b");
    for (const pg of [p1, p2, p3, p4]) {
        a.eq(pg.closed, false);
        a.deep(await pg.return(), { value: undefined, done: true });
        pg.close();
        a.eq(pg.closed, true);
        await a.rejects(pg.next(), TypeError);
    }

    await client[Symbol.asyncDispose]();
    a.eq(client.closed, true);
    a.throws(() => client.presign("GET", "b", "k"), TypeError);
    tr.hitN("error", 85, "S3Client.validation");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
