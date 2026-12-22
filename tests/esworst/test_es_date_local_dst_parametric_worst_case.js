// covers: integration c:src/builtins/builtin-date.c -- local time to UTC across clock changes, in zones that have them
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as sys from "dyna:sys";

const t = suite("es-date-local-dst-worst-case");
// run in a child per zone: the host's own zone must not decide what is tested
const CHILD = `
const bad = [], HOUR = 3600000, wall = (d) => [d.getFullYear(), d.getMonth(), d.getDate(), d.getHours(), d.getMinutes()].join();
for (let y = 2023; y <= YEARS; y++) for (let day = 1; day <= 366; day++) for (const h of [0, 1, 2, 3, 12, 23]) {
    const asked = new Date(Date.UTC(y, 0, day, h, 30)), want = [asked.getUTCFullYear(), asked.getUTCMonth(), asked.getUTCDate(), h, 30].join();
    const d = new Date(y, 0, day, h, 30), got = wall(d);
    if (got === want) { if (wall(new Date(d.getTime() - HOUR)) === want) bad.push("later of two " + want); }
    else if (new Date(d.getTime() - HOUR).getHours() >= h) bad.push("asked " + want + " got " + got);
}
console.log(JSON.stringify({ zone: new Date(2024, 0, 1).getTimezoneOffset() !== new Date(2024, 6, 1).getTimezoneOffset(), bad: bad.slice(0, 5),
    at: AT.map((f) => new Date(...f).getTime()), parsed: AT.map((f) => Date.parse(f[0] + "-" + String(f[1] + 1).padStart(2, "0") + "-" + String(f[2]).padStart(2, "0") + "T" + String(f[3]).padStart(2, "0") + ":" + String(f[4]).padStart(2, "0") + ":00")) }));
`;
// [zone, [year, month, day, hour, minute], the instant ECMA-262 UTC(t) gives]
const FIXED = {
    "America/New_York": [[[2024, 2, 10, 2, 30], 1710055800000], [[2024, 10, 3, 1, 30], 1730611800000], [[1970, 3, 26, 5, 26], 9969960000]],
    "Europe/London": [[[2024, 2, 31, 1, 30], 1711848600000], [[2024, 9, 27, 1, 30], 1729989000000]],
};

for (const [zone, cases] of Object.entries(FIXED)) {
    t.test(zone + ": fixed instants, and every wall clock of several years", (a) => {
        const old = sys.getEnv("TZ");
        sys.setEnv("TZ", zone);
        const code = CHILD.replace("YEARS", String(2023 + sanScale(3, 1))).replaceAll("AT.map", JSON.stringify(cases.map((c) => c[0])) + ".map");
        const r = sys.exec(String(sys.args()[0]), ["-e", code], { stdin: "ignore" });
        if (old === undefined) sys.unsetEnv("TZ");
        else sys.setEnv("TZ", old);
        const out = JSON.parse(String(r.stdout));
        // a system without the zone database answers UTC for every name: nothing to judge there
        if (!out.zone) return a.ok(true, "no zone data");
        a.eq(out.bad.join("; "), "", "wall clocks");
        a.eq(out.at.join(), cases.map((c) => c[1]).join(), "constructor");
        a.eq(out.parsed.join(), cases.map((c) => c[1]).join(), "Date.parse");
    });
}

await t.run();
