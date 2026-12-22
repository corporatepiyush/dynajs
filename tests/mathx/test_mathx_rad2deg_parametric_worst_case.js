// covers: dyna:mathx.rad2deg
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-rad2deg-edges-worst-case"), X.rad2deg, 1);
