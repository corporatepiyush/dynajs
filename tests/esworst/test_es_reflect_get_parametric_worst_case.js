// covers: integration c:src/serialize/bc_read.inc.c -- Reflect.get on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reflect-get-worst-case"), "object", "Reflect.get");
