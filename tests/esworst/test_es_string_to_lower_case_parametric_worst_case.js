// covers: integration c:src/builtins/builtin-string.c -- String.prototype.toLowerCase on hostile receivers and argument
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-to-lower-case-worst-case"), "string", "String.prototype.toLowerCase");
