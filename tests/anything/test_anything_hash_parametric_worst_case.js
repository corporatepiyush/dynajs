// covers: contract dyna:hash.* -- every export with hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { sweep } from "./sweep.js";

await sweep(suite("anything-hash-worst-case"), "hash");
