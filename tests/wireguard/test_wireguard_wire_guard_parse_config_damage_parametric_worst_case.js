// covers: dyna:wireguard.WireGuard.parseConfig
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:wireguard";

await damaged(suite("wireguard-wire-guard-parse-config-damage-worst-case"), (u) => M.WireGuard.parseConfig(u), "[Interface]\nPrivateKey = " + "A".repeat(43) + "=\nListenPort = 51820\nAddress = 10.0.0.1/24, fd00::1/64\nMTU = 1420\n\n[Peer]\nPublicKey = " + "B".repeat(42) + "A=\nAllowedIPs = 10.0.0.2/32\nEndpoint = [2001:db8::1]:51820\nPersistentKeepalive = 25\n# c\n", { name: "WireGuard.parseConfig" });
