// covers: integration c:src/builtins/builtin-string.c -- String.prototype.charAt on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-char-at-worst-case"), "string", "String.prototype.charAt");
