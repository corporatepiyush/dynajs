// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.set on hostile receivers and argumen
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-set-worst-case"), "typedarray", "TypedArray.prototype.set");
