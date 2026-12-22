// covers: contract dyna:grpc.GrpcReadableStream dyna:grpc.GrpcWritableCall dyna:grpc.GrpcBidiStream -- DynResource disposal contracts
import { GrpcReadableStream, GrpcWritableCall, GrpcBidiStream, GrpcServer, GrpcClient } from "dyna:grpc";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:grpc-stream-disposal");

m.fn("GrpcStreams.DynResource", (t) => {
    t.it("supports close, dispose, closed, using, await using, half-close, and cross-class checks", async (a) => {
        for (const Cls of [GrpcReadableStream, GrpcWritableCall, GrpcBidiStream]) {
            a.expect(typeof Cls.prototype.close).toBe("function");
            a.expect(typeof Cls.prototype.dispose).toBe("function");
            a.expect(typeof Cls.prototype[Symbol.dispose]).toBe("function");
            a.expect(typeof Cls.prototype[Symbol.asyncDispose]).toBe("function");
            const desc = Object.getOwnPropertyDescriptor(Cls.prototype, "closed");
            a.expect(typeof desc.get).toBe("function");
            a.expect(() => desc.get.call({})).toThrow(TypeError);
            a.expect(() => Cls.prototype.dispose.call({})).toThrow(TypeError);
            a.expect(() => Cls.prototype[Symbol.dispose].call({})).toThrow(TypeError);
            a.expect(() => Cls.prototype[Symbol.asyncDispose].call({})).toThrow(TypeError);
        }

        const srv = new GrpcServer();
        srv.register("/svc.Echo/ServerStream", "serverStream", async () => {});
        srv.register("/svc.Echo/ClientStream", "clientStream", async () => new Uint8Array(0));
        srv.register("/svc.Echo/Bidi", "bidiStream", async () => {});
        await srv.listen(0);
        const cli = new GrpcClient(`127.0.0.1:${srv.port}`);
        try {
            let rsRef;
            {
                using rs = cli.serverStream("/svc.Echo/ServerStream", new Uint8Array(0));
                rsRef = rs;
                a.expect(rs.closed).toBe(false);
                a.expect(() => GrpcWritableCall.prototype.dispose.call(rs)).toThrow(TypeError);
            }
            a.expect(rsRef.closed).toBe(true);

            let wcRef;
            {
                await using wc = cli.clientStream("/svc.Echo/ClientStream");
                wcRef = wc;
                a.expect(wc.closed).toBe(false);
                a.expect(() => GrpcBidiStream.prototype.dispose.call(wc)).toThrow(TypeError);
                const endP = wc.end();
                a.expect(wc.closed).toBe(false);
                endP.catch(() => {});
            }
            a.expect(wcRef.closed).toBe(true);

            let bdRef;
            {
                using bd = cli.bidiStream("/svc.Echo/Bidi");
                bdRef = bd;
                a.expect(bd.closed).toBe(false);
                a.expect(() => GrpcReadableStream.prototype.dispose.call(bd)).toThrow(TypeError);
                bd.end();
                a.expect(bd.closed).toBe(false);
                const np = bd.next();
                bd.dispose();
                bd.dispose();
                a.expect(bd.closed).toBe(true);
                await a.rejects(np, Error);
            }
            a.expect(bdRef.closed).toBe(true);
            await bdRef[Symbol.asyncDispose]();

            const orphan = cli.serverStream("/svc.Echo/ServerStream", new Uint8Array(0));
            cli.close();
            a.expect(orphan.closed).toBe(true);
            orphan.dispose();
        } finally {
            cli.close();
            srv.close();
        }
    });
});

m.run();
