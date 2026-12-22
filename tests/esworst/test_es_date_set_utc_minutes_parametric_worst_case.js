// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.setUTCMinutes on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-set-utc-minutes-worst-case"), "date", "Date.prototype.setUTCMinutes");
