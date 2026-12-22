// covers: integration c:src/serialize/bc_read.inc.c -- Object.entries on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-entries-worst-case"), "object", "Object.entries");
