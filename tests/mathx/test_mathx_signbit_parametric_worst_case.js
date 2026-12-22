// covers: dyna:mathx.signbit
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-signbit-edges-worst-case"), X.signbit, 1);
