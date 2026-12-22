// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.reduce on hostile receivers and argu
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-reduce-worst-case"), "typedarray", "TypedArray.prototype.reduce");
