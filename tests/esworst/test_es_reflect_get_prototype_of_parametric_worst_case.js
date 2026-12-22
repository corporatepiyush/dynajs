// covers: integration c:src/serialize/bc_read.inc.c -- Reflect.getPrototypeOf on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reflect-get-prototype-of-worst-case"), "object", "Reflect.getPrototypeOf");
