// covers: integration c:src/builtins/builtin-typed-array.c -- ArrayBuffer.prototype.resize on hostile receivers and arg
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-buffer-resize-worst-case"), "arraybuffer", "ArrayBuffer.prototype.resize");
