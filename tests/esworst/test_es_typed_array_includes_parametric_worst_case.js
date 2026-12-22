// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.includes on hostile receivers and ar
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-includes-worst-case"), "typedarray", "TypedArray.prototype.includes");
