// covers: contract dyna:cron.CronSchedule -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase } from "../lib/grammar.js";
import { CronSchedule } from "dyna:cron";

const t = suite("cron-parsers-worst-case-CronSchedule");

// input grammars
const cronField = (r, lo, hi) => r.pick([() => "*", () => String(lo + r.int(hi - lo + 2)), () => lo + r.int(hi - lo) + "-" + (lo + r.int(hi - lo)), () => "*/" + r.int(hi + 2), () => r.int(hi) + "," + r.int(hi), () => r.pick(["?", "L", "L-3", "LW", "15W", "5L", "1#2", "MON", "JAN", "MON-FRI", "sun", "7", "1/0", "-1"])])();
const cron = (r) => (r.bool(10) ? r.pick(["@daily", "@hourly", "@weekly", "@monthly", "@yearly", "@annually", "@midnight", "@reboot", "@never", "@"]) : (r.bool() ? cronField(r, 0, 59) + " " : "") + [cronField(r, 0, 59), cronField(r, 0, 23), cronField(r, 1, 31), cronField(r, 1, 12), cronField(r, 0, 7)].join(r.pick([" ", " ", "  ", "\t"])));

parserCase(t, "cron.CronSchedule", "text", sanScale(10000, 1000), 1000, cron, (v) => new CronSchedule(v, { timeZone: "UTC" }).next(0));

await t.run();
