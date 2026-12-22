// covers: dyna:mathx.erf
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-erf-edges-worst-case"), X.erf, 1);
