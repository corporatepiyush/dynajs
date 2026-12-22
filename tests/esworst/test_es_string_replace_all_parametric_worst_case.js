// covers: integration c:src/builtins/builtin-string.c -- String.prototype.replaceAll on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-replace-all-worst-case"), "string", "String.prototype.replaceAll");
