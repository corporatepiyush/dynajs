// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.getBigUint64 on hostile receivers and 
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-get-big-uint64-worst-case"), "arraybuffer", "DataView.prototype.getBigUint64");
