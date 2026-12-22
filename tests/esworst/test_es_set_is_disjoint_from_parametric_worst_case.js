// covers: integration c:src/builtins/builtin-map-symbol.c -- Set.prototype.isDisjointFrom on hostile receivers and argu
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-set-is-disjoint-from-worst-case"), "collections", "Set.prototype.isDisjointFrom");
