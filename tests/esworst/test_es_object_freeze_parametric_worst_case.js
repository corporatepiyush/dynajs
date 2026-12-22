// covers: integration c:src/serialize/bc_read.inc.c -- Object.freeze on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-freeze-worst-case"), "object", "Object.freeze");
