// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.map on hostile receivers and argumen
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-map-worst-case"), "typedarray", "TypedArray.prototype.map");
