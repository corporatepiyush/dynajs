// covers: integration c:src/serialize/bc_read.inc.c -- Object.getOwnPropertyDescriptor on hostile receivers and argumen
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-get-own-property-descriptor-worst-case"), "object", "Object.getOwnPropertyDescriptor");
