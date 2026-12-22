// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.toSpliced on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-to-spliced-worst-case"), "array", "Array.prototype.toSpliced");
