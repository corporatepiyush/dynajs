// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.setBigUint64 on hostile receivers and 
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-set-big-uint64-worst-case"), "arraybuffer", "DataView.prototype.setBigUint64");
