// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.entries on hostile receivers and arg
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-entries-worst-case"), "typedarray", "TypedArray.prototype.entries");
