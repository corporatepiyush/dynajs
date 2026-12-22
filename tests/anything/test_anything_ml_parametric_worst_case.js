// covers: contract dyna:ml.* -- every export with hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { sweep } from "./sweep.js";

await sweep(suite("anything-ml-worst-case"), "ml");
