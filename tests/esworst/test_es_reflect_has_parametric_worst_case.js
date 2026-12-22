// covers: integration c:src/serialize/bc_read.inc.c -- Reflect.has on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reflect-has-worst-case"), "object", "Reflect.has");
