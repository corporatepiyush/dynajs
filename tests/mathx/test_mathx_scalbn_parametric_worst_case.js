// covers: dyna:mathx.scalbn
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-scalbn-edges-worst-case"), X.scalbn, 2);
