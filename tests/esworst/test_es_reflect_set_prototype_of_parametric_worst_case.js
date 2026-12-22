// covers: integration c:src/serialize/bc_read.inc.c -- Reflect.setPrototypeOf on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reflect-set-prototype-of-worst-case"), "object", "Reflect.setPrototypeOf");
