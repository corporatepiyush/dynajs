// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.fill on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-fill-worst-case"), "array", "Array.prototype.fill");
