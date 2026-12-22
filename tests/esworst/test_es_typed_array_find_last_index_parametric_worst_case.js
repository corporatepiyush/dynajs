// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.findLastIndex on hostile receivers a
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-find-last-index-worst-case"), "typedarray", "TypedArray.prototype.findLastIndex");
