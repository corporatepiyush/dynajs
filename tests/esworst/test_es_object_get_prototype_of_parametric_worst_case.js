// covers: integration c:src/serialize/bc_read.inc.c -- Object.getPrototypeOf on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-get-prototype-of-worst-case"), "object", "Object.getPrototypeOf");
