// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.reverse on hostile receivers and arg
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-reverse-worst-case"), "typedarray", "TypedArray.prototype.reverse");
