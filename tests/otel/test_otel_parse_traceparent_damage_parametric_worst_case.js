// covers: dyna:otel.parseTraceparent
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:otel";

await damaged(suite("otel-parse-traceparent-damage-worst-case"), (u) => M.parseTraceparent(u), "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01", { name: "parseTraceparent" });
