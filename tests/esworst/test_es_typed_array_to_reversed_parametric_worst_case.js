// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.toReversed on hostile receivers and 
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-to-reversed-worst-case"), "typedarray", "TypedArray.prototype.toReversed");
