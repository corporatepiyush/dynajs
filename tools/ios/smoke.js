// Usage: ./dynajs tools/ios/smoke.js run | selftest
// Verifies tools/android/demo.js running inside the booted iOS Simulator (via xcrun simctl):
// launches org.dynajs.app, checks its logged screen geometry/scale/safe-area insets and initial
// state, and captures a Simulator screenshot to confirm non-black UI rendering.
//
//   ./dynajs tools/ios/smoke.js run       drive the booted iOS Simulator
//   ./dynajs tools/ios/smoke.js selftest  check PNG decoder and screen-line parser (no simulator needed)
import { exec } from "dyna:sys";
import { inflate, deflate } from "dyna:compress";
import * as fs from "dyna:file";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";

const PKG = "org.dynajs.app";
let fails = 0;
function check(ok, what) {
    print((ok ? "ok    " : "FAIL  ") + what);
    if (!ok) fails++;
}

export const SCREEN_RE = /^screen ([\d.]+)x([\d.]+) pt (\d+)x(\d+) px scale ([\d.]+) (\w+) insets ([-\d.,]+)/;

export function decodePng(d) {
    const be32 = (i) => ((d[i] << 24) | (d[i + 1] << 16) | (d[i + 2] << 8) | d[i + 3]) >>> 0;
    let i = 8, w = 0, h = 0, ct = 0;
    const idat = [];
    while (i + 8 <= d.length) {
        const n = be32(i);
        const t = String.fromCharCode(d[i + 4], d[i + 5], d[i + 6], d[i + 7]);
        const c = d.subarray(i + 8, i + 8 + n);
        i += 12 + n;
        if (t === "IHDR") { w = be32(i - 12 - n + 8); h = be32(i - 12 - n + 12); ct = c[9]; }
        else if (t === "IDAT") idat.push(c);
    }
    let len = 0;
    for (const c of idat) len += c.length;
    const z = new Uint8Array(len);
    let o = 0;
    for (const c of idat) { z.set(c, o); o += c.length; }
    const raw = inflate(z, { format: "zlib" });
    const bpp = ct === 6 ? 4 : 3, st = w * bpp;
    const out = new Uint8Array(st * h);
    let prev = new Uint8Array(st), p = 0;
    for (let y = 0; y < h; y++) {
        const f = raw[p];
        const line = raw.slice(p + 1, p + 1 + st);
        p += 1 + st;
        for (let x = 0; x < st; x++) {
            const a = x >= bpp ? line[x - bpp] : 0, b = prev[x], c = x >= bpp ? prev[x - bpp] : 0;
            if (f === 1) line[x] = (line[x] + a) & 255;
            else if (f === 2) line[x] = (line[x] + b) & 255;
            else if (f === 3) line[x] = (line[x] + ((a + b) >> 1)) & 255;
            else if (f === 4) {
                const pa = Math.abs(b - c), pb = Math.abs(a - c), pc = Math.abs(a + b - 2 * c);
                line[x] = (line[x] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c)) & 255;
            }
        }
        out.set(line, y * st);
        prev = line;
    }
    return { w, h, bpp, px: out };
}

function crc32(bytes) {
    let c = ~0 >>> 0;
    for (const b of bytes) {
        c ^= b;
        for (let k = 0; k < 8; k++) c = c & 1 ? (c >>> 1) ^ 0xedb88320 : c >>> 1;
    }
    return ~c >>> 0;
}

function encodePng(w, h, bpp, px) {
    const st = w * bpp, raw = new Uint8Array((st + 1) * h);
    for (let y = 0; y < h; y++) raw.set(px.subarray(y * st, (y + 1) * st), y * (st + 1) + 1);
    const chunk = (type, data) => {
        const out = new Uint8Array(12 + data.length), dv = new DataView(out.buffer);
        dv.setUint32(0, data.length);
        for (let k = 0; k < 4; k++) out[4 + k] = type.charCodeAt(k);
        out.set(data, 8);
        dv.setUint32(8 + data.length, crc32(out.subarray(4, 8 + data.length)));
        return out;
    };
    const ihdr = new Uint8Array(13), dv = new DataView(ihdr.buffer);
    dv.setUint32(0, w); dv.setUint32(4, h); ihdr[8] = 8; ihdr[9] = bpp === 4 ? 6 : 2;
    const parts = [new Uint8Array([137, 80, 78, 71, 13, 10, 26, 10]), chunk("IHDR", ihdr), chunk("IDAT", deflate(raw, { format: "zlib" })), chunk("IEND", new Uint8Array(0))];
    let n = 0;
    for (const p of parts) n += p.length;
    const out = new Uint8Array(n);
    let o = 0;
    for (const p of parts) { out.set(p, o); o += p.length; }
    return out;
}

function selftest() {
    const px = new Uint8Array([10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90, 255, 100, 110, 120, 255]);
    const got = decodePng(encodePng(2, 2, 4, px));
    check(got.w === 2 && got.h === 2 && got.bpp === 4 && got.px.every((v, i) => v === px[i]), "PNG RGBA 2x2 round-trips through decodePng");
    const m = SCREEN_RE.exec("screen 393.0x852.0 pt 1179x2556 px scale 3 portrait insets 0,59,0,34");
    check(!!m && m[1] === "393.0" && m[4] === "2556" && m[7] === "0,59,0,34", "iOS screen line parses into logical size, pixels, scale and safe-area insets");
    check(SCREEN_RE.exec("screen bad") === null, "malformed screen line is rejected");
    const tmp = `${sys.getEnv("TMPDIR") || "/tmp"}/dyna_ios_selftest_${sys.pid()}.tmp`;
    fs.writeFile(tmp, "screen 393x852 pt 1179x2556 px scale 3 compact insets 0,59,0,34\n");
    const txt = fs.readFile(tmp), raw = fs.readBytes(tmp);
    fs.remove(tmp);
    check(typeof txt === "string" && SCREEN_RE.test(txt.trim()) && raw instanceof Uint8Array && raw.length > 0,
        "dyna:file readFile (text), readBytes (binary) and remove round-trip cleanly");
    print(`ios smoke selftest: ${fails} failure(s)`);
    sys.exit(fails ? 1 : 0);
}

const cmd = scriptArgs[1];
if (cmd === "selftest") selftest();
if (cmd !== "run") { print("usage: smoke.js run | selftest"); sys.exit(2); }

const simctl = (...a) => exec("xcrun", ["simctl", ...a]);
const logText = () => {
    const r = simctl("get_app_container", "booted", PKG, "data");
    const dir = (typeof r.stdout === "string" ? r.stdout : "").trim();
    if (!dir) return "";
    const p = dir + "/Documents/dynajs.log";
    try { return fs.readFile(p); } catch (e) { return ""; }
};
const last = (kind) => {
    const lines = logText().split("\n").filter((l) => l.startsWith(kind + " "));
    return lines.length ? lines[lines.length - 1] : "";
};
const pause = (s) => posix.sleep(Math.round(s * 1000));
function waitFor(fn, secs = 10) {
    const end = Date.now() + secs * 1000;
    while (Date.now() < end) {
        if (fn()) return true;
        pause(0.3);
    }
    return false;
}

simctl("terminate", "booted", PKG);
const launchRes = simctl("launch", "booted", PKG);
check(waitFor(() => last("screen") && last("state"), 20), "the iOS app starts and logs its screen and state");
const m = SCREEN_RE.exec(last("screen"));
check(m !== null, `the screen line parses (${JSON.stringify(last("screen"))})`);
if (m) {
    const lw = Number(m[1]), lh = Number(m[2]), pw = Number(m[3]), ph = Number(m[4]), s = Number(m[5]);
    const ins = m[7].split(",").map(Number);
    check(Math.abs(lw * s - pw) < 2 && Math.abs(lh * s - ph) < 2, `logical size x scale matches pixels (${lw}x${lh} @ ${s}x = ${pw}x${ph})`);
    check(ins.every((v) => v >= 0), `safe-area insets are non-negative (${ins})`);
    pause(1);
    const shot = `${sys.getEnv("TMPDIR") || "/tmp"}/dyna_ios_shot_${sys.pid()}.png`;
    simctl("io", "booted", "screenshot", shot);
    try {
        const bytes = fs.readBytes(shot);
        const { w, h, bpp, px } = decodePng(bytes);
        let n = 0, k = 0;
        for (let y = Math.trunc(ins[1] * s); y < Math.trunc((lh - ins[3]) * s) && y < h; y += 9) {
            for (let x = 0; x < w; x += 9) {
                const i = (y * w + x) * bpp;
                n++;
                if (px[i] === 0 && px[i + 1] === 0 && px[i + 2] === 0) k++;
            }
        }
        const frac = k / Math.max(n, 1);
        check(frac < 0.05, `iOS simulator screenshot renders non-black UI (${Math.round(frac * 100)}% black)`);
    } finally {
        try { fs.remove(shot); } catch (e) {}
    }
}
if (fails) {
    print(`--- launch status=${launchRes.status} stdout=${JSON.stringify(launchRes.stdout || "")} stderr=${JSON.stringify(launchRes.stderr || "")} ---`);
    const lt = logText();
    if (lt) print("--- dynajs.log ---\n" + lt);
    else print("--- dynajs.log is empty ---");
}
simctl("terminate", "booted", PKG);
print(`ios smoke: ${fails} failure(s)`);
sys.exit(fails ? 1 : 0);
