// covers: dyna:otel.histogramBucket
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:otel";

await hostile(suite("otel-histogram-bucket-args-worst-case"), M.histogramBucket, () => [5, [1, 10, 100]]);
