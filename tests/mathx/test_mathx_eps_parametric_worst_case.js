// covers: dyna:mathx.eps
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-eps-edges-worst-case"), X.eps, 1);
