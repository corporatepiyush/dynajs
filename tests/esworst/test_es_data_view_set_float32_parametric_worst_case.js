// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.setFloat32 on hostile receivers and ar
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-set-float32-worst-case"), "arraybuffer", "DataView.prototype.setFloat32");
