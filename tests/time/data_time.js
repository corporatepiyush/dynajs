// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x71e3);
const pick = (a) => a[r.int(a.length)];
const pad = (n, w = 2) => String(n).padStart(w, "0");
const utc = (y, mo, d, h = 0, mi = 0, s = 0, ms = 0) => { const x = new Date(Date.UTC(2000, 0, 1, h, mi, s, ms)); x.setUTCFullYear(y, mo - 1, d); return x; };
const MONTHS = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"];
const DAYS = ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"];
const off = (m, sep) => (m < 0 ? "-" : "+") + pad(Math.floor(Math.abs(m) / 60)) + sep + pad(Math.abs(m) % 60);

const instants = [];
for (let i = 0; i < 3000; i++) {
    const year = i < 40 ? pick([1, 4, 100, 400, 1600, 1700, 1900, 1969, 1970, 2000, 2038, 2100, 2400, 9999]) : 1 + r.int(9998);
    const month = 1 + r.int(12), last = utc(year, month + 1, 0).getUTCDate();
    const day = pick([1, last, 1 + r.int(last)]);
    const d = utc(year, month, day, r.int(24), r.int(60), r.int(60));
    const sec = d.getTime() / 1000, nsec = pick([0, 0, 1, 500000000, 999999999, r.int(1e9), 1000 * r.int(1000000)]);
    const offset = pick([0, 0, 60, -60, 330, 345, -720, 840, 1439, -1439, r.int(2879) - 1439]);
    const yday = (utc(year, month, day).getTime() - utc(year, 1, 1).getTime()) / 86400000 + 1;
    const l = new Date((sec + offset * 60) * 1000);
    const frac = nsec ? "." + pad(nsec, 9).replace(/0+$/, "") : "";
    const stamp = `${pad(l.getUTCFullYear(), 4)}-${pad(l.getUTCMonth() + 1)}-${pad(l.getUTCDate())}T${pad(l.getUTCHours())}:${pad(l.getUTCMinutes())}:${pad(l.getUTCSeconds())}`;
    instants.push({
        sec, nsec, offset, f: [year, month, day, d.getUTCHours(), d.getUTCMinutes(), d.getUTCSeconds()], weekday: d.getUTCDay(), yday,
        stamp, frac, zone: offset ? off(offset, ":") : "Z", inRange: l.getUTCFullYear() >= 1 && l.getUTCFullYear() <= 9999,
        long: `${DAYS[l.getUTCDay()]}, ${pad(l.getUTCDate())} ${MONTHS[l.getUTCMonth()]} ${pad(l.getUTCFullYear(), 4)} ${pad(l.getUTCHours())}:${pad(l.getUTCMinutes())}:${pad(l.getUTCSeconds())} ${off(offset, "")}`,
        short: `${DAYS[l.getUTCDay()].slice(0, 3)} ${MONTHS[l.getUTCMonth()].slice(0, 3)} ${pad(l.getUTCDate())} ${pad(l.getUTCFullYear(), 4)}`,
    });
}

const calendar = [];
for (let i = 0; i < 2500; i++) {
    const y = 1583 + r.int(800), m = 1 + r.int(12), last = utc(y, m + 1, 0).getUTCDate(), d = pick([1, last, 1 + r.int(last)]);
    const months = r.int(61) - 30, days = r.int(801) - 400;
    const ym = y * 12 + (m - 1) + months, ny = Math.floor(ym / 12), nm = (ym % 12 + 12) % 12 + 1;
    const clamped = Math.min(d, utc(ny, nm + 1, 0).getUTCDate());
    const sum = utc(ny, nm, clamped + days);
    calendar.push({ d: [y, m, d], months, days, sum: [sum.getUTCFullYear(), sum.getUTCMonth() + 1, sum.getUTCDate()],
        epochDay: utc(y, m, d).getTime() / 86400000, isoDow: utc(y, m, d).getUTCDay() || 7, dim: last });
}

const UNITS = [["h", 3600000000000n], ["m", 60000000000n], ["s", 1000000000n], ["ms", 1000000n], ["us", 1000n], ["ns", 1n]];
const durations = [];
for (let i = 0; i < 2500; i++) {
    let ns = 0n, text = "";
    for (const [u, size] of UNITS) {
        if (r.int(2)) continue;
        const whole = BigInt(r.int(pick([10, 100, 1000, 100000])));
        const digits = r.int(4) === 0 && size >= 1000n ? String(r.int(1000)).padStart(3, "0") : "";
        text += whole + (digits ? "." + digits : "") + u;
        ns += whole * size + (digits ? BigInt(digits) * size / 1000n : 0n);
    }
    if (!text) continue;
    const neg = r.int(4) === 0;
    durations.push([(neg ? "-" : "") + text, String(neg ? -ns : ns)]);
}
put("time/time", ({ instants, calendar, durations }));
