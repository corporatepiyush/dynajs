// covers: integration c:src/builtins/builtin-string.c -- String.fromCharCode on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-from-char-code-worst-case"), "string", "String.fromCharCode");
