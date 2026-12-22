// covers: integration c:src/serialize/bc_read.inc.c -- Reflect.defineProperty on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reflect-define-property-worst-case"), "object", "Reflect.defineProperty");
