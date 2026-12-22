// covers: contract dyna:hash.crc32c -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { checksum } from "./digest_cases.js";

await checksum(suite("hash-crc32c-parametric"), "crc32c", H.crc32c);
