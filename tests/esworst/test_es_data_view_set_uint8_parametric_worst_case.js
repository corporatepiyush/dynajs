// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.setUint8 on hostile receivers and argu
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-set-uint8-worst-case"), "arraybuffer", "DataView.prototype.setUint8");
