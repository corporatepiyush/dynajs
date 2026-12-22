// covers: integration c:src/builtins/builtin-typed-array.c -- ArrayBuffer.prototype.transfer on hostile receivers and a
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-buffer-transfer-worst-case"), "arraybuffer", "ArrayBuffer.prototype.transfer");
