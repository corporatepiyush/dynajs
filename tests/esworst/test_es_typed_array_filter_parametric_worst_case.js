// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.filter on hostile receivers and argu
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-filter-worst-case"), "typedarray", "TypedArray.prototype.filter");
