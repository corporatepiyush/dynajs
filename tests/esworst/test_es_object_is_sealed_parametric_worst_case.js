// covers: integration c:src/serialize/bc_read.inc.c -- Object.isSealed on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-is-sealed-worst-case"), "object", "Object.isSealed");
