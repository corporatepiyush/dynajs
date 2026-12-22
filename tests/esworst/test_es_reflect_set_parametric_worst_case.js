// covers: integration c:src/serialize/bc_read.inc.c -- Reflect.set on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reflect-set-worst-case"), "object", "Reflect.set");
