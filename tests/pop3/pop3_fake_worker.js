// pop3_fake_worker.js -- fakePop3 on its own thread for the reply-then-close race: on the scripted verb it raises flag 1, waits for
// the client thread to block (flag 2), sends the reply and closes (flag 3), so the reply record and the close arrive together.
import { fakePop3 } from "./pop3_fake.js";

let f = null;
Worker.parent.onmessage = (m) => {
    const d = m.data;
    if (d.stop) {
        const committed = f ? f.st.committed : null;
        if (f) f.close();
        Worker.parent.postMessage({ committed });
        Worker.parent.onmessage = null;
        return;
    }
    const flag = new Int32Array(d.sab);
    const spin = (want) => { const t = Date.now() + 5000; while (Atomics.load(flag, 0) !== want && Date.now() < t); };
    f = fakePop3({
        caps: ["SASL PLAIN"],
        tls: { cert: d.cert, key: d.key },
        on: (cmd, x) => {
            if (cmd.verb !== d.verb) return undefined;
            if (cmd.verb === "QUIT") { x.st.committed = [...x.st.dele]; x.st.dele.clear(); }
            Atomics.store(flag, 0, 1);
            spin(2);
            x.send(d.reply);
            x.close();
            Atomics.store(flag, 0, 3);
            return null;
        },
    });
    Worker.parent.postMessage({ port: f.port });
};
