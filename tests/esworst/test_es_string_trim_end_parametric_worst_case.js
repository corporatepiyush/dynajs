// covers: integration c:src/builtins/builtin-string.c -- String.prototype.trimEnd on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-trim-end-worst-case"), "string", "String.prototype.trimEnd");
