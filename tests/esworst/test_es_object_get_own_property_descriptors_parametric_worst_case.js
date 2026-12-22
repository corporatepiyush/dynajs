// covers: integration c:src/serialize/bc_read.inc.c -- Object.getOwnPropertyDescriptors on hostile receivers and argume
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-object-get-own-property-descriptors-worst-case"), "object", "Object.getOwnPropertyDescriptors");
