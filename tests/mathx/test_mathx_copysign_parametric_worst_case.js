// covers: dyna:mathx.copysign
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-copysign-edges-worst-case"), X.copysign, 2);
