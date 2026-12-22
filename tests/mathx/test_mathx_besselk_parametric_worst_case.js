// covers: dyna:mathx.besselk
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-besselk-edges-worst-case"), X.besselk, 2);
