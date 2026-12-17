// covers: integration dyna:compress.gzip -- real gzip, zstd, zip, unzip, tar CLI bidirectional & security interop
// covers: integration dyna:compress.ZipPack -- real zip/unzip multi-file & zip-slip security interop
// covers: integration dyna:compress.TarPackStream -- real tar CLI streaming tar.gz interop
import * as compress from "dyna:compress";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 for live compression CLI interop";

function findBin(name) {
    return sys.Which(name)
        || (file.exists(`/opt/homebrew/bin/${name}`) ? `/opt/homebrew/bin/${name}` : null)
        || (file.exists(`/usr/bin/${name}`) ? `/usr/bin/${name}` : null);
}

const GZIP = findBin("gzip");
const ZSTD = findBin("zstd");
const ZIP = findBin("zip");
const UNZIP = findBin("unzip");
const TAR = findBin("tar");

function exec(bin, args, opts = {}) {
    return sys.Exec(bin, args, { encoding: "utf8", timeoutMs: 20000, ...opts });
}

function makeBinaryPayload(size) {
    const out = new Uint8Array(size);
    let s = 0x12345678;
    for (let i = 0; i < size; i++) {
        // Mix structured runs and pseudo-random bytes so both LZ77 matches and literals are exercised
        if ((i & 0x3ff) < 256) {
            out[i] = i & 0xff;
        } else {
            s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
            out[i] = (s >>> 24) & 0xff;
        }
    }
    return out;
}

function concatBytes(...chunks) {
    let total = 0;
    for (const c of chunks) total += c.length;
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return out;
}

function bytesEqual(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

function streamFromBytes(bytes, chunkSize = 4096) {
    let off = 0;
    return new ReadableStream({
        pull(ctrl) {
            if (off >= bytes.length) {
                ctrl.close();
                return;
            }
            const end = Math.min(off + chunkSize, bytes.length);
            ctrl.enqueue(bytes.subarray(off, end));
            off = end;
        },
    });
}

async function readStreamAll(stream) {
    const chunks = [];
    const reader = stream.getReader();
    while (true) {
        const { value, done } = await reader.read();
        if (done) break;
        chunks.push(value);
    }
    return concatBytes(...chunks);
}

const t = suite("interop_compress");
let tmpDir = null;

t.before(() => {
    if (!LIVE) return;
    tmpDir = file.makeTempDir("dyna-interop-compress-");
});

t.after(() => {
    if (tmpDir) {
        file.removeAll(tmpDir);
        tmpDir = null;
    }
});

t.test("gzip bidirectional: 1 MiB binary payload, empty input, and concatenated multi-member stream", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!GZIP) a.skip("gzip binary not found");

    const payload = makeBinaryPayload(1024 * 1024);

    // 1. DynaJS gzip(1 MiB) -> real gzip -dc
    const dynaGz = compress.gzip(payload, { level: 6 });
    const cliDec = exec(GZIP, ["-dc"], { input: dynaGz, encoding: "bytes" });
    a.eq(cliDec.code, 0, `gzip -dc failed: ${cliDec.stderr}`);
    a.ok(bytesEqual(cliDec.stdout, payload), "gzip -dc recovered exact 1 MiB binary payload");

    // 2. Real gzip -c (1 MiB) -> DynaJS gunzip
    const cliEnc = exec(GZIP, ["-c", "-9"], { input: payload, encoding: "bytes" });
    a.eq(cliEnc.code, 0, `gzip -c failed: ${cliEnc.stderr}`);
    const dynaDec = compress.gunzip(cliEnc.stdout);
    a.ok(bytesEqual(dynaDec, payload), "DynaJS gunzip recovered exact 1 MiB binary payload from CLI gzip");

    // 3. Empty input round-trip
    const emptyGz = compress.gzip(new Uint8Array(0));
    const cliEmpty = exec(GZIP, ["-dc"], { input: emptyGz, encoding: "bytes" });
    a.eq(cliEmpty.code, 0, "gzip -dc empty");
    a.eq(cliEmpty.stdout.length, 0, "empty gzip round-trip length 0");

    // 4. Concatenated multi-member gzip stream (RFC 1952)
    const p1 = new TextEncoder().encode("member-one-alpha\n");
    const p2 = new TextEncoder().encode("member-two-beta-🚀\n");
    const p3 = makeBinaryPayload(1024);
    const m1 = exec(GZIP, ["-c"], { input: p1, encoding: "bytes" }).stdout;
    const m2 = exec(GZIP, ["-c"], { input: p2, encoding: "bytes" }).stdout;
    const m3 = exec(GZIP, ["-c"], { input: p3, encoding: "bytes" }).stdout;
    const multiGz = concatBytes(m1, m2, m3);
    const expectedMulti = concatBytes(p1, p2, p3);

    const cliMulti = exec(GZIP, ["-dc"], { input: multiGz, encoding: "bytes" });
    a.eq(cliMulti.code, 0, "gzip -dc multi-member");
    a.ok(bytesEqual(cliMulti.stdout, expectedMulti), "CLI gzip -dc sanity check on multi-member");

    const dynaMulti = compress.gunzip(multiGz);
    a.ok(bytesEqual(dynaMulti, expectedMulti), "DynaJS gunzip decodes concatenated multi-member gzip stream");
});

t.test("zstd bidirectional (checksum + high compression level) vs zstd CLI", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!ZSTD) a.skip("zstd binary not found");

    const payload = makeBinaryPayload(256 * 1024);

    // DynaJS zstd -> real zstd -dc
    const dynaZst = compress.zstd(payload, { level: 9, checksum: true });
    const cliDec = exec(ZSTD, ["-dc"], { input: dynaZst, encoding: "bytes" });
    a.eq(cliDec.code, 0, `zstd -dc failed: ${cliDec.stderr}`);
    a.ok(bytesEqual(cliDec.stdout, payload), "zstd -dc recovered exact 256 KiB payload");

    // Real zstd -c -15 --check -> DynaJS unzstd
    const cliEnc = exec(ZSTD, ["-c", "-15", "--check"], { input: payload, encoding: "bytes" });
    a.eq(cliEnc.code, 0, `zstd -c failed: ${cliEnc.stderr}`);
    const dynaDec = compress.unzstd(cliEnc.stdout);
    a.ok(bytesEqual(dynaDec, payload), "DynaJS unzstd recovered exact 256 KiB payload from zstd CLI");
});

t.test("zip bidirectional: UTF-8 names, binary payload, nested path, empty file vs zip/unzip CLIs", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!ZIP || !UNZIP) a.skip("zip or unzip binary not found");

    const binData = makeBinaryPayload(8192);
    const utf8Text = "hello UTF-8 🚀 日本語\n";

    // 1. DynaJS ZipPack -> unzip -t & unzip -o
    const dynaZipBytes = compress.ZipPack([
        { name: "hello.txt", data: "plain ascii content\n" },
        { name: "nested/日本語-🚀.txt", data: utf8Text },
        { name: "empty.bin", data: new Uint8Array(0) },
        { name: "data/blob.bin", data: binData },
    ]);
    const dynaZipPath = tmpDir.join("dyna.zip").toString();
    const unzipOut = tmpDir.join("unzip_out").toString();
    file.writeFile(dynaZipPath, dynaZipBytes);
    file.makeDir(unzipOut, { recursive: true });

    const testRes = exec(UNZIP, ["-t", dynaZipPath]);
    a.eq(testRes.code, 0, `unzip -t failed: ${testRes.stderr}`);
    const extRes = exec(UNZIP, ["-o", dynaZipPath, "-d", unzipOut]);
    a.eq(extRes.code, 0, `unzip -o failed: ${extRes.stderr}`);

    a.eq(file.readFile(`${unzipOut}/hello.txt`), "plain ascii content\n", "unzipped hello.txt");
    a.eq(file.readFile(`${unzipOut}/nested/日本語-🚀.txt`), utf8Text, "unzipped UTF-8 filename & body");
    a.eq(file.readBytes(`${unzipOut}/empty.bin`).length, 0, "unzipped empty.bin");
    a.ok(bytesEqual(file.readBytes(`${unzipOut}/data/blob.bin`), binData), "unzipped binary blob");

    // 2. Real zip -r -> DynaJS ZipList / ZipRead / ZipExtractAll
    const srcDir = tmpDir.join("zip_src").toString();
    const cliZipPath = tmpDir.join("cli.zip").toString();
    const dynaExtDir = tmpDir.join("dyna_zip_out").toString();
    file.makeDir(`${srcDir}/sub`, { recursive: true });
    file.writeFile(`${srcDir}/a.txt`, "from real zip CLI");
    file.writeFile(`${srcDir}/sub/café.txt`, utf8Text);
    file.writeFile(`${srcDir}/empty.dat`, new Uint8Array(0));
    file.writeFile(`${srcDir}/bin.dat`, binData);

    const zipRes = exec(ZIP, ["-r", cliZipPath, "."], { cwd: srcDir });
    a.eq(zipRes.code, 0, `zip -r failed: ${zipRes.stderr}`);

    const cliZipBytes = file.readBytes(cliZipPath);
    const listing = compress.ZipList(cliZipBytes);
    const names = listing.map((r) => r.name);
    a.ok(names.includes("a.txt"), `missing a.txt in ${JSON.stringify(names)}`);
    a.ok(names.includes("sub/café.txt"), `missing UTF-8 name in ${JSON.stringify(names)}`);
    a.ok(names.includes("empty.dat"), "missing empty.dat");
    a.ok(names.includes("bin.dat"), "missing bin.dat");

    a.ok(bytesEqual(compress.ZipRead(cliZipBytes, "bin.dat"), binData), "ZipRead exact binary");
    const members = compress.ZipExtractAll(cliZipBytes, dynaExtDir);
    a.ok(members.length >= 4, "ZipExtractAll returned members");
    a.eq(file.readFile(`${dynaExtDir}/a.txt`), "from real zip CLI", "ZipExtractAll wrote a.txt");
    a.eq(file.readFile(`${dynaExtDir}/sub/café.txt`), utf8Text, "ZipExtractAll wrote UTF-8 file");
    a.eq(file.readBytes(`${dynaExtDir}/empty.dat`).length, 0, "ZipExtractAll wrote empty.dat");
});

t.test("tar.gz streaming bidirectional (TarPackStream / TarUnpackStream) vs tar CLI", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!TAR) a.skip("tar binary not found");

    const binData = makeBinaryPayload(32768);
    const utf8Body = "tar stream UTF-8 payload: αβγ 🚀\n";

    // 1. DynaJS TarPackStream -> gzip -> real tar -xzf
    const packedTarStream = compress.TarPackStream([
        { name: "dir", type: "directory", mode: 0o755 },
        { name: "dir/streamed.bin", type: "file", size: binData.length, data: streamFromBytes(binData, 4096) },
        { name: "dir/utf8.txt", type: "file", data: utf8Body },
        { name: "empty.txt", type: "file", data: new Uint8Array(0) },
    ]);
    const rawTar = await readStreamAll(packedTarStream);
    const tgzBytes = compress.gzip(rawTar);
    const tgzPath = tmpDir.join("dyna.tar.gz").toString();
    const tarOutDir = tmpDir.join("tar_out").toString();
    file.writeFile(tgzPath, tgzBytes);
    file.makeDir(tarOutDir, { recursive: true });

    const tarExt = exec(TAR, ["-xzf", tgzPath, "-C", tarOutDir]);
    a.eq(tarExt.code, 0, `tar -xzf failed: ${tarExt.stderr}`);
    a.ok(bytesEqual(file.readBytes(`${tarOutDir}/dir/streamed.bin`), binData), "tar extracted exact streamed binary");
    a.eq(file.readFile(`${tarOutDir}/dir/utf8.txt`), utf8Body, "tar extracted exact UTF-8 file");
    a.eq(file.readBytes(`${tarOutDir}/empty.txt`).length, 0, "tar extracted exact empty file");

    // 2. Real tar -czf -> gunzip -> DynaJS TarUnpackStream
    const cliTarSrc = tmpDir.join("tar_src").toString();
    const cliTgzPath = tmpDir.join("cli.tar.gz").toString();
    file.makeDir(`${cliTarSrc}/nested`, { recursive: true });
    file.writeFile(`${cliTarSrc}/nested/bin.dat`, binData);
    file.writeFile(`${cliTarSrc}/nested/note.txt`, utf8Body);
    file.writeFile(`${cliTarSrc}/zero.dat`, new Uint8Array(0));

    const tarCreate = exec(TAR, ["-czf", cliTgzPath, "-C", cliTarSrc, "nested", "zero.dat"]);
    a.eq(tarCreate.code, 0, `tar -czf failed: ${tarCreate.stderr}`);

    const cliRawTar = compress.gunzip(file.readBytes(cliTgzPath));
    const found = new Map();
    for await (const entry of compress.TarUnpackStream(streamFromBytes(cliRawTar, 1024))) {
        if (entry.type === "file") {
            found.set(entry.name.replace(/^\.\//, ""), await entry.bytes());
        } else {
            await entry.drain();
        }
    }
    a.ok(found.has("nested/bin.dat"), `missing nested/bin.dat in ${JSON.stringify([...found.keys()])}`);
    a.ok(bytesEqual(found.get("nested/bin.dat"), binData), "TarUnpackStream recovered exact binary");
    a.eq(new TextDecoder().decode(found.get("nested/note.txt")), utf8Body, "TarUnpackStream recovered exact UTF-8");
    a.eq(found.get("zero.dat").length, 0, "TarUnpackStream recovered empty file");
});

t.test("Adversarial: truncated streams, bit-flipped CRC/checksum, and zip-slip / tar-slip rejection", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);

    const payload = makeBinaryPayload(4096);

    // 1. Truncated gzip & bit-flipped CRC32 byte
    const gz = compress.gzip(payload);
    a.throws(() => compress.gunzip(gz.subarray(0, gz.length - 5)), Error, "truncated gzip must throw");
    const gzBadCrc = new Uint8Array(gz);
    gzBadCrc[gzBadCrc.length - 8] ^= 0x01; // CRC32 is last 8..5 bytes
    a.throws(() => compress.gunzip(gzBadCrc), Error, "bit-flipped gzip CRC32 must throw");

    // 2. Truncated zstd & bit-flipped content checksum
    const zst = compress.zstd(payload, { checksum: true });
    a.throws(() => compress.unzstd(zst.subarray(0, zst.length - 4)), Error, "truncated zstd must throw");
    const zstBadSum = new Uint8Array(zst);
    zstBadSum[zstBadSum.length - 1] ^= 0x01;
    a.throws(() => compress.unzstd(zstBadSum), Error, "bit-flipped zstd checksum must throw");

    // 3. Zip-slip (../escape.txt) and Tar-slip (../escape.txt) crafted in-memory (no external script)
    const slipZipBytes = new Uint8Array(compress.ZipPack([
        { name: "safe.txt", data: "ok" },
        { name: "xx/escape.txt", data: "pwned" },
    ]));
    const needle = new TextEncoder().encode("xx/escape.txt");
    let patchedZip = 0;
    for (let i = 0; i <= slipZipBytes.length - needle.length; i++) {
        let match = true;
        for (let j = 0; j < needle.length; j++) {
            if (slipZipBytes[i + j] !== needle[j]) { match = false; break; }
        }
        if (match) {
            slipZipBytes[i] = 0x2e;     // '.'
            slipZipBytes[i + 1] = 0x2e; // '.'
            patchedZip++;
        }
    }
    a.eq(patchedZip, 2, "patched both local and central-directory headers to ../escape.txt");

    const jailDir = tmpDir.join("jail/sub").toString();
    file.makeDir(jailDir, { recursive: true });
    const escapedPath = tmpDir.join("jail/escape.txt").toString();

    a.throws(() => compress.ZipList(slipZipBytes), Error, "ZipList rejects zip-slip ../escape.txt");
    a.throws(() => compress.ZipExtractAll(slipZipBytes, jailDir), Error, "ZipExtractAll rejects zip-slip ../escape.txt");
    a.eq(file.exists(escapedPath), false, "zip-slip must NOT write ../escape.txt outside jail");
    a.eq(file.exists(`${jailDir}/safe.txt`), false, "ZipExtractAll must be all-or-nothing on zip-slip");

    // Tar-slip: patch ustar header filename xx/escape.txt -> ../escape.txt and recompute header checksum
    const slipTarBytes = new Uint8Array(compress.TarPack([{ name: "xx/escape.txt", data: "pwned" }]));
    slipTarBytes[0] = 0x2e; // '.'
    slipTarBytes[1] = 0x2e; // '.'
    for (let i = 148; i < 156; i++) slipTarBytes[i] = 0x20;
    let tarSum = 0;
    for (let i = 0; i < 512; i++) tarSum += slipTarBytes[i];
    const oct = tarSum.toString(8).padStart(6, "0");
    for (let i = 0; i < 6; i++) slipTarBytes[148 + i] = oct.charCodeAt(i);
    slipTarBytes[154] = 0;
    slipTarBytes[155] = 0x20;

    a.throws(() => compress.TarExtract(slipTarBytes), Error, "TarExtract rejects tar-slip ../escape.txt");
    await a.rejects(async () => {
        for await (const entry of compress.TarUnpackStream(streamFromBytes(slipTarBytes))) {
            await entry.drain();
        }
    }, Error, "TarUnpackStream rejects tar-slip ../escape.txt");
});

await t.run();
