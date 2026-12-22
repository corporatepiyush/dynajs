// covers: dyna:otel.parseTracestate
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:otel";

await damaged(suite("otel-parse-tracestate-damage-worst-case"), (u) => M.parseTracestate(u), "congo=t61rcWkgMzE,rojo=00f067aa0ba902b7, a@b=c", { name: "parseTracestate" });
