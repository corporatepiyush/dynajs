// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.findIndex on hostile receivers and a
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-find-index-worst-case"), "typedarray", "TypedArray.prototype.findIndex");
