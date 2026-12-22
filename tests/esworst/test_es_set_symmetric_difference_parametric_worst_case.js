// covers: integration c:src/builtins/builtin-map-symbol.c -- Set.prototype.symmetricDifference on hostile receivers and
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-set-symmetric-difference-worst-case"), "collections", "Set.prototype.symmetricDifference");
