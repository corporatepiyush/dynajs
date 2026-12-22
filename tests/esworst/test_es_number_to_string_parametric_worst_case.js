// covers: integration c:src/builtins/builtin-number.c -- Number.prototype.toString on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-number-to-string-worst-case"), "number", "Number.prototype.toString");
