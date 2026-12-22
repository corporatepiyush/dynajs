// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.setUTCMonth on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-set-utc-month-worst-case"), "date", "Date.prototype.setUTCMonth");
