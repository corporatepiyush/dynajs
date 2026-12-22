// covers: dyna:mathx.nthroot
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-nthroot-edges-worst-case"), X.nthroot, 2);
