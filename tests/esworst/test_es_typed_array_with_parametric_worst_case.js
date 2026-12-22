// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.with on hostile receivers and argume
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-with-worst-case"), "typedarray", "TypedArray.prototype.with");
