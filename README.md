# DynaJS

A lightweight, secure, fast and embeddable JavaScript runtime: more than 95% C17 at the core, less than 5% JavaScript as the API layer.

DynaJS is a **single-binary, batteries-included JavaScript runtime** built for developers, systems teams, and AI coding agents who want modern JS ergonomics with C17 performance, flat memory, and zero `node_modules` sprawl.

### Why adopt DynaJS

- **One binary, zero `node_modules`.** Replace dozens of fragile npm packages with audited, native C17 modules for HTTP, gRPC, WebSockets, SQLite, PostgreSQL, MySQL, Redis, S3, SSH/SFTP, WireGuard, Mesh, SMTP/IMAP/POP3/MIME/DKIM, PDF/SVG/Canvas/Image/Audio, DataFrames, Parquet/Arrow, full-text & vector search, ML, isolated JS realms (`dyna:vm`), C FFI (`dyna:ffi`), lexer/PEG parsing (`dyna:lexparse`), and TUIs.
- **Instant startup and predictable memory.** Strictly **no JIT** means zero warm-up latency, no deopt cliffs, no hidden JIT code-cache blowups, and flat, measured RSS (tracked in bytes/entry from `64 B` to `4 MiB` workloads). Ideal for CLIs, serverless/edge workers, embedded devices, and long-running daemons.
- **46 in-memory or disk-backed native data structures (`dyna:mmapds`).** B-trees, ordered/sorted maps, R*-trees, BKD/k-d trees, roaring bitmaps, inverted indexes, graphs, syntax trees, LRU caches, heaps, tries, and sketches share a partitioned `mmap` engine (`16 KiB`–`16 MiB` partitions in `16 MiB` slabs, per-instance `meta.mds` with CRC32C verification, bounded resident-memory LRU eviction via `maxResidentBytes` for datasets far larger than RAM, and explicit `persist()`).
- **Built for humans and AI coding agents.** One generated file — [`dynajs.d.ts`](dynajs.d.ts) — defines every module, global, and prototype extension and is CI-checked against the C code. Drop it into your IDE or hand it to an agent for immediate, accurate code generation.
- **Native speed for everyday JS.** ~300 non-enumerable native methods on `Array`, `String`, `Number`, `Object`, `Date`, `RegExp`, and `Iterator` replace Lodash/Ramda at C speed (`--no-prototypes` disables them). Hand collections and streams to C instead of writing hot JS loops.
- **From shell one-liners to production services.** Supports modern ES modules, top-level `await`, WHATWG `--import-map`, SHA-256 `--lockfile`, single-binary `dynajs compile`, and Perl/Awk-style `-ne`, `-pe`, `-a`, and atomic `--in-place` file editing.
- **Deterministic resource cleanup.** Native handles (sockets, servers, databases, files, data structures, canvases, terminals, VM realms) implement `close()` and `Symbol.dispose` / `Symbol.asyncDispose` so `using` releases OS resources immediately without waiting for GC.
- **Real-world workloads out of the box:**
  - *CLIs, systems & interactive TUIs* (`dyna:args`, `dyna:term`, `dyna:pty`, `dyna:file`, `dyna:config`, `dyna:ffi`, `dyna:vm`)
  - *Network services, mail & tunnels* (`dyna:http`, `dyna:grpc`, `dyna:net`, `dyna:dns`, `dyna:proxy`, `dyna:ssh`, `dyna:wireguard`, `dyna:mesh`, `dyna:webrtc`, `dyna:smtp`, `dyna:imap`, `dyna:email`)
  - *Local-first storage, indexing & parsing* (`dyna:sqlite`, `dyna:kv`, `dyna:docdb`, `dyna:fts`, `dyna:vec`, `dyna:mmapds`, `dyna:lexparse`, `dyna:jobqueue`)
  - *Data, ML & media pipelines* (`dyna:dataframe`, `dyna:parquet`, `dyna:arrow`, `dyna:csv`, `dyna:ml`, `dyna:nn`, `dyna:transformer`, `dyna:image`, `dyna:audio`, `dyna:canvas`, `dyna:svg`, `dyna:pdf`)
  - *Automation & observability* (`dyna:llm`, `dyna:scrape`, `dyna:cron`, `dyna:log`, `dyna:metrics`, `dyna:otel`, `dyna:bench`, `dyna:test`)

### How it's engineered

- **Heavily reworked QuickJS engine (no JIT).** Extended toward ES2026 and engineered with data-oriented design: tail-call threaded dispatch, fused loop/branch/generator/Promise superinstructions, C17 compute kernels, compact object/bytecode layouts, fast-path parser and `async`/`await`, and a fast `libregexp` engine tuned from tiny strings to multi-megabyte inputs.
- **Single-syscall event loop & zero-copy async offloading.** JavaScript runs on a single thread (plus Web Workers `Worker`/`MessageChannel`/`WorkerPool`) backed by a single-syscall `kqueue` / `epoll_pwait2` / `io_uring` reactor, lock-free Vyukov MPSC wake queues, O(1) fd/timer dispatch, and cached fibers/stacks. Heavy I/O and compute offload to an adaptive `dyn-aio` pool that protects I/O lanes from compute saturation, while **zero-copy `ArrayBuffer` read/write locks** let native workers borrow caller buffers off-thread safely without defensive copying or JS mutation races. Latency-sensitive subsystems (like WebRTC and audio) use dedicated OS threads with lock-free SPSC ring bridges.
- **Partitioned `mmap` storage engine (`dyna:mmapds`).** 46 structures share a per-instance `meta.mds` + slab-packed partition architecture (`16 KiB`–`16 MiB` partitions in `16 MiB` slabs), lock-free 64-byte-aligned reader pins with a Dekker remap handshake, CRC32C integrity verification, and OS-managed paging with zero internal hard syncs (durability is controlled explicitly by the caller via `persist()`).
- **Runtime-dispatched SIMD.** Hot C17 kernels (hashing, scanning, CSV, SVG, vector search, ML, DSP, image/canvas) automatically select the fastest CPU ISA at startup (NEON, SSE4.2, AVX2, AVX-512).
- **Spec-first, strict by default.** Follows WHATWG/W3C (`fetch`, Web Streams, `WebSocket`, Web Workers, `WebRTC`, `OffscreenCanvas`, `URL`, `Blob`, `structuredClone`) and RFC specs strictly. Malformed inputs fail closed instead of being guessed or silently truncated; unknown option-bag keys throw `TypeError`.
- **Hardened & sandbox-ready.** Enforces `--timeout-ms` (with interrupt polling inside long C loops) and `--native-memory-limit` (process-wide C allocation cap), plus `dyna:vm` for isolated guest JS realms with heap/stack/fuel/host-call limits, ML-DSA-65 signed bytecode, and Seatbelt/Landlock+seccomp OS sandboxing. Uses constant-time crypto and post-quantum hybrid schemes (`X25519 + ML-KEM-768 + ML-DSA-65`) in SSH and Mesh. Every release is verified across Clang and GCC 16 (`-Werror` + hardening flags), GCC `-fanalyzer` + Clang cross-file static analyzer, Data-Oriented Design (`dod_scan`), ASan/UBSan, mutation proof, and continuous fuzzing.
- **Modular & embeddable C17 codebase.** Core logic lives in standalone C17 libraries under `src/core/`; each `dyna:*` module is optional at build time and links cleanly into a single binary or embeddable `libdynajs.a`.
- **test262 conformant.** 84,965 of 84,966 runnable [test262](https://github.com/tc39/test262) tests pass in both strict and sloppy mode (the one failure is an Annex B test predating the current spec text). See [Conformance](#conformance).

---

## Built-in modules

**93 built-in `dyna:*` modules** are compiled into a single C17 binary (plus **4 optional extensions** — `dyna:sdl`, `dyna:raylib`, `dyna:ui`, `dyna:uring` — **97 total**, or selectively trimmed via `--core` + feature packs). Point your IDE or coding agent at [`dynajs.d.ts`](dynajs.d.ts) for the complete typed API.

### 1. Core Runtime, System & Concurrency
| Module | What it provides |
|---|---|
| [`dyna:async`](src/modules/async/async.d.ts) | `pmap`, `retry` with backoff, `withTimeout`, `Semaphore`, `Channel`, `Pool`, `debounce`/`throttle`, and `offload` off the event loop |
| [`dyna:bytes`](src/modules/bytes/bytes.d.ts) | Zero-copy byte buffers, UTF-8 and legacy charset conversion, and UTF-8-safe `Text` helpers |
| [`dyna:cron`](src/modules/cron/cron.d.ts) | POSIX/Vixie/Quartz cron parser with IANA time zones (TZif + DST rules) and an in-process `Scheduler` with overlap/catch-up/jitter policies |
| [`dyna:ffi`](src/modules/ffi/ffi.d.ts) | C-ABI foreign calls: bounded pointers, owned memory, struct layouts, register-only calls, callbacks, and flag-gated `unsafe` (`--ffi-allow-unsafe`) |
| [`dyna:file`](src/modules/file/file.d.ts) | Atomic writes, file locks, watchers, globs, temp dirs, async Web Streams (`readable`/`writable`), and chunk-safe `lines()` |
| [`dyna:posix`](src/modules/posix/posix.d.ts) | Thin synchronous POSIX calls on fds, pipes, terminals, signals, and child PIDs (`PosixError` with errno name) |
| [`dyna:pty`](src/modules/pty/pty.d.ts) | Asynchronous pseudo-terminal child processes (no shell) with resize and bounded read-ahead |
| [`dyna:random`](src/modules/random/random.d.ts) | OS CSPRNG entropy plus seedable PRNG with full-state checkpoints and statistical distributions |
| [`dyna:sys`](src/modules/sys/sys.d.ts) | Subprocesses, environment, args, CPU/memory facts, and stdio/child pipes as Web Streams |
| [`dyna:time`](src/modules/time/time.d.ts) | RFC 5545 recurrence rules, `Duration`, civil dates/times, and IANA time zones |
| [`dyna:unicode`](src/modules/unicode/unicode.d.ts) | Unicode 18 grapheme clusters (UAX #29), terminal display width (UAX #11, emoji), and column-aware truncate/pad/wrap |
| [`dyna:uring`](src/modules/uring/uring.d.ts) | Batched Linux `io_uring` disk reads (optional Linux build) |
| [`dyna:uuid`](src/modules/uuid/uuid.d.ts) | UUID v1–v8, NanoID, and ULID generators and parsers |
| [`dyna:vm`](src/modules/vm/vm.d.ts) | Isolated JS realms (`Realm`, `RealmPool`, `Script`) with heap/stack/fuel/host-call limits, ML-DSA-65 signed bytecode, and Seatbelt/Landlock+seccomp OS sandbox |

### 2. Web, Networking & Messaging Protocols
| Module | What it provides |
|---|---|
| [`dyna:http`](src/modules/http/http.d.ts) | WHATWG `fetch`/`Request`/`Response`/`Headers`/`FormData`, async HTTP servers, WebSockets (client & server), and multipart uploads |
| [`dyna:grpc`](src/modules/grpc/grpc.d.ts) | Native HTTP/2 gRPC client & server (TCP/Unix, TLS ALPN `h2`, `h2c`, HPACK, unary/client/server/bidi streaming, true flow control, CVE-2023-44487 Rapid Reset protection) |
| [`dyna:net`](src/modules/net/net.d.ts) | Async TCP/UDP/Unix sockets, TLS 1.3 + mTLS, RFC 8305 Happy Eyeballs, frame decoders, and token-bucket rate limiting |
| [`dyna:netip`](src/modules/netip/netip.d.ts) | IPv4/IPv6 address and CIDR prefix parsing, canonical formatting, and classification |
| [`dyna:dns`](src/modules/dns/dns.d.ts) | Async UDP/TCP DNS resolver and authoritative UDP DNS server with per-IP RRL and global QPS caps |
| [`dyna:proxy`](src/modules/proxy/proxy.d.ts) | L4 TCP reverse proxy |
| [`dyna:url`](src/modules/url/url.d.ts) | WHATWG URL parser, IDNA 2008/UTS #46, Punycode, and form encoding |
| [`dyna:scrape`](src/modules/scrape/scrape.d.ts) | Polite web crawler: `robots.txt`, per-host pacing, jittered retries, conditional GETs, and response caps |
| [`dyna:nats`](src/modules/nats/nats.d.ts) | NATS wire protocol client over TCP/TLS: pub/sub, headers, queue groups, request/reply, async iteration, and backpressure |
| [`dyna:mqtt`](src/modules/mqtt/mqtt.d.ts) | MQTT 3.1.1 & 5.0 client over TCP/TLS: QoS 0/1/2, keepalive, Last Will & Testament, retained messages, and topic wildcards |
| [`dyna:s3`](src/modules/s3/s3.d.ts) | S3 client (AWS, R2, MinIO, SeaweedFS, Garage, Backblaze): SigV4 header/query/chunked signing, presigned URLs, parallel multipart uploads, and checksums |
| [`dyna:ssh`](src/modules/ssh/ssh.d.ts) | Modern SSH-2 client & server: post-quantum hybrid KEX (`ML-KEM-768` + `sntrup761` + `X25519`), Ed25519/certs, `known_hosts`, exec/pty, port forwarding, ProxyJump, and `ssh-agent` |
| [`dyna:sftp`](src/modules/sftp/sftp.d.ts) | Pipelined SFTP v3 client and chroot-safe server over `dyna:ssh` with JS policy hooks and read-only mode |
| [`dyna:ftp`](src/modules/ftp/ftp.d.ts) | FTPS-by-default client and RFC 959/4217 server (`EPSV`, `MLSD`, `REST` resume, symlink-safe root, zero-copy `sendfile`) |
| [`dyna:email`](src/modules/email/email.d.ts) | RFC 5322 and MIME parsing/composing with size/depth caps, safe filenames, encoded words, quoted-printable, and `Authentication-Results` |
| [`dyna:smtp`](src/modules/smtp/smtp.d.ts) | SMTP client (STARTTLS/TLS, SASL, PIPELINING, BDAT, pooling) and server with per-command hooks & SCRAM |
| [`dyna:imap`](src/modules/imap/imap.d.ts) | IMAP4rev2/rev1 client: TLS/STARTTLS, SCRAM/OAuth, pipelining, `CONDSTORE`/`QRESYNC`, `IDLE`, `ESEARCH`, and streaming `FETCH` |
| [`dyna:pop3`](src/modules/pop3/pop3.d.ts) | POP3 client (RFC 1939): STLS/TLS, SCRAM/PLAIN/OAuth SASL, pipelining, `UIDL`, `TOP`, and UTF-8 |
| [`dyna:smpp`](src/modules/smpp/smpp.d.ts) | SMPP 3.4/5.0 ESME client: windowed correlation, throttle backoff, delivery receipts, GSM 03.38/UCS-2 segmentation, and TLS |
| [`dyna:webrtc`](src/modules/webrtc/webrtc.d.ts) | W3C `RTCPeerConnection`, data channels, tracks, and streams over ICE, DTLS, SCTP, and SRTP |
| [`dyna:wireguard`](src/modules/wireguard/wireguard.d.ts) | Userspace WireGuard (`Noise_IKpsk2`, roaming) with embedded IPv4/IPv6/UDP/TCP stack (rootless Web Streams) or kernel TUN |
| [`dyna:mesh`](src/modules/mesh/mesh.d.ts) | Tailscale-style peer mesh: post-quantum hybrid control plane (`X25519 + ML-KEM-768 + ML-DSA-65`), NAT traversal/STUN/relay, MagicDNS, and ACLs |

### 3. Databases, Queues & Embedded Storage
| Module | What it provides |
|---|---|
| [`dyna:sqlite`](src/modules/sqlite/sqlite.d.ts) | Embedded SQLite in defensive mode: bound parameters, prepared-statement cache, `execMany`, and opt-in `mmapSize` |
| [`dyna:postgres`](src/modules/postgres/postgres.d.ts) | PostgreSQL client: extended protocol, SCRAM auth, TLS, pipelining, prepared-statement cache, `LISTEN`/`NOTIFY`, cursors, and `COPY` |
| [`dyna:mysql`](src/modules/mysql/mysql.d.ts) | MySQL 8/9 client (TCP/Unix): TLS, `caching_sha2_password`, binary prepared-statement LRU cache, and `queryIter` streaming |
| [`dyna:redis`](src/modules/redis/redis.d.ts) | Redis client (RESP2/RESP3): TLS, Pub/Sub, Streams, `MULTI`/`EXEC`, Lua `EVAL`, `SCAN`, and command pipelining |
| [`dyna:sql`](src/modules/sql/sql.d.ts) | Dialect-aware SQL query builder, schema differ (`diffSchema`), and UP/DOWN migrations for PostgreSQL, SQLite, and MySQL |
| [`dyna:kv`](src/modules/kv/kv.d.ts) | Embedded LSM key-value store: WAL group commit, immutable `mmap` SSTables, Bloom filters, block cache, leveled compaction, and MVCC snapshots |
| [`dyna:docdb`](src/modules/docdb/docdb.d.ts) | Embedded partitioned-`mmap` C document store (in-memory or disk-backed with zero-rebuild `Database.open`, CRC32C verification, `maxResidentBytes` LRU eviction, `compact`/`verify`/`persist`): MongoDB-style filters/updates, B+Tree indexes, aggregation pipelines, `$vectorSearch`/`$search`/`$rankFusion`, change streams, and binary snapshots |
| [`dyna:fts`](src/modules/fts/fts.d.ts) | Minimal FST term dictionary (exact/prefix/fuzzy) plus multi-field BM25 full-text search index with Block-Max WAND and segment merges |
| [`dyna:vec`](src/modules/vec/vec.d.ts) | Vector similarity search (HNSW, IVF-PQ, exact) with L2/cosine/dot metrics, int8/binary/PQ quantization, filtered IDs, and `mmap` persistence |
| [`dyna:mmapds`](src/modules/mmapds/mmapds.d.ts) | 46 partitioned `mmap`-backed data structures (in-memory or disk-backed with per-instance `meta.mds`, 16 KiB–16 MiB partitions in 16 MiB slabs, `maxResidentBytes` LRU eviction, CRC32C verification, async offloading, and user-controlled `persist()`): heaps, B-trees, BKD/R*-trees, ordered/sorted maps, roaring bitmaps, k-d trees, sketches, tries, LRU caches, `SyntaxTree`, and `Graph` (traversals, shortest paths, PageRank, communities, analytics) |
| [`dyna:lexparse`](src/modules/lexparse/lexparse.d.ts) | Native DFA lexer (maximal munch over byte regexes) and PEG parser with Pratt operator rules that builds a `dyna:mmapds` `SyntaxTree` |
| [`dyna:jobqueue`](src/modules/jobqueue/jobqueue.d.ts) | Multi-process persistent SQLite job queue with batched transactions, leases, retry backoff, priorities, idempotency, dead letters, and cron schedules |

### 4. Data Engineering, Analytics & Machine Learning
| Module | What it provides |
|---|---|
| [`dyna:dataframe`](src/modules/dataframe/dataframe.d.ts) | Columnar frames over TypedArrays: filter, sort, group-by, join, window functions, and quantiles |
| [`dyna:parquet`](src/modules/parquet/parquet.d.ts) | Native Apache Parquet v1/v2 columnar reader & writer: row-group pruning, projection, dictionary encoding, NULL bitmaps, and `snappy`/`zstd`/`gzip`/`lz4_raw` |
| [`dyna:arrow`](src/modules/arrow/arrow.d.ts) | Apache Arrow columnar tables and IPC File/Stream serialization (`none`, `lz4`, `zstd`) with DataFrame interop |
| [`dyna:csv`](src/modules/csv/csv.d.ts) | RFC 4180 CSV with streaming reads, type inference, file-backed tables, and `parse`/`stringify` |
| [`dyna:decimal`](src/modules/decimal/decimal.d.ts) | Exact IEEE `decimal128` and currency/money arithmetic |
| [`dyna:mathx`](src/modules/mathx/mathx.d.ts) | Statistics, combinatorics, number theory, special functions, NDArray, and linear algebra |
| [`dyna:simd`](src/modules/simd/simd.d.ts) | Runtime-dispatched NEON/SSE4.2/AVX2 reductions, dot products, distances, and matrix ops |
| [`dyna:ts`](src/modules/ts/ts.d.ts) | Time-series analysis: rolling stats, EWM, ACF/PACF, STL decomposition, ADF stationarity, Kalman filters, and DTW |
| [`dyna:ml`](src/modules/ml/ml.d.ts) | Decision trees, random forests, gradient boosting, k-NN, k-means, DBSCAN, linear/logistic regression, SVMs, PCA, and scalers |
| [`dyna:nn`](src/modules/nn/nn.d.ts) | Tensor runtime with quantized kernels, autograd, and `safetensors`/GGUF loaders |
| [`dyna:transformer`](src/modules/transformer/transformer.d.ts) | Standard and looped transformers with KV-cache modes (standard, sliding-window, compressed) and adaptive halting |
| [`dyna:nlp`](src/modules/nlp/nlp.d.ts) | BPE, WordPiece, and Unigram tokenizers (`tokenizer.json` & tiktoken) plus SimHash |
| [`dyna:llm`](src/modules/llm/llm.d.ts) | Anthropic and OpenAI API clients: messages, streaming, batches, tool use, and MCP |

### 5. Security, Cryptography & Identity
| Module | What it provides |
|---|---|
| [`dyna:crypto`](src/modules/crypto/crypto.d.ts) | Constant-time AES-GCM, ChaCha20-Poly1305, RSA/ECDSA/Ed25519 signatures, key exchange, Argon2id/scrypt/bcrypt/PBKDF2/HKDF, X.509, and JWT |
| [`dyna:hash`](src/modules/crypto/hash.d.ts) | One-shot and streaming SHA-1/2/3, BLAKE2/3, hardware-accelerated CRC32, and xxHash |
| [`dyna:asn1`](src/modules/asn1/asn1.d.ts) | Canonical ASN.1 DER encoder and bounded decoder hardened for untrusted input |
| [`dyna:dkim`](src/modules/dkim/dkim.d.ts) | DKIM email signing and verification (RFC 6376, Ed25519 RFC 8463) with pluggable DNS key lookup |
| [`dyna:oauth2`](src/modules/oauth2/oauth2.d.ts) | OAuth 2.0 PKCE S256, state CSRF protection, bearer auth, `WWW-Authenticate`, and scope/`redirect_uri` validation |
| [`dyna:otp`](src/modules/otp/otp.d.ts) | HOTP/TOTP (RFC 4226/6238), `otpauth://` URIs, QR enrolment, drift windows, replay protection, and throttling |
| [`dyna:webauthn`](src/modules/webauthn/webauthn.d.ts) | WebAuthn Level 3 relying party: registration/authentication, attestation formats (`none`/`packed`/`tpm`/`android-key`/`apple`/`fido-u2f`), and COSE keys (incl. ML-DSA) |
| [`dyna:fido`](src/modules/fido/fido.d.ts) | CTAP 2.3 FIDO2 USB HID security-key client (macOS IOKit, Linux `hidraw`): `makeCredential`, `getAssertion`, and PIN/UV auth v2 |

### 6. Serialization, Compression, Parsing & Validation
| Module | What it provides |
|---|---|
| [`dyna:compress`](src/modules/compress/compress.d.ts) | Zstd, Brotli, Snappy, Gzip, LZ4, Tar, and Zip with decompression-bomb and zip-slip/tar-slip rejection |
| [`dyna:protobuf`](src/modules/protobuf/protobuf.d.ts) | Schema-driven Protocol Buffers wire codec hardened against hostile input |
| [`dyna:serialize`](src/modules/serialize/serialize.d.ts) | MessagePack, CBOR, BSON, and `structuredClone` |
| [`dyna:json`](src/modules/json/json.d.ts) | JSON Pointer (RFC 6901), JSON Patch (RFC 6902), and streaming `ndjson()` |
| [`dyna:yaml`](src/modules/yaml/yaml.d.ts) | YAML 1.2 parser & emitter (anchors/aliases refused by design) |
| [`dyna:xml`](src/modules/xml/xml.d.ts) | Streaming SAX, DOM tree, and plain-object XML parser with default size caps |
| [`dyna:html`](src/modules/html/html.d.ts) | HTML5 tokenizer, CSS-selector queries, sanitizer, Markdown, and templating |
| [`dyna:config`](src/modules/config/config.d.ts) | TOML 1.0, INI, `.env`, and front matter parsers |
| [`dyna:encoding`](src/modules/encoding/encoding.d.ts) | Charset detection, Base64/Base32/Hex, varints, JSON5, JSONPath, and QR codes |
| [`dyna:matcher`](src/modules/matcher/matcher.d.ts) | Aho-Corasick multi-pattern search with spans, Levenshtein/edit distances, tries, Bloom filters, and diffs |
| [`dyna:schema`](src/modules/schema/schema.d.ts) | Compiled JSON Schema Draft 2020-12 validator |
| [`dyna:validate`](src/modules/validate/validate.d.ts) | Fast boolean validators for email, URL, UUID, cards, IBAN, JWT, IP, ports, MIME, timestamps, and password strength |
| [`dyna:semver`](src/modules/semver/semver.d.ts) | SemVer 2.0.0 parsing, ranges, and comparison |

### 7. Graphics, Media & Desktop UI
| Module | What it provides |
|---|---|
| [`dyna:image`](src/modules/image/image.d.ts) | PNG, JPEG, GIF, BMP, and WebP decode/encode, resizing, transforms, compositing, and color adjustments |
| [`dyna:audio`](src/modules/audio/audio.d.ts) | WAV/FLAC/MP3/Opus decode/encode, polyphase resampling, DSP filters, and lock-free ring buffers |
| [`dyna:canvas`](src/modules/canvas/canvas.d.ts) | Web-standard `OffscreenCanvas`, `CanvasRenderingContext2D`, `Path2D`, `ImageData`, gradients, and PNG/JPEG/RGBA export |
| [`dyna:svg`](src/modules/svg/svg.d.ts) | Off-thread SVG-to-PNG/RGBA renderer (paths, gradients, patterns, clips, masks, filters, text) |
| [`dyna:pdf`](src/modules/pdf/pdf.d.ts) | Streaming PDF 1.7 writer (`FlateDecode`, fonts, vectors, images, AcroForm) and `PDFReader` for extraction/merging |
| [`dyna:sdl`](src/modules/sdl/sdl.d.ts) | SDL3 windows, 2D rendering, input events, and audio (optional build) |
| [`dyna:raylib`](src/modules/raylib/raylib.d.ts) | raylib 6 windows, drawing, and input (optional build) |
| [`dyna:ui`](src/modules/ui/ui.d.ts) | Immediate-mode desktop UI toolkit with layout, widgets, and input (optional build) |

### 8. CLI, TUI, Observability & Testing
| Module | What it provides |
|---|---|
| [`dyna:args`](src/modules/args/args.d.ts) | Declarative CLI parser: typed flags, subcommands, env/config precedence, wrapped help, man pages, and shell completions |
| [`dyna:term`](src/modules/term/term.d.ts) | Immediate-mode TUI framework (`App`, `Surface`, `TableView`, `ListView`, `TextBuffer`), VT500 parser, ANSI/truecolor, mouse/keys, and prompts |
| [`dyna:log`](src/modules/log/log.d.ts) | Structured JSON-lines logger with default 64 KiB double-buffered async offload and race-free CSPRNG file rotation |
| [`dyna:metrics`](src/modules/metrics/metrics.d.ts) | Counters, gauges, and histograms with Prometheus scrape export |
| [`dyna:otel`](src/modules/otel/otel.d.ts) | OpenTelemetry traces, metrics, and logs with W3C Trace Context and OTLP/Protobuf v1 encoding |
| [`dyna:test`](src/modules/test/test.d.ts) | Native C17 parallel test framework: Mocha/Jasmine BDD, fluent `expect()` + systems/budget matchers, spies, fake clock, shrinking generators, and mathematical/stateful law verifiers |
| [`dyna:bench`](src/modules/bench/bench.d.ts) | Adaptive micro-benchmarking harness with percentiles |

## Install

One command on macOS, Linux or FreeBSD:

<!-- check:norun: installs software on the reader's machine -->
```sh
curl -fsSL https://raw.githubusercontent.com/corporatepiyush/dynajs/master/install.sh | bash
```

The installer builds from source and puts one binary at `/usr/local/bin/dynajs`. When that location needs root and sudo is unavailable, it uses `$HOME/.local/bin` instead. It asks no questions, so it is safe to pipe, and running it again upgrades. The first install needs `git` and a C compiler (clang preferred). On macOS the Xcode Command Line Tools provide both.

### install.sh options

| Option | What it does | When it matters |
|---|---|---|
| `--prefix DIR` | Installs to `DIR/bin` (default `/usr/local`). | No root access, or several installs side by side. |
| `--jobs N` | Sets the number of parallel build jobs (default: CPU count). | Small machines and CI runners with memory limits. |
| `--core` | Builds the slim core tier (`DYNA_TIER=core`): engine, web standards, and essential modules only. | Minimal production binary and faster builds. |
| `--with-data` | With `--core`: adds data/search/ML pack (`kv`, `fts`, `vec`, `dataframe`, `arrow`, `parquet`, `ml`, `mmapds`, `lexparse`, `docdb`, `mathx`, `ts`, `nlp`, `nn`, `transformer`, `simd`, `sql`, `jobqueue`, `decimal`). | Adding embedded databases, search, or analytics to a core build. |
| `--with-net-extra` | With `--core`: adds extended networking/security pack (`ssh`, `sftp`, `wireguard`, `mesh`, `grpc`, `postgres`, `mysql`, `redis`, `mqtt`, `nats`, `otel`, `s3`, `webrtc`, mail protocols, `dns`, `proxy`, `oauth2`, `webauthn`, `fido`, `llm`). | Adding protocol clients/servers to a core build. |
| `--with-media` | With `--core`: adds media pack (`image`, `audio`, `canvas`, `svg`, `pdf`). | Adding graphics, audio, or PDF processing to a core build. |
| `--with-deps` | Installs missing prerequisites through the system package manager. Builds pinned, sha256-checked SQLite and OpenSSL 3.5 when the packaged ones are too old. | Fresh machines and old distributions. Without it, a missing SQLite or OpenSSL stops the install. |
| `--with-sdl` | Builds `dyna:sdl` (SDL 3.4.22 or newer). | Native windows, input and audio. |
| `--with-raylib` | Builds `dyna:raylib` (raylib 6.2 or newer). | Simple games and visual tools. |
| `--with-ui` | Builds `dyna:ui` and fetches its pinned font and text inputs. | Desktop UIs; add `--with-sdl` or `--with-raylib` to draw into a window. |
| `--with-uring` | Builds the io_uring I/O backend and `dyna:uring` (Linux only). | High-throughput disk and network I/O on Linux. |
| `--dry-run` | Prints the plan and preflight report, then stops. | Seeing exactly what will be installed or is missing. |
| `--verbose`, `--quiet` | Streams the full build output, or shows only warnings and errors. | Debugging a failed build, or keeping CI logs quiet. |
| `--uninstall` | Removes the installed binary. | Cleanup. |

`DYNAJS_PREFIX`, `DYNAJS_JOBS` and `DYNAJS_VERBOSE` do the same through the environment, which is handy behind a pipe; a flag wins over its variable. The full build log stays at `~/.cache/dynajs-build/install.log`, whether the install succeeds or fails.

---

## Using modules

Library code lives in `dyna:*` ES modules: `import { name } from "dyna:<module>"`. The web platform is global: `fetch`, `Request`, `Response`, `Headers`, `FormData`, `WebSocket`, `AbortController`, `URL`, `URLSearchParams`, `TextEncoder`, `TextDecoder`, `Blob`, `structuredClone`, `atob`/`btoa`, `queueMicrotask`, `console`, the timers, and a promise-based `sleep`.

A few rules hold across every module:

- **Option bags are strict.** An unknown key is a `TypeError` that names the valid keys.
- **Refuse, never guess.** Malformed input is rejected, not repaired. Limits reject rather than truncate.
- **Untrusted input is bounded first.** Anything a peer or a file can feed has documented size, depth and count caps.
- **Native resources close.** Servers, clients, handles and models have `close()` and `Symbol.dispose`, so `using` releases them.
- **Hand collections to C.** There is no JIT. One call into a module or an iterator helper beats a JavaScript loop over the same data.

---

## The API reference: dynajs.d.ts

[`dynajs.d.ts`](dynajs.d.ts) is the contract. It declares every `dyna:*` module, every web global and every prototype extension, with a description on each function. It is the fastest way to learn the library, for people and coding agents alike: one file, one idea per line. Reference it from `tsconfig.json` or `jsconfig.json` (`"types": ["dynajs"]`) for completion, hover documentation and type checking.

Each module also has its own file next to its source, `src/modules/<name>/<name>.d.ts` (linked from each module under Built-in modules); shared types are in [`src/types/prelude.d.ts`](src/types/prelude.d.ts) and the web globals and prototype extensions in [`src/types/globals.d.ts`](src/types/globals.d.ts). The per-module files are the source; `dynajs.d.ts` is built from them by `./dynajs tools/dts.js bundle`, and `tools/dts.js check` fails on any drift.

---

## Command line

Usage: `dynajs [options] [file [args]]`. `dynajs --help` prints the same list.

| Option | What it does | Why it matters |
|---|---|---|
| `-e`, `--eval EXPR` | Evaluates `EXPR`; top-level `await` works. | One-liners and shell pipelines. |
| `-i`, `--interactive` | Starts the REPL. | Exploring an API. |
| `-m`, `--module` | Forces module mode. Otherwise a file that starts with `import`/`export` is a module. | Ambiguous files. |
| `--test-hooks` | Defines the globals `gc()`, `evalScript(src, opts)` and `loadScript(path)`, also in workers; absent without the flag. | Engine tests that force a GC or evaluate a global script. |
| `-n`, `--lines` / `-p`, `--print` | With `-e CODE`: run CODE once per record of each FILE (stdin when none, `-` is stdin); `-p` then writes `$_`. | Perl-style `-ne`/`-pe` one-liners without perl or sed. |
| `-0[OCT]` | Record separator: byte OCT (up to 3 octal digits; `-0` = NUL; `-012` = newline, the default); above 0377 (`-0777`) one record per file. `-00` (paragraph mode) is refused. | `-0777` whole-file edits. |
| `-a`, `-F SEP` | Set `$F` to the record split on blanks (`-a`) or at the literal string SEP (`-F`); both imply `-n`. | Column picking. |
| `--in-place[=EXT]` | With `-n`/`-p`: replace each FILE atomically; EXT keeps the original as FILE+EXT. `-i` is the REPL, not this. | Safe `perl -pi` replacement. |
| `--timeout-ms N` | Stops the script after N ms. A native call still running after a grace period exits with 113. | Untrusted or runaway code. |
| `--import-map FILE` | Loads a WHATWG HTML import map JSON file (repeatable to merge multiple maps). | Bare specifiers and import remapping without a bundler. |
| `--lockfile FILE` | Verifies the SHA-256 digest of every loaded local JS/MJS file against `FILE` before evaluating it. | Reproducible, tamper-evident module loading. |
| `--lockfile-write FILE` | Records the SHA-256 digest of every loaded local JS/MJS file and writes `FILE` atomically. | Generating or updating a module lockfile. |
| `compile [--import-map FILE] [-o OUT] <entry.js>` | Bundles `<entry.js>` and its static ES module imports into a standalone executable with SHA-256 integrity verification. | Single-binary deployment with zero external dependencies. |
| `--native-memory-limit N` | Caps native module memory process-wide. A script may lower it, never raise it. | Containing C-side allocations. |
| `--io-threads N` | Sets the I/O worker threads, 0..256 (default and ceiling: the usable CPUs); from 8 threads up CPU jobs hold at most N - 1 of them, so one is always free for I/O; one spare thread runs CPU work while that cap is reached or all N hold blocking I/O; when all N hold blocking jobs, I/O is queued and none finishes for 1 ms, queued ones run on up to 64 extra threads (at most one started per 2 ms) that exit after 10 s idle; jobs past the queue capacity wait inside the pool, never refused. It also caps the fork-join threads inside one native call; 0 runs everything inline. | Tuning throughput against CPU share. |
| `--ffi-allow-unsafe` | Lets `dyna:ffi` forge pointers from addresses, bind raw function pointers and open the process's own symbols. | Trusted scripts that call C directly. |
| `--no-prototypes` | Skips the prototype extensions (env `DYNAJS_NO_PROTOTYPES=1`). | A strict ECMAScript baseline. |
| `--no-unhandled-rejection` | Ignores unhandled promise rejections. | Legacy code that leaves promises dangling. |
| `-h`, `--help` / `-v`, `--version` | Prints help or the version. | |

The full `dynajs --help` output:

```text
usage: dynajs [options] [file [args]]
       dynajs compile [--import-map FILE] [--asset [NAME=]PATH]... [--core | --runtime PATH] [-o OUT] <entry.js>
-h  --help         list options
-v  --version      print the version and exit
-e  --eval EXPR    evaluate EXPR
-i  --interactive  go to interactive mode
-m  --module       load as ES6 module (default=autodetect)
    --test-hooks   define the test-only globals gc(), evalScript(src, opts)
                   and loadScript(path) (also in workers)
    --no-unhandled-rejection  ignore unhandled promise rejections
-n  --lines       run -e CODE once per record of each FILE (or stdin), no output
-p  --print       like -n, then write $_ (the record, possibly changed)
-0[OCT]           record separator: byte OCT in octal (-0 = NUL, default
                  -012 = newline); above 0377 (-0777) one record per file
-a                set $F = the record split on blanks (implies -n)
-F SEP            set $F = the record split at the string SEP (implies -a)
    --in-place[=EXT]  with -n/-p edit each FILE atomically (temp file,
                  fsync, rename; mode kept; symlink: its target); EXT keeps
                  the original as FILE+EXT. Not -i, which is the REPL.
  stream edit: FILEs follow the options; per record $_ is the bytes
  (UTF-8, each invalid byte = U+DC00+byte, written back exactly) with its
  separator; $N counts records, $FILE is the operand, $write(...s) writes
  to the output; null/undefined $_ writes nothing; exit 1 on error with
  every file untouched that was not finished, 2 on bad usage
    --ffi-allow-unsafe  let dyna:ffi forge pointers, bind raw addresses
                     and open the process's own symbols
    --no-prototypes  do not install the project-added Array/String/
                     Number/Date/Function/Iterator prototype extensions
                     (env: DYNAJS_NO_PROTOTYPES=1)
    --timeout-ms N    stop the script after N ms (a native call still
                      running after a grace period exits with 113)
    --import-map FILE load a WHATWG HTML import map JSON file
                      (may be repeated to merge multiple maps)
    --lockfile FILE   verify SHA-256 of every loaded local module against FILE
    --lockfile-write FILE  record SHA-256 of loaded local modules into FILE
    --native-memory-limit N  cap native module memory at N bytes,
                      process-wide; a script may lower it, never raise it
    --io-threads N    IO worker threads, 0..256 (default and ceiling
                      the usable cpus; 0 runs every offload inline)
                      also caps the fork-join threads a native
                      starts inside one call; 0 = serial
```

### Stream editing (`-n`, `-p`, `-0`, `-a`, `-F`, `--in-place`)

`dynajs -p -e '$_ = $_.replace(/a/g, "b")' FILE...` replaces `perl -pe` and `sed`; with `--in-place` it replaces `perl -pi` and `sed -i`. The body of `-e` is a function body compiled once and called per record, so `let`/`const` are local to a record and an assignment to an undeclared name persists across records. The flags are for synchronous scripts: a body that returns a promise is not awaited.

- Variables: `$_` is the record as a string, including its separator; `$N` counts records from 1 across all files; `$FILE` is the operand as given (`-` for stdin); `$F` (with `-a`/`-F`) is the record without its separator, split on runs of ASCII blanks (ends ignored) or at every occurrence of the literal SEP (JavaScript `split`, empty fields kept); `$write(...values)` appends each value converted with `String` to the output, no separator.
- Output: with `-p` the final `$_` is written after the body (`return` skips the rest of the body, not the write); `null`/`undefined` write nothing. Output goes to stdout, or into the temp file under `--in-place`. `print()` and `console.log` always go to stdout, in program order with stdout writes.
- Bytes: input is read as bytes and never re-encoded. Valid UTF-8 becomes the code points; every byte that is not part of a valid sequence (strict: no overlongs, no surrogates, nothing above U+10FFFF) becomes the lone surrogate U+DC00+byte, and U+DC80..U+DCFF are written back as that single byte. NUL is U+0000. So every file survives `-p -e 1` byte for byte. Script-made lone surrogates other than U+DC80..U+DCFF are written as U+FFFD.
- Records: the separator ends a record and stays in `$_`; a last record without separator has none. `-0777` yields exactly one record per file, empty files included (as perl). Line mode streams with a 64 KiB buffer that only grows for a longer record (limit 1 GiB, then exit 1).
- `--in-place`: every FILE is validated first (exists, regular after symlinks, readable, writable, directory writable); any failure exits 1 before a byte is written. A symlink edits its target and stays a link. Each file is written to a temp file in the target directory (owner and mode copied, fsync(2) without the macOS full-media flush), then renamed over the target, so a failure, `--timeout-ms` or kill mid-run leaves the original untouched; files finished before a failing one stay edited. `--in-place=EXT` first hard-links the original as FILE+EXT (a plain suffix, no `/` or `*`; an existing backup is replaced; needs a filesystem with hard links). Read-only files are refused rather than replaced. Not preserved: hard links (the other name keeps the old bytes), mtime, ACLs and extended attributes. A kill or the exit-113 hard stop can leave a `.dynajs-edit-XXXXXX` temp file beside the target; every other failure removes it.
- Exit codes: 0 success; 1 an I/O error, a script error (message and stack on stderr) or `--timeout-ms`; 2 bad usage (an unknown option, `-pi`, a missing `-e`, a bad `--timeout-ms`/`--io-threads`/`--native-memory-limit` value, `-0` or `--in-place` without `-n`/`-p`, `--in-place` without a file or on `-`, `-00`, an empty `-F`).

<!-- check:norun: edits the reader's own files -->
```sh
dynajs -p --in-place=.bak -e '$_ = $_.replace(/foo/g, "bar")' src/*.txt
dynajs -0777 -p --in-place -e '$_ = $_.replace(/\n{3,}/g, "\n\n")' notes.md
dynajs -n -F: -e 'if ($F[2] === "0") $write($F[0] + "\n")' /etc/passwd
```

### Running untrusted code

The top-level DynaJS runtime has **no ambient sandbox**: any host script can import `dyna:sys` and `dyna:file`. To run untrusted JavaScript inside a host process, use [`dyna:vm`](src/modules/vm/vm.d.ts) (`Realm`, `RealmPool`, and `sandbox`), which enforces per-realm heap, stack, fuel, bridge, and host-call limits, ML-DSA-65 signed script verification, and OS-level Seatbelt (macOS) or Landlock+seccomp (Linux) sandboxing. When running an untrusted script directly as the top-level process, run it inside a container or jail and set the process-wide budget flags:

<!-- check:norun: names the reader's untrusted.js -->
```sh
dynajs --timeout-ms 5000 --native-memory-limit 268435456 untrusted.js
```

- `--timeout-ms N` interrupts JavaScript with an uncatchable error and a non-zero exit. A native call that has not returned after a short grace period ends the process with exit code 113.
- `--native-memory-limit N` caps native module memory process-wide. A script may lower this cap, never raise or clear it.

---

## Examples

[`examples/`](examples) holds complete, self-checking programs across data engineering, finance, machine learning, networking, operations, science, security, systems, terminals, text and web services. Each file's header names what it builds, the modules it uses, and how to run it. `./dynajs tools/check-apps.js` runs them all.

---

## Shipping and embedding

To host the engine inside a C program, link `libdynajs.a` and include `dynajs.h`.

Embedder notes:
- `JS_Eval` input must be NUL-terminated (`input[input_len] == 0`).
- A native must leave an uncatchable exception (the interrupt) pending: test `JS_HasUncatchableException` before `JS_GetException`, and never rethrow, reject or drop it.
  Defect rule D50 flags a take without that test.
- A `dyn_aio_send` that fails after a partial write returns -1, and retrying the whole buffer sends a duplicate prefix.
- `dyn_iobuf_ensure_nul` refuses an mmap buffer with ENOTSUP, and `dyn_io_slurp` reads into the heap unless given `DYN_SLURP_MMAP`.
- MSVC is not a verified target: x64 MSVC dispatches scalar-only.

---

## Testing (`dyna:test`)

DynaJS ships a native C17 testing framework (`dyna:test`) and a parallel pinpoint runner (`tools/test-runner.js`). Every built-in module has a function-level spec (`tests/<mod>/test_<mod>_fn_spec.js`) organized by `(module, class, fn)` target (`dyna:mod#Class.fn` or `dyna:mod.fn`), so changes can be verified at single-function granularity across both release and ASan+UBSan builds:

<!-- check:norun: invokes the repository test runner -->
```sh
# Run all 167 module specs across 90 modules in parallel (2,200+ targets)
./dynajs tools/test-runner.js tests/*/*_fn_spec.js

# Pinpoint a single module, class, or function (release or ASan+UBSan)
./dynajs tools/test-runner.js --target "dyna:http#SSEParser.feed"
./dynajs tools/test-runner.js --san --module dyna:vec --class VectorIndex

# Run only specs for modules modified in git working tree
./dynajs tools/test-runner.js --changed

# List all pinpointable targets as JSONL
./dynajs tools/test-runner.js --list-targets tests/csv/test_csv_fn_spec.js
```

---

## Conformance

The engine runs the official [test262](https://github.com/tc39/test262) suite (snapshot `5c8206929`, 2026-03-20), using `tools/run-test262.c` and `tools/test262.conf`.

| | Tests |
|---|---|
| Run | 84,966 |
| Pass | 84,965 |
| Fail | 1 |
| Skipped (feature outside the supported set) | 5,278 |
| Excluded by the config | 3,356 |

- **The failure:** `annexB/language/function-code/block-decl-func-skip-arguments.js`. DynaJS follows the current FunctionDeclarationInstantiation step 32 here, and the test expects the older behaviour.
- **Not covered:** the `intl402` directory is excluded (ECMA-402 is out of scope). Skipped features: decorators, `ShadowRealm`, source-phase imports, `import defer`, `import` of bytes and text, `Atomics.waitAsync`, canonical time zones and tail calls.
- **Further suites:** each `dyna:*` module is also held to its own conformance suites: WPT-derived tests, RFC test vectors, and differential tests against reference implementations.

## Building from source

<!-- check:norun: builds the engine from source (minutes) -->
```sh
./build.sh           # ./dynajs, ./libdynajs.a, then the ASan+UBSan engine in .obj-san/
./build.sh release   # only the release engine
./build.sh clean
```

The build needs OpenSSL 3.5 and SQLite through pkg-config. It links zstd when present, and brotli on Linux (macOS uses its own compression library). Warnings are errors, and every hardening flag the compiler accepts is on.

| Variable | Effect |
|---|---|
| `J=N` | Parallel compile jobs (default: CPU count) |
| `CC=gcc` | Compiler (default clang on macOS, gcc elsewhere) |
| `WERROR=0` | Leave warnings as warnings |
| `IO_URING=1` | Linux io_uring backend and `dyna:uring` |
| `SDL3=1` / `RAYLIB=1` / `UI=1` | `dyna:sdl`, `dyna:raylib`, `dyna:ui` |
| `EXTRA_CFLAGS=...` / `EXTRA_LDFLAGS=...` | Extra compile and link flags |

The vector kernels (NEON, SSE4.2, AVX2, AVX-512) are picked at runtime from what the CPU reports. SVE needs `-march=armv8-a+sve`.

---

## License and links

- License: MIT, see [LICENSE](LICENSE). DynaJS is derived from QuickJS (© Fabrice Bellard and Charlie Gordon) and is heavily modified.
- API reference: [dynajs.d.ts](dynajs.d.ts)
- Examples: [examples/](examples)
- Issues: https://github.com/corporatepiyush/dynajs/issues
