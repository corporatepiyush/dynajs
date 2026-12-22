// covers: integration c:src/serialize/bc_read.inc.c -- Reflect.preventExtensions on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reflect-prevent-extensions-worst-case"), "object", "Reflect.preventExtensions");
