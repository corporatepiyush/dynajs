// covers: dyna:mathx.ellipj
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-ellipj-edges-worst-case"), X.ellipj, 2);
