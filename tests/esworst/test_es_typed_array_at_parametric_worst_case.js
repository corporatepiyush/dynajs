// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.at on hostile receivers and argument
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-at-worst-case"), "typedarray", "TypedArray.prototype.at");
