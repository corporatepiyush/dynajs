// covers: integration c:src/builtins/builtin-string.c -- String.prototype.trimStart on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-trim-start-worst-case"), "string", "String.prototype.trimStart");
