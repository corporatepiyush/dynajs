// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.setFloat64 on hostile receivers and ar
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-set-float64-worst-case"), "arraybuffer", "DataView.prototype.setFloat64");
