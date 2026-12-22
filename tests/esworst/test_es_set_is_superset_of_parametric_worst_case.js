// covers: integration c:src/builtins/builtin-map-symbol.c -- Set.prototype.isSupersetOf on hostile receivers and argume
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-set-is-superset-of-worst-case"), "collections", "Set.prototype.isSupersetOf");
