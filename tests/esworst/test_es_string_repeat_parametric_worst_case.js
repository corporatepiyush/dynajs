// covers: integration c:src/builtins/builtin-string.c -- String.prototype.repeat on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-repeat-worst-case"), "string", "String.prototype.repeat");
