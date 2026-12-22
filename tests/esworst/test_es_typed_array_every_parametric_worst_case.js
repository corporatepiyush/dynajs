// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.every on hostile receivers and argum
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-every-worst-case"), "typedarray", "TypedArray.prototype.every");
