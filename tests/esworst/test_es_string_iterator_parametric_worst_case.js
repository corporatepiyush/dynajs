// covers: integration c:src/builtins/builtin-string.c -- String.prototype.@@iterator on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-iterator-worst-case"), "string", "String.prototype.@@iterator");
