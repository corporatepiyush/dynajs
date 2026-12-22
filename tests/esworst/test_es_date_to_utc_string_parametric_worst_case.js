// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.toUTCString on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-to-utc-string-worst-case"), "date", "Date.prototype.toUTCString");
