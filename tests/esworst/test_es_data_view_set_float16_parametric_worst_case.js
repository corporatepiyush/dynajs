// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.setFloat16 on hostile receivers and ar
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-set-float16-worst-case"), "arraybuffer", "DataView.prototype.setFloat16");
