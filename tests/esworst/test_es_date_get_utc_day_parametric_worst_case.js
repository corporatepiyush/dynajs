// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.getUTCDay on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-get-utc-day-worst-case"), "date", "Date.prototype.getUTCDay");
