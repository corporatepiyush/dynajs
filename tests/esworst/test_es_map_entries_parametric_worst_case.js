// covers: integration c:src/builtins/builtin-map-symbol.c -- Map.prototype.entries on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-map-entries-worst-case"), "collections", "Map.prototype.entries");
