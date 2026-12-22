// covers: integration c:src/builtins/builtin-string.c -- String.prototype.codePointAt on hostile receivers and argument
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-code-point-at-worst-case"), "string", "String.prototype.codePointAt");
