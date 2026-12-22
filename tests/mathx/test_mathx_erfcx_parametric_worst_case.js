// covers: dyna:mathx.erfcx
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-erfcx-edges-worst-case"), X.erfcx, 1);
