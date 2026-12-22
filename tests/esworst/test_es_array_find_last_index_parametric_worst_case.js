// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.findLastIndex on hostile receivers and argument
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-find-last-index-worst-case"), "array", "Array.prototype.findLastIndex");
