// covers: integration c:src/builtins/builtin-string.c -- String.prototype.endsWith on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-ends-with-worst-case"), "string", "String.prototype.endsWith");
