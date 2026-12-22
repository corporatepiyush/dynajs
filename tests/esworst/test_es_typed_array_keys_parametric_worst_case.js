// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.keys on hostile receivers and argume
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-keys-worst-case"), "typedarray", "TypedArray.prototype.keys");
