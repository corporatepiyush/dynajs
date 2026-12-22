// covers: dyna:mathx.psi
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-psi-edges-worst-case"), X.psi, 1);
