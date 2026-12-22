// covers: integration c:src/serialize/bc_read.inc.c -- Object.preventExtensions on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-prevent-extensions-worst-case"), "object", "Object.preventExtensions");
