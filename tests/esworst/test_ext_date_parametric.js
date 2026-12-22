// covers: integration c:src/builtins/builtin-date.c -- Date.prototype extensions against the standard Date methods: par
import "./data_ext_date.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { make, REF, ADD, UNIT } from "./date_ref.js";

const t = suite("ext-date-parametric");
const D = load("esworst/ext_date");
const step = sanScale(1, 4);
const val = (v) => (v instanceof Date ? "Date " + v.getTime() : String(v));
const run = (f) => { try { return val(f()); } catch (e) { return "throw " + e.constructor.name; } };

// compares one method over many inputs and reports the first two that differ
function over(a, list, call) {
    let bad = 0;
    for (let i = 0; i < list.length; i += step) {
        const [got, want, note] = call(list[i]);
        if (got === want) a.ok(true);
        else if (++bad <= 2) a.ok(false, note + " got " + got + " want " + want);
    }
}

for (const [name, ref] of Object.entries(REF)) {
    t.test("Date " + name, (a) => over(a, D.dates, (p) => { const d = make(p), was = d.getTime(); const got = run(() => d[name]()); return [got + (d.getTime() === was ? "" : " receiver changed"), val(ref(make(p))), p.join(",")]; }));
}
for (const [name, ref] of Object.entries(ADD)) {
    // the docs do not say whether a day is a calendar day or 24 hours, which differ across an offset change
    const size = { addDays: 864e5, addWeeks: 6048e5 }[name];
    t.test("Date " + name, (a) => over(a, D.pairs, ([p, n]) => {
        const got = run(() => make(p)[name](n));
        const want = size && got === val(new Date(make(p).getTime() + n * size)) ? got : val(ref(make(p), n));
        return [got, want, p.join(",") + " " + n];
    }));
}
for (const [unit, size] of Object.entries(UNIT)) {
    t.test("Date " + unit + "Since and " + unit + "Until count whole units", (a) => over(a, D.pairs, ([p, n]) => {
        const d = make(p), other = new Date(d.getTime() - n * size);
        return [run(() => d[unit + "Since"](other)) + "," + run(() => d[unit + "Until"](other)), (n + 0) + "," + (-n + 0), p.join(",") + " " + n];
    }));
    t.test("Date " + unit + "Ago and " + unit + "FromNow", (a) => {
        for (let n = -50; n <= 50; n += step) {
            // half a unit of slack keeps the count the same however rounding goes
            const past = new Date(Date.now() - n * size - Math.sign(n || 1) * Math.min(size / 4, 2000));
            const got = past[unit + "Ago"](), back = past[unit + "FromNow"]();
            a.ok(unit === "milliseconds" || unit === "seconds" ? Math.abs(got - n) <= 3000 / size + 1 : Math.abs(got - n) <= 1, unit + "Ago " + n + " got " + got);
            a.ok(Math.abs(back + got) <= 1 + 100 / size, unit + "FromNow mirrors Ago " + n + ": " + back);
        }
    });
}
for (const [unit, months] of [["months", 1], ["years", 12]]) {
    t.test("Date " + unit + "Since and " + unit + "Until on exact calendar distances", (a) => over(a, D.pairs, ([p, n]) => {
        const k = n % 40, d = make(p), other = make(p);
        other.setMonth(other.getMonth() - k * months);
        return [run(() => d[unit + "Since"](other)) + "," + run(() => d[unit + "Until"](other)), (k + 0) + "," + (-k + 0), p.join(",") + " " + k];
    }));
}
t.test("Date isBefore, isAfter, isBetween", (a) => over(a, D.pairs, ([p, n]) => {
    const d = make(p), lo = new Date(d.getTime() - Math.abs(n) - 1), hi = new Date(d.getTime() + Math.abs(n) + 1);
    return [[d.isBefore(hi), d.isBefore(lo), d.isAfter(lo), d.isAfter(hi), d.isBetween(lo, hi), lo.isBetween(d, hi)].join(), "true,false,true,false,true,false", p.join(",") + " " + n];
}));
t.test("Date advance and rewind add the eight fields", (a) => over(a, D.deltas, ([p, delta]) => {
    const apply = (sign) => { let d = make(p); for (const [k, f] of [["years", "addYears"], ["months", "addMonths"], ["weeks", "addWeeks"], ["days", "addDays"], ["hours", "addHours"], ["minutes", "addMinutes"], ["seconds", "addSeconds"], ["milliseconds", "addMilliseconds"]]) if (delta[k]) d = ADD[f](d, sign * delta[k]); return d; };
    return [run(() => make(p).advance(delta)) + " " + run(() => make(p).rewind(delta)), val(apply(1)) + " " + val(apply(-1)), p.join(",") + " " + JSON.stringify(delta)];
}));
t.test("Date week bounds, relative-to-today predicates and setYear", (a) => {
    over(a, D.dates, (p) => {
        const d = make(p), b = d.beginningOfWeek(), e = d.endOfWeek();
        const ok = b.getHours() + b.getMinutes() + b.getSeconds() + b.getMilliseconds() === 0 && b <= d && d <= e && d - b < 7 * 864e5 + 36e5 && e.getHours() === 23 && e.getMilliseconds() === 999 && (b.getDay() + 6) % 7 === e.getDay();
        return [String(ok), "true", p.join(",") + " week " + val(b) + " " + val(e)];
    });
    const noon = new Date(new Date().setHours(12, 0, 0, 0)), day = (n) => ADD.addDays(noon, n);
    a.deep([day(0).isToday(), day(-1).isYesterday(), day(1).isTomorrow(), day(1).isToday(), day(-2).isYesterday(), day(2).isTomorrow()], [true, true, true, false, false, false]);
    a.deep([day(1).isFuture(), day(-1).isPast(), day(-1).isFuture(), day(1).isPast()], [true, true, false, false]);
    for (let y = 0; y < 2200; y += 11) {
        const d = new Date(2000, 5, 15), want = new Date(2000, 5, 15);
        want.setFullYear(y >= 0 && y <= 99 ? 1900 + y : y);
        a.eq(d.setYear(y), want.getTime(), "setYear " + y);
    }
    over(a, D.dates, (p) => { const d = make(p); return [String(((d.getWeekday() % 7) + 7) % 7), String(d.getDay()), p.join(",") + " getWeekday"]; });
});

await t.run();
