// covers: dyna:mathx.idivide
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-idivide-edges-worst-case"), X.idivide, 2);
