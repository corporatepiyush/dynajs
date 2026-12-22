// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.sort on hostile receivers and argume
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-sort-worst-case"), "typedarray", "TypedArray.prototype.sort");
