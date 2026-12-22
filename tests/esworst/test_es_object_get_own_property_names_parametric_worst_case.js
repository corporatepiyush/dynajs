// covers: integration c:src/serialize/bc_read.inc.c -- Object.getOwnPropertyNames on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-get-own-property-names-worst-case"), "object", "Object.getOwnPropertyNames");
