// covers: dyna:mathx.fix
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-fix-edges-worst-case"), X.fix, 1);
