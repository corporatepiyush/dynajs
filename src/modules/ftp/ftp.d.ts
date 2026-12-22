/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:ftp
/** dyna:ftp — FTP client and server (RFC 959, 2228, 2389, 2428, 3659, 2640, 4217): explicit/implicit FTPS, EPSV/EPRT, MLSD/MLST, REST STREAM, APPE, ABOR.
 *  Command parse, listings and file I/O run on the pool (--io-threads 0: inline); hooks, TLS records and the reactor on the JS thread; plain RETR uses sendfile. */
declare module "dyna:ftp" {
    /** FtpServer options; unknown keys throw TypeError; strings with NUL, CR, LF or lone surrogates throw TypeError. */
    interface FtpServerOptions {
        /** Bind address of the control and passive listeners; default "127.0.0.1"; "::" is dual-stack. */
        host?: string;
        /** Default 21, or 990 with tls "implicit"; 0 = ephemeral (read .port after listen()). */
        port?: number;
        /** Greeting text; default "dynajs FTP". */
        name?: string;
        /** Default "explicit" when cert is given, else "none"; AUTH TLS discards plaintext pipelined after it (RFC 4217 10.2). */
        tls?: "none" | "explicit" | "implicit";
        /** PEM file paths; required unless tls is "none" (TypeError). */
        cert?: string;
        key?: string;
        /** USER before AUTH TLS gets 530; default true with tls; TypeError with tls "none". */
        requireTls?: boolean;
        /** Transfers without PROT P get 521, PROT C gets 534; default true with tls. */
        requireProtP?: boolean;
        /** Data TLS must resume this control connection's own session (tickets carry a per-connection id), else 522; default true with tls. */
        requireSessionReuse?: boolean;
        /** Allow PORT/EPRT (default false: 502); only to the control peer's address and a port >= 1024, else 501. */
        activeMode?: boolean;
        /** Passive listener range [low, high], 1024 <= low <= high <= 65535 (RangeError); default an OS-assigned port. */
        passivePorts?: [number, number];
        /** IPv4 address announced in the PASV reply (NAT); default the control connection's local address. */
        passiveAddress?: string;
        /** Passive data connections from another address than the control peer are closed (FXP/bounce guard); default true. */
        strictDataPeer?: boolean;
        /** Required (TypeError). A throw, rejection, false or an invalid result is 530 after limits.loginDelayMs. */
        onAuth: (session: FtpSession, login: { user: string; password: string }) => FtpLogin | false | void | Promise<FtpLogin | false | void>;
        /** Runs before every command after login except QUIT, ABOR and NOOP. */
        onCommand?: (session: FtpSession, cmd: FtpCommand) => FtpVerdict | Promise<FtpVerdict>;
        limits?: FtpServerLimits;
        dyna?: {
            /** Zero-copy RETR for plain binary transfers without bandwidth limit; default true. */
            sendfile?: boolean;
        };
    }
    /** Every limit is an integer in its range (RangeError otherwise). */
    interface FtpServerLimits {
        /** Concurrent sessions, 1..100000, default 100; one more gets 421 and is closed.
         *  A session holds a 1.5 MiB transfer buffer (in nativeSize, under setNativeMemoryLimit) from a RETR/STOR until 1 s after its last transfer. */
        maxConnections?: number;
        /** Concurrent sessions per client address, 1..100000, default 8; one more gets 421. */
        maxPerIp?: number;
        /** Failed logins per session before 421 and close, 1..100, default 3. */
        maxLoginFailures?: number;
        /** Delay before input is read again after a failed login, 0..60000 ms, default 1000. */
        loginDelayMs?: number;
        /** Control idle limit, 1000..86400000 ms, default 300000; 421 then close. */
        idleTimeoutMs?: number;
        /** Data connect limit and stall limit (no 256 KiB chunk moved), 1000..3600000 ms, default 60000; 425 before connect, 426 after. */
        dataTimeoutMs?: number;
        /** Per-transfer cap in bytes/s, 0..2^40, default 0 (unlimited). */
        bandwidth?: number;
        /** Command line bound in bytes, 512..65536, default 8192; longer lines get 500. */
        lineBytes?: number;
        /** LIST/NLST/MLSD output bound in bytes, 4096..2^30, default 16 MiB; larger listings get 451. */
        listBytes?: number;
    }
    /** root: absolute directory path, the user's "/"; symlinks are never followed and ".." above it is 550.
     *  perms: letters of "elradfmw" (enter, list, read, append, delete, rename, mkdir, write); default "elr"; another letter fails the login. */
    interface FtpLogin {
        root: string;
        perms?: string;
    }
    /** command: upper-case verb; path: the resolved virtual path for path-taking verbs, else null. */
    interface FtpCommand {
        command: string;
        argument: string | null;
        path: string | null;
    }
    /** undefined/true allow; false is 550; {code 400..599, message} replies that; a throw, rejection or invalid verdict is 451. */
    type FtpVerdict = void | boolean | { code: number; message: string };
    /** One control connection; the same object is passed to every hook of the session. */
    interface FtpSession {
        id: number;
        remoteAddress: string;
        remotePort: number;
        tls: boolean;
        /** Set after a successful login, from the first onCommand on. */
        user: string | null;
    }
    interface FtpServerStats {
        connections: number;
        sessions: number;
        /** Connections refused by maxConnections or maxPerIp, plus data connections from a foreign address. */
        refused: number;
        logins: number;
        loginFailures: number;
        /** Hook throws, rejections and invalid results. */
        hookErrors: number;
        filesIn: number;
        filesOut: number;
        bytesIn: number;
        bytesOut: number;
        jobs: number;
    }
    /** FTP server; one pool job per command batch, one per transfer chunk (256 KiB). */
    class FtpServer implements DynResource {
        constructor(opts: FtpServerOptions);
        /** Binds and accepts; returns the port; throws InternalError when the bind fails, TypeError when called twice. */
        listen(): number;
        readonly port: number;
        stats(): FtpServerStats;
        /** Stops accepting; open sessions get 421 and are closed, transfers are cut. */
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
    /** FtpClient options; unknown keys throw TypeError; strings with NUL, CR, LF or lone surrogates are refused. */
    interface FtpClientOptions {
        host: string;
        /** Default 21, or 990 with tls "implicit". */
        port?: number;
        /** Default "anonymous" with password "anonymous@". */
        user?: string;
        password?: string;
        /** Default "explicit" (AUTH TLS, PROT P): a refusing server fails, never plaintext; "none" must be asked for. */
        tls?: "explicit" | "implicit" | "none";
        /** PEM CA file (default: system roots); servername sets SNI and the checked name (default host). */
        ca?: string;
        servername?: string;
        /** Limit for connect, each reply and each stalled transfer read or write, 1..3600000 ms, default 30000. */
        timeoutMs?: number;
        /** listBytes 1024..2^30, default 16 MiB; downloadBytes caps download(), 0..2^32, default 256 MiB. */
        limits?: { listBytes?: number; downloadBytes?: number };
    }
    interface FtpEntry {
        /** UTF-8 (lossy); list() names never contain "/"; stat() gives the server's pathname. */
        name: string;
        type?: "file" | "dir" | "link" | "other";
        size?: number;
        /** Milliseconds since the epoch. */
        modified?: number;
        mode?: number;
        perm?: string;
    }
    /** Rejections carry code FTP_REPLY/AUTH/CONNECTION/TLS/TIMEOUT/PROTOCOL/CLOSED/LIMIT/LOCAL/STATE and replyCode. */
    type FtpClientError = Error & { code: string; replyCode?: number };
    /** Runs on I/O threads, one call at a time in call order (--io-threads 0: calls block the event loop).
     *  A transport, TLS, timeout or data-channel failure closes it; a server 4xx/5xx reply only rejects. */
    class FtpClient implements DynResource {
        constructor(opts: FtpClientOptions);
        /** Dials, verifies the certificate, logs in and sets TYPE I; any failure here closes the client. */
        connect(): Promise<void>;
        /** MLSD (RFC 3659); "." and ".." are dropped. */
        list(path?: string): Promise<FtpEntry[]>;
        /** MLST. */
        stat(path: string): Promise<FtpEntry>;
        size(path: string): Promise<number>;
        pwd(): Promise<string>;
        cd(path: string): Promise<void>;
        mkdir(path: string): Promise<void>;
        rmdir(path: string): Promise<void>;
        remove(path: string): Promise<void>;
        rename(from: string, to: string): Promise<void>;
        /** Resolves the bytes from offset (REST); a TLS data stream that ends without close_notify rejects. */
        download(path: string, opts?: { offset?: number }): Promise<Uint8Array>;
        /** Writes the local file; resume continues at its size (REST). Resolves the bytes received. */
        downloadFile(remote: string, local: string, opts?: { resume?: boolean }): Promise<number>;
        /** STOR; offset sends REST first, append uses APPE. Resolves the bytes sent. */
        upload(path: string, data: BufferSource, opts?: { offset?: number; append?: boolean }): Promise<number>;
        /** Streams a local file; resume asks SIZE and appends the rest (APPE). */
        uploadFile(local: string, remote: string, opts?: { resume?: boolean }): Promise<number>;
        /** QUIT after the queued calls, then the connection closes. */
        quit(): Promise<void>;
        /** Immediate: pending calls reject FTP_CLOSED and the sockets close. */
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
