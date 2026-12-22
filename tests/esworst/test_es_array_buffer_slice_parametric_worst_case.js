// covers: integration c:src/builtins/builtin-typed-array.c -- ArrayBuffer.prototype.slice on hostile receivers and argu
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-buffer-slice-worst-case"), "arraybuffer", "ArrayBuffer.prototype.slice");
