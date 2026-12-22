// covers: integration c:src/builtins/builtin-string.c -- String.fromCodePoint on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-string-from-code-point-worst-case"), "string", "String.fromCodePoint");
