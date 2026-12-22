// covers: dyna:otel.formatTraceparent
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:otel";

await hostile(suite("otel-format-traceparent-args-worst-case"), M.formatTraceparent, () => [{ traceId: "0af7651916cd43dd8448eb211c80319c", spanId: "b7ad6b7169203331", traceFlags: 1 }]);
