// covers: integration c:src/builtins/builtin-typed-array.c -- ArrayBuffer.prototype.transferToFixedLength on hostile re
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-buffer-transfer-to-fixed-length-worst-case"), "arraybuffer", "ArrayBuffer.prototype.transferToFixedLength");
