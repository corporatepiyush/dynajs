// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.findLast on hostile receivers and ar
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-find-last-worst-case"), "typedarray", "TypedArray.prototype.findLast");
