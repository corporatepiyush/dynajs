// covers: integration c:src/builtins/builtin-string.c -- String.prototype.indexOf on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-index-of-worst-case"), "string", "String.prototype.indexOf");
