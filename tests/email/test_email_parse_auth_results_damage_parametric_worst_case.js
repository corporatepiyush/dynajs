// covers: dyna:email.parseAuthResults
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:email";

await damaged(suite("email-parse-auth-results-damage-worst-case"), (u) => M.parseAuthResults(u), "mx.test; spf=pass smtp.mailfrom=a@b.test; dkim=fail (bad) header.d=b.test; dmarc=none", { name: "parseAuthResults" });
