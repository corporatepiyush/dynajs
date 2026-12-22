// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.getInt16 on hostile receivers and argu
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-get-int16-worst-case"), "arraybuffer", "DataView.prototype.getInt16");
