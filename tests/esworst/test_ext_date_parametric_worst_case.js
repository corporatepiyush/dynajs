// covers: integration c:src/builtins/builtin-date.c -- Date.prototype extensions: wrong receivers, invalid dates, range
import { suite } from "../lib/kit.js";
import { returnsOrThrowsError, throwingCoercer, hostileProxy } from "../lib/worstcase.js";
import { REF, ADD, UNIT } from "./date_ref.js";

const t = suite("ext-date-worst-case");
const NAMES = Object.keys(REF).concat(Object.keys(ADD), Object.keys(UNIT).flatMap((u) => ["Since", "Until", "Ago", "FromNow"].map((s) => u + s)), ["months", "years"].flatMap((u) => ["Since", "Until", "Ago", "FromNow"].map((s) => u + s)),
    ["isToday", "isYesterday", "isTomorrow", "isFuture", "isPast", "getWeekday", "isBefore", "isAfter", "isBetween", "beginningOfWeek", "endOfWeek", "advance", "rewind", "format", "relative", "setYear"]);

t.test("a receiver that is not a Date is a TypeError", (a) => {
    for (const name of NAMES) for (const recv of [null, undefined, 0, "2024-01-01", {}, Object.create(Date.prototype)]) a.throws(() => Date.prototype[name].call(recv, 1, 2), TypeError, name + " on " + typeof recv);
});

t.test("invalid and extreme dates with odd arguments return or throw an Error", (a) => {
    const ARGS = [undefined, null, 0, -1, 1.5, NaN, Infinity, 1e300, "2", "", {}, { days: 1e300 }, { days: NaN }, new Date(NaN), new Date(8.64e15), Symbol("s"), 1n, throwingCoercer(new URIError("c")), hostileProxy(new URIError("p"))];
    for (const name of NAMES) {
        for (const when of [NaN, 0, 8.64e15, -8.64e15, -62198755200000, 253402300800000]) {
            for (const x of ARGS) returnsOrThrowsError(a, () => new Date(when)[name](x, x), name + " at " + when);
        }
    }
    a.eq(new Date(NaN).isValid(), false);
    for (const name of ["isWeekday", "isWeekend", "isLeapYear", "isToday", "isPast", "isFuture", "isMonday", "isJanuary"]) a.eq(new Date(NaN)[name](), false, "invalid date " + name);
    a.throws(() => new Date(NaN).iso(), RangeError);
});

t.test("advance reads only the eight fields, once each, through ToNumber", (a) => {
    const seen = [];
    const delta = new Proxy({ days: { valueOf: () => 1 }, other: 5 }, { get(o, k) { seen.push(k); return o[k]; } });
    new Date(2024, 0, 1).advance(delta);
    a.deep(seen.slice().sort(), ["days", "hours", "milliseconds", "minutes", "months", "seconds", "weeks", "years"]);
});

await t.run();
