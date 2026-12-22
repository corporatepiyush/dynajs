// covers: dyna:mathx.erfcinv
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-erfcinv-edges-worst-case"), X.erfcinv, 1);
