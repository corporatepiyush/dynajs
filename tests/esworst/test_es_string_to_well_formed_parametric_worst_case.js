// covers: integration c:src/builtins/builtin-string.c -- String.prototype.toWellFormed on hostile receivers and argumen
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-to-well-formed-worst-case"), "string", "String.prototype.toWellFormed");
