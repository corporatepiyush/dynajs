// covers: integration c:src/builtins/builtin-string.c -- String.prototype.substr on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-substr-worst-case"), "string", "String.prototype.substr");
