// covers: contract dyna:hash.md5 dyna:hash.md5Hex -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { fixed } from "./digest_cases.js";

await fixed(suite("hash-md5-parametric"), "md5", H.md5, H.md5Hex);
