// covers: integration c:src/dyna-arg.c -- the global built-ins with hostile arguments, part 6 of 16
import { suite } from "../lib/kit.js";
import { sweep } from "./sweep.js";

await sweep(suite("anything-global-6-worst-case"), "global", 5, 16);
