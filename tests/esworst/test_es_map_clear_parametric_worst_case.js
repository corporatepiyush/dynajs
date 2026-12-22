// covers: integration c:src/builtins/builtin-map-symbol.c -- Map.prototype.clear on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-map-clear-worst-case"), "collections", "Map.prototype.clear");
