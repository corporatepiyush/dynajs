// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.setUTCMilliseconds on hostile receivers and argum
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-set-utc-milliseconds-worst-case"), "date", "Date.prototype.setUTCMilliseconds");
