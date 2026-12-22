// covers: dyna:otel.formatTracestate
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:otel";

await hostile(suite("otel-format-tracestate-args-worst-case"), M.formatTracestate, () => [[["a", "1"], ["b@c", "2"]]]);
