// covers: integration c:src/builtins/builtin-map-symbol.c -- Set.prototype.union on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-set-union-worst-case"), "collections", "Set.prototype.union");
