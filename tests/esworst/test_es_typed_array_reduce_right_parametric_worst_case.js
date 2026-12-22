// covers: integration c:src/builtins/builtin-typed-array.c -- TypedArray.prototype.reduceRight on hostile receivers and
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-typed-array-reduce-right-worst-case"), "typedarray", "TypedArray.prototype.reduceRight");
