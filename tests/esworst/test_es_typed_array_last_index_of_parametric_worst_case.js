// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.lastIndexOf on hostile receivers and
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-last-index-of-worst-case"), "typedarray", "TypedArray.prototype.lastIndexOf");
