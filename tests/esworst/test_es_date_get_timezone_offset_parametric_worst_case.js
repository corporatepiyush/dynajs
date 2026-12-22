// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.getTimezoneOffset on hostile receivers and argume
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

// the offset is the UTC wall clock minus the local one, whatever zone the host is in; no new Date, so the extremes work
function offset(time) {
    const d = new Date(time);
    if (Number.isNaN(d.getTime())) return NaN;
    const day = d.getUTCDate() - d.getDate(), across = day > 1 ? -1 : day < -1 ? 1 : day;
    const ms = (h, m, sec, rest) => h * 3600000 + m * 60000 + sec * 1000 + rest;
    const utc = ms(d.getUTCHours(), d.getUTCMinutes(), d.getUTCSeconds(), d.getUTCMilliseconds());
    const local = ms(d.getHours(), d.getMinutes(), d.getSeconds(), d.getMilliseconds());
    return (across * 86400000 + utc - local) / 60000;
}
const hosted = (c) => c.e.replace(/^ok -?[\d.]+( \| this Date (-?\d+))/, (_, rest, time) => "ok " + offset(Number(time)) + rest);

await replay(suite("es-date-get-timezone-offset-worst-case"), "date", "Date.prototype.getTimezoneOffset", hosted);
