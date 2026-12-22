// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.getInt8 on hostile receivers and argum
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-get-int8-worst-case"), "arraybuffer", "DataView.prototype.getInt8");
