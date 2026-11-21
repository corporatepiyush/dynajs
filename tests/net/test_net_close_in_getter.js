// covers: dyna:net.TCPServer
// test_net_close_in_getter.js -- a FrameDecoder that only the decoder option getter holds is referenced before it is released.
import { TCPServer, FixedLengthDecoder } from "dyna:net";
import { suite } from "../lib/kit.js";

const t = suite("test_net_close_in_getter");

t.test("TCPServer: a decoder returned fresh by the option getter", (a) => {
    for (let i = 0; i < 16; i++) {
        const s = new TCPServer({ port: 0, get decoder() { return FixedLengthDecoder(4 + i); } });
        s.close();
    }
    a.ok(true);
});

await t.run();
