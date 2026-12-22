// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.setUint16 on hostile receivers and arg
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-set-uint16-worst-case"), "arraybuffer", "DataView.prototype.setUint16");
