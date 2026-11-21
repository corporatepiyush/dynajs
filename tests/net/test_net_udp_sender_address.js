// covers: dyna:net.UDPSocket
// message(data, from): from.address and from.port are the sender's own, for an IPv4 and an IPv6 socket
// (the receive path copies the peer sockaddr into a typed local before reading either field).
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_net_udp_sender_address");
import { UDPSocket } from "dyna:net";
import * as sys from "dyna:sys";
import { readOrNull } from "../lib/sysio.js";

let pass = 0, fail = 0;
const eq = (a, b, m) => { if (a === b) pass++; else { fail++; print("FAIL: " + m + " -- got " + JSON.stringify(a) + ", want " + JSON.stringify(b)); } };

function recvOne(sock) {
    return new Promise((resolve) => {
        const t = setTimeout(() => resolve(null), 3000);
        sock.start({ message: (data, from) => { clearTimeout(t); resolve(from); } });
    });
}

async function roundTrip(host, tag) {
    const rx = new UDPSocket({ port: 0, host }), tx = new UDPSocket({ port: 0, host });
    const got = recvOne(rx);
    eq(tx.send("ping", host, rx.port), 4, tag + ": send");
    const from = await got;
    eq(from && from.address, host, tag + ": from.address is the sender's address");
    eq(from && from.port, tx.port, tag + ": from.port is the sender's port");
    const back = recvOne(tx);
    if (from) rx.send("pong", from.address, from.port);
    const r = await back;
    eq(r && r.port, rx.port, tag + ": replying to from reaches the sender, and its port is the receiver's");
    rx.close();
    tx.close();
}

await __kitS.section("ipv4 sender address and port", () => roundTrip("127.0.0.1", "ipv4"));

const if6 = readOrNull("/proc/net/if_inet6");
if (if6 === null || /\slo\s*$/m.test(if6))
    await __kitS.section("ipv6 sender address and port", () => roundTrip("::1", "ipv6"));

__kitS.end();
print("test_net_udp_sender_address: " + pass + " passed, " + fail + " failed");
if (fail) sys.exit(1);
