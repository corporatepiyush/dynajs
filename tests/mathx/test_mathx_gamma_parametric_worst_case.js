// covers: dyna:mathx.gamma
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-gamma-edges-worst-case"), X.gamma, 1);
