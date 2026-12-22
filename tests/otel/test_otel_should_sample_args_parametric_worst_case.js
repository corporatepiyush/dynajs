// covers: dyna:otel.shouldSample
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:otel";

await hostile(suite("otel-should-sample-args-worst-case"), M.shouldSample, () => ["0af7651916cd43dd8448eb211c80319c", 0.5]);
