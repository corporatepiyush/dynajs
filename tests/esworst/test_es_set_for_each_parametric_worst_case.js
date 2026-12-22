// covers: integration c:src/builtins/builtin-map-symbol.c -- Set.prototype.forEach on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-set-for-each-worst-case"), "collections", "Set.prototype.forEach");
