// covers: integration c:src/serialize/bc_read.inc.c -- Object.create on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-create-worst-case"), "object", "Object.create");
