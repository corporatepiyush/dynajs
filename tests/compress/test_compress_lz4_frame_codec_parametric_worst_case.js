// covers: contract dyna:compress.lz4Frame dyna:compress.lz4Unframe -- truncated, corrupted and random streams
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { hostile, bomb } from "./codec_cases.js";

const t = suite("compress-lz4-frame-worst-case");
bomb(t, Z.lz4Frame, Z.lz4Unframe);
await hostile(t, "lz4frame", { pack: (u) => Z.lz4Frame(u, { checksum: true }), unpack: (u, o) => Z.lz4Unframe(u, o), comp: Z.lz4Frame, checked: true });
