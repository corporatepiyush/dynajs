// covers: dyna:mathx.deg2rad
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-deg2rad-edges-worst-case"), X.deg2rad, 1);
