// covers: integration c:src/builtins/builtin-typed-array.c -- DataView.prototype.setBigInt64 on hostile receivers and a
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-data-view-set-big-int64-worst-case"), "arraybuffer", "DataView.prototype.setBigInt64");
