// covers: integration c:src/builtins/builtin-map-symbol.c -- Set.prototype.has on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-set-has-worst-case"), "collections", "Set.prototype.has");
