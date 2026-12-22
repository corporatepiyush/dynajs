// covers: contract dyna:sftp.SFTPClient -- AsyncDynResource prototype, live close/dispose, and double-close
import { SFTPClient } from "dyna:sftp";
import { describeModule } from "dyna:test";
import { sftpHost, makeTree } from "./sftp_util.js";
import * as file from "dyna:file";

const m = describeModule("dyna:sftp-disposal");

m.fn("SFTPClient.AsyncDynResource", (t) => {
    t.it("exposes close, dispose, closed, Symbol.dispose, Symbol.asyncDispose and rejects invalid receivers", (a) => {
        a.expect(typeof SFTPClient.prototype.close).toBe("function");
        a.expect(typeof SFTPClient.prototype.dispose).toBe("function");
        a.expect(typeof SFTPClient.prototype[Symbol.dispose]).toBe("function");
        a.expect(typeof SFTPClient.prototype[Symbol.asyncDispose]).toBe("function");
        const desc = Object.getOwnPropertyDescriptor(SFTPClient.prototype, "closed");
        a.expect(typeof desc.get).toBe("function");
        a.expect(() => desc.get.call({})).toThrow(TypeError);
        a.expect(() => SFTPClient.prototype.dispose.call({})).toThrow(TypeError);
        a.expect(() => SFTPClient.prototype[Symbol.dispose].call({})).toThrow(TypeError);
        a.expect(() => SFTPClient.prototype[Symbol.asyncDispose].call({})).toThrow(TypeError);
        a.expect(() => new SFTPClient()).toThrow(TypeError);
    });

    t.it("supports live dispose, using, await using, immediate closed, and double close/dispose without hang", async (a) => {
        const tree = makeTree("disp");
        const host = sftpHost(tree.base, { root: tree.root });
        try {
            const c1 = await host.connect();
            a.expect(c1.sftp.closed).toBe(false);
            const p1 = c1.sftp.close();
            const p2 = c1.sftp.close();
            a.expect(p1).toBe(p2);
            c1.sftp.dispose();
            a.expect(c1.sftp.closed).toBe(true);
            await p1;
            c1.ssh.close();

            const c2 = await host.connect();
            let sref;
            {
                using s = c2.sftp;
                sref = s;
                a.expect(s.closed).toBe(false);
            }
            a.expect(sref.closed).toBe(true);
            c2.ssh.close();

            const c3 = await host.connect();
            {
                await using s = c3.sftp;
                a.expect(s.closed).toBe(false);
                sref = s;
            }
            a.expect(sref.closed).toBe(true);
            c3.ssh.close();

            const c4 = await host.connect();
            const inflight = c4.sftp.stat("/nonexistent");
            c4.sftp.dispose();
            a.expect(c4.sftp.closed).toBe(true);
            await a.rejects(inflight, Error);
            c4.ssh.close();
        } finally {
            host.close();
            try { file.remove(tree.base, { recursive: true }); } catch {}
        }
    });
});

m.run();
