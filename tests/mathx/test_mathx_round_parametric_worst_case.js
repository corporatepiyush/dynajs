// covers: dyna:mathx.round
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-round-edges-worst-case"), X.round, 1);
