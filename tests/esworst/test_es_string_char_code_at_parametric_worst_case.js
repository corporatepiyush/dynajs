// covers: integration c:src/builtins/builtin-string.c -- String.prototype.charCodeAt on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-char-code-at-worst-case"), "string", "String.prototype.charCodeAt");
