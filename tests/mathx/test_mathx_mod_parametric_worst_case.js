// covers: dyna:mathx.mod
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-mod-edges-worst-case"), X.mod, 2);
