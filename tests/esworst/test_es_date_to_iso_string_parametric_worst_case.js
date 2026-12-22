// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.toISOString on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-to-iso-string-worst-case"), "date", "Date.prototype.toISOString");
