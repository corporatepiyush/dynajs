// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.indexOf on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-index-of-worst-case"), "array", "Array.prototype.indexOf");
