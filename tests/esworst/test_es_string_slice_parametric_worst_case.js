// covers: integration c:src/builtins/builtin-string.c -- String.prototype.slice on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-slice-worst-case"), "string", "String.prototype.slice");
