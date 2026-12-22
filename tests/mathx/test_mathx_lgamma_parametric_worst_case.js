// covers: dyna:mathx.lgamma
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-lgamma-edges-worst-case"), X.lgamma, 1);
