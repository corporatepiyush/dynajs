// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.copyWithin on hostile receivers and 
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-copy-within-worst-case"), "typedarray", "TypedArray.prototype.copyWithin");
