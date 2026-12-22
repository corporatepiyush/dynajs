// covers: dyna:mathx.pow2
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-pow2-edges-worst-case"), X.pow2, 1);
