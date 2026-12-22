// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.setUTCSeconds on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-set-utc-seconds-worst-case"), "date", "Date.prototype.setUTCSeconds");
