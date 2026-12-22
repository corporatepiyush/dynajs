// covers: integration c:src/builtins/builtin-string.c -- String.prototype.isWellFormed on hostile receivers and argumen
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-is-well-formed-worst-case"), "string", "String.prototype.isWellFormed");
