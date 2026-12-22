// covers: integration c:src/builtins/builtin-map-symbol.c -- Map.groupBy on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-map-group-by-worst-case"), "collections", "Map.groupBy");
