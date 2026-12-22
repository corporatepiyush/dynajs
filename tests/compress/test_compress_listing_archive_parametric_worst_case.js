// covers: contract dyna:compress.tarList dyna:compress.zipList -- non-byte input
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { listing } from "./codec_cases.js";

await listing(suite("compress-listing-worst-case"), [Z.tarList, Z.zipList]);
