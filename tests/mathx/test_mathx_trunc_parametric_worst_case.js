// covers: dyna:mathx.trunc
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-trunc-edges-worst-case"), X.trunc, 1);
