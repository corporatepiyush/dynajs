// covers: dyna:mathx.gammaln
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-gammaln-edges-worst-case"), X.gammaln, 1);
