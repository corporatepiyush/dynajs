// covers: dyna:compress.TarExtract
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_compress_tar_extract");
import { gzip, gunzip, zstd, unzstd, brotli, snappy, lz4Compress, lz4Frame, compressBound, Compressor, ZipPack, TarExtract } from "dyna:compress";
import * as posix from "dyna:posix";
import * as file from "dyna:file";

let n = 0;
function assert(cond, msg) {
    n++;
    if (!cond) throw new Error("assertion failed: " + msg);
}

function bytesEqual(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++)
        if (a[i] !== b[i]) return false;
    return true;
}

function readFileBytes(path) {
    return file.readFile(path, { bytes: true });
}

function writeFileBytes(path, u8) {
    file.writeFile(path, u8);
}

function u8(...vals) { return new Uint8Array(vals); }

const enc = new TextEncoder();
const englishText =
    "The quick brown fox jumps over the lazy dog. Pack my box with five " +
    "dozen liquor jugs. How vexingly quick daft zebras jump! Sphinx of " +
    "black quartz, judge my vow. The five boxing wizards jump quickly. ";
const corpora = {
    empty: new Uint8Array(0),
    oneByte: enc.encode("Z"),
    small: enc.encode("hello, gzip world!"),
    repeated: enc.encode("abcdefgh".repeat(4000)),
    newlines: enc.encode("line\n".repeat(1000)),
    english: enc.encode(englishText.repeat(80)),
};

__kitS.section("PAX '=' at the final byte is skipped, not overread", () => {
    const octal = (buf, off, n, val) => {
        const t = val.toString(8).padStart(n - 1, "0") + "\0";
        for (let i = 0; i < n; i++) buf[off + i] = t.charCodeAt(i);
    };
    const hdr = new Uint8Array(512);
    for (let i = 0; i < 3; i++) hdr[i] = "pax".charCodeAt(i);
    octal(hdr, 100, 8, 0o644);
    octal(hdr, 124, 12, 512);
    hdr[156] = 0x78;
    for (let i = 148; i < 156; i++) hdr[i] = 0x20;
    let sum = 0; for (const b of hdr) sum += b;
    const cs = sum.toString(8).padStart(6, "0") + "\0 ";
    for (let i = 0; i < 8; i++) hdr[148 + i] = cs.charCodeAt(i);
    const pax = new Uint8Array(512);
    pax.set([0x35,0x30,0x35,0x20,0x78,0x3d], 0);
    pax[504] = 0x0a;
    pax.set([0x37,0x20,0x73,0x69,0x7a,0x65,0x3d], 505);
    const tar = new Uint8Array(1024);
    tar.set(hdr, 0); tar.set(pax, 512);
    let got;
    try { got = TarExtract(tar).length; } catch (e) { got = -1; }
    assert(got === 0, "PAX '=' at the final byte is skipped, not overread (got " + got + ")");
});
__kitS.end();

print("test_compress: all tests passed (" + n + " assertions)");
