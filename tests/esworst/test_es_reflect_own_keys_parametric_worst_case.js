// covers: integration c:src/serialize/bc_read.inc.c -- Reflect.ownKeys on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reflect-own-keys-worst-case"), "object", "Reflect.ownKeys");
