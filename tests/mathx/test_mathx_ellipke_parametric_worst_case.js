// covers: dyna:mathx.ellipke
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-ellipke-edges-worst-case"), X.ellipke, 1);
