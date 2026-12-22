// covers: dyna:mathx.besseli
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-besseli-edges-worst-case"), X.besseli, 2);
