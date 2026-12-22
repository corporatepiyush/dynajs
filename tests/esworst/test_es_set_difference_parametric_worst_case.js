// covers: integration c:src/builtins/builtin-map-symbol.c -- Set.prototype.difference on hostile receivers and argument
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-set-difference-worst-case"), "collections", "Set.prototype.difference");
