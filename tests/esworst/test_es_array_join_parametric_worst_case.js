// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.join on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-join-worst-case"), "array", "Array.prototype.join");
