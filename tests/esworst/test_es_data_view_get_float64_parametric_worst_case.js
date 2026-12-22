// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.getFloat64 on hostile receivers and ar
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-get-float64-worst-case"), "arraybuffer", "DataView.prototype.getFloat64");
