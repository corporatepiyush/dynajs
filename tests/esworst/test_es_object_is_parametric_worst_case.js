// covers: integration c:src/serialize/bc_read.inc.c -- Object.is on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-is-worst-case"), "object", "Object.is");
