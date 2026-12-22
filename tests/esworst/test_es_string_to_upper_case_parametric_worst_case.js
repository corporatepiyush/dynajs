// covers: integration c:src/builtins/builtin-string.c -- String.prototype.toUpperCase on hostile receivers and argument
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-to-upper-case-worst-case"), "string", "String.prototype.toUpperCase");
