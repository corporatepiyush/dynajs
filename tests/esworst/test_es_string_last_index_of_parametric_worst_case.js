// covers: integration c:src/builtins/builtin-string.c -- String.prototype.lastIndexOf on hostile receivers and argument
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-last-index-of-worst-case"), "string", "String.prototype.lastIndexOf");
