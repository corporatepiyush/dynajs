// covers: integration c:src/builtins/builtin-map-symbol.c -- Set.prototype.intersection on hostile receivers and argume
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-set-intersection-worst-case"), "collections", "Set.prototype.intersection");
