// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.every on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-every-worst-case"), "array", "Array.prototype.every");
