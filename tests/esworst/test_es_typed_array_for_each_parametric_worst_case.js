// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.forEach on hostile receivers and arg
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-for-each-worst-case"), "typedarray", "TypedArray.prototype.forEach");
