// covers: integration c:src/builtins/builtin-map-symbol.c -- Map.prototype.set on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-map-set-worst-case"), "collections", "Map.prototype.set");
