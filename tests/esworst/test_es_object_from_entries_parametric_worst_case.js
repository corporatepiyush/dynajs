// covers: integration c:src/serialize/bc_read.inc.c -- Object.fromEntries on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-from-entries-worst-case"), "object", "Object.fromEntries");
