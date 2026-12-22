// covers: integration c:src/builtins/builtin-map-symbol.c -- Map.prototype.forEach on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-map-for-each-worst-case"), "collections", "Map.prototype.forEach");
