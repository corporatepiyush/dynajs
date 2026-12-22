// covers: contract dyna:compress.gzip dyna:compress.gunzip -- truncated, corrupted and random streams
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { hostile, bomb } from "./codec_cases.js";

const t = suite("compress-gzip-worst-case");
bomb(t, Z.gzip, Z.gunzip);
await hostile(t, "gzip", { pack: (u) => Z.gzip(u), unpack: (u, o) => Z.gunzip(u, o), comp: Z.gzip, checked: true });
