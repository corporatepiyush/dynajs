// covers: contract dyna:uuid.* -- every export with hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { sweep } from "./sweep.js";

await sweep(suite("anything-uuid-worst-case"), "uuid");
