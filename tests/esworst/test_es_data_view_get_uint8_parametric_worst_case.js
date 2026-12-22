// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.getUint8 on hostile receivers and argu
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-get-uint8-worst-case"), "arraybuffer", "DataView.prototype.getUint8");
