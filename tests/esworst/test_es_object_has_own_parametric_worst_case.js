// covers: integration c:src/serialize/bc_read.inc.c -- Object.hasOwn on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-has-own-worst-case"), "object", "Object.hasOwn");
