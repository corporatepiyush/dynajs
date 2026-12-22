// covers: integration c:src/builtins/builtin-array.c -- Array.isArray on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-is-array-worst-case"), "array", "Array.isArray");
