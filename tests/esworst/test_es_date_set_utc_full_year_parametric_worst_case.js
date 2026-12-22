// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.setUTCFullYear on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-set-utc-full-year-worst-case"), "date", "Date.prototype.setUTCFullYear");
