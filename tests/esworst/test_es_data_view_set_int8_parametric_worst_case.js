// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.setInt8 on hostile receivers and argum
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-set-int8-worst-case"), "arraybuffer", "DataView.prototype.setInt8");
