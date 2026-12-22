// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.values on hostile receivers and argu
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-values-worst-case"), "typedarray", "TypedArray.prototype.values");
