// covers: dyna:mathx.polygamma
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-polygamma-edges-worst-case"), X.polygamma, 2);
