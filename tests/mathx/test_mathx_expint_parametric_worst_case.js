// covers: dyna:mathx.expint
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-expint-edges-worst-case"), X.expint, 1);
