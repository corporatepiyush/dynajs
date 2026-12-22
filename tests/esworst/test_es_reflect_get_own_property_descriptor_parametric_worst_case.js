// covers: integration c:src/serialize/bc_read.inc.c -- Reflect.getOwnPropertyDescriptor on hostile receivers and argume
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reflect-get-own-property-descriptor-worst-case"), "object", "Reflect.getOwnPropertyDescriptor");
