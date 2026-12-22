// covers: dyna:mathx.bessely
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-bessely-edges-worst-case"), X.bessely, 2);
