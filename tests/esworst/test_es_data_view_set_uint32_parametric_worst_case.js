// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.setUint32 on hostile receivers and arg
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-set-uint32-worst-case"), "arraybuffer", "DataView.prototype.setUint32");
