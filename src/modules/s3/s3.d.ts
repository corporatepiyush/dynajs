/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:s3
/** dyna:s3 — S3 client (AWS, R2, MinIO, Garage, B2): SigV4, aws-chunked, multipart, listing, checksums. Signing, hashing, XML and HTTP run
 *  off the JS thread. Argument errors throw (TypeError / RangeError); server, network and checksum errors reject S3Error. */
declare module "dyna:s3" {
    /** S3Client options; unknown keys throw TypeError. Keys fall back to env (AWS_*), shared files, web identity, then IMDSv2. */
    interface S3ClientOptions {
        /** Default AWS_REGION, AWS_DEFAULT_REGION, else "us-east-1"; [a-z0-9-] ("auto" for R2). */
        region?: string;
        /** "http(s)://host[:port]" without a path; default AWS_ENDPOINT_URL_S3, AWS_ENDPOINT_URL, else https://s3.<region>.amazonaws.com. */
        endpoint?: string;
        /** Default true for a custom endpoint, false for AWS; buckets that are not DNS names (or hold "." over https) use path style. */
        pathStyle?: boolean;
        accessKeyId?: string;
        secretAccessKey?: string;
        sessionToken?: string;
        /** Default "chain": env, profile, web identity, IMDSv2. "anonymous" sends unsigned requests. Not with accessKeyId. */
        credentials?: "chain" | "env" | "profile" | "web-identity" | "imds" | "anonymous";
        /** Profile in ~/.aws/credentials and config; default AWS_PROFILE or "default". credential_process, SSO and source_profile: no. */
        profile?: string;
        roleArn?: string;
        webIdentityTokenFile?: string;
        roleSessionName?: string;
        /** Attempts per request, 1..20, default 3: full-jitter backoff 100 ms..20 s, Retry-After honoured. Stream bodies are not replayed. */
        maxAttempts?: number;
        /** Per-read/per-write socket timeout in ms, 0 disables, default 30000. */
        timeout?: number;
        /** CA PEM text or file for TLS; default the platform trust store with hostname checking. */
        ca?: string;
        dyna?: S3MetaOptions;
    }
    /** Extension switches (not S3): cost controls. */
    interface S3MetaOptions {
        /** Upload checksum, default "CRC32"; false sends none (deleteObjects keeps Content-MD5). */
        checksum?: S3ChecksumAlgorithm | false;
        /** Verify full-object response checksums on whole-object reads; default true. */
        verifyChecksum?: boolean;
        /** "signed" (default) hashes every payload; "unsigned" sends UNSIGNED-PAYLOAD. */
        payloadSigning?: "signed" | "unsigned";
        /** upload() part size, 5 MiB..5 GiB, default 8 MiB. */
        partSize?: number;
        /** upload() parts in flight, 1..64, default 4; peak memory about (concurrency+1) x partSize for stream bodies. */
        concurrency?: number;
    }
    type S3ChecksumAlgorithm = "CRC32" | "CRC32C" | "CRC64NVME" | "SHA1" | "SHA256";
    /** A string (UTF-8, no lone surrogates), bytes (copied at the call) or a ReadableStream of byte views. */
    type S3Body = string | BufferSource | ReadableStream<ArrayBufferView>;

    /** Options every call accepts; each call also rejects keys it does not use (TypeError). */
    interface S3CommonOptions {
        expectedBucketOwner?: string;
        requestPayer?: "requester";
    }
    interface S3SseCOptions extends S3CommonOptions {
        /** SSE-C: 32 bytes; algorithm and MD5 headers are derived. Needs https (loopback excepted). */
        sseCustomerKey?: BufferSource;
    }
    interface S3ReadOptions extends S3SseCOptions {
        ifMatch?: string;
        ifNoneMatch?: string;
        /** A Date or an HTTP-date string. */
        ifModifiedSince?: Date | string;
        ifUnmodifiedSince?: Date | string;
        versionId?: string;
        partNumber?: number;
        responseContentType?: string;
        responseContentDisposition?: string;
        responseContentEncoding?: string;
        responseContentLanguage?: string;
        responseCacheControl?: string;
        responseExpires?: string;
    }
    interface S3GetOptions extends S3ReadOptions {
        /** "bytes=a-b", "bytes=a-" or "bytes=-n" (206); a ranged read is not checksum-verified. */
        range?: string;
        verifyChecksum?: boolean;
    }
    interface S3GetBytesOptions extends S3GetOptions {
        /** Reject ResponseTooLarge past this; default 256 MiB. */
        maxBytes?: number;
    }
    interface S3WriteOptions extends S3SseCOptions {
        contentType?: string;
        cacheControl?: string;
        contentDisposition?: string;
        contentEncoding?: string;
        contentLanguage?: string;
        expires?: Date | string;
        storageClass?: string;
        acl?: string;
        /** URL query form, "k=v&k2=v2". */
        tagging?: string;
        websiteRedirectLocation?: string;
        /** x-amz-meta-*; names lowercased, values must be valid header text. */
        metadata?: Record<string, string>;
        serverSideEncryption?: "AES256" | "aws:kms" | "aws:kms:dsse";
        sseKmsKeyId?: string;
        bucketKeyEnabled?: boolean;
        /** JSON-serialised and base64'd. */
        sseKmsEncryptionContext?: Record<string, string>;
    }
    interface S3PutOptions extends S3WriteOptions {
        ifMatch?: string;
        /** "*" refuses to overwrite (412). */
        ifNoneMatch?: string;
        checksum?: S3ChecksumAlgorithm | false;
        /** Required for a ReadableStream body (0..5 GiB); sent aws-chunked with a trailing checksum. */
        contentLength?: number;
    }
    interface S3UploadOptions extends S3PutOptions {
        partSize?: number;
        concurrency?: number;
        checksumType?: "FULL_OBJECT" | "COMPOSITE";
    }
    interface S3CopySource {
        bucket: string;
        key: string;
        versionId?: string;
    }
    interface S3CopyOptions extends S3WriteOptions {
        metadataDirective?: "COPY" | "REPLACE";
        taggingDirective?: "COPY" | "REPLACE";
        ifNoneMatch?: string;
        copySourceIfMatch?: string;
        copySourceIfNoneMatch?: string;
        copySourceIfModifiedSince?: Date | string;
        copySourceIfUnmodifiedSince?: Date | string;
        copySourceSSECustomerKey?: BufferSource;
    }
    interface S3CreateOptions extends S3WriteOptions {
        checksum?: S3ChecksumAlgorithm | false;
        checksumType?: "FULL_OBJECT" | "COMPOSITE";
    }
    interface S3PartOptions extends S3SseCOptions {
        checksum?: S3ChecksumAlgorithm | false;
        contentLength?: number;
    }
    interface S3PartCopyOptions extends S3SseCOptions {
        /** Byte range of the source. */
        range?: string;
        copySourceIfMatch?: string;
        copySourceIfNoneMatch?: string;
        copySourceIfModifiedSince?: Date | string;
        copySourceIfUnmodifiedSince?: Date | string;
        copySourceSSECustomerKey?: BufferSource;
    }
    interface S3CompleteOptions extends S3SseCOptions {
        ifMatch?: string;
        ifNoneMatch?: string;
    }
    interface S3DeleteOptions extends S3CommonOptions {
        versionId?: string;
        ifMatch?: string;
        bypassGovernanceRetention?: boolean;
        mfa?: string;
    }
    interface S3DeleteManyOptions extends S3CommonOptions {
        /** Report only errors. */
        quiet?: boolean;
        checksum?: S3ChecksumAlgorithm | false;
        bypassGovernanceRetention?: boolean;
        mfa?: string;
    }
    interface S3ListOptions extends S3CommonOptions {
        prefix?: string;
        delimiter?: string;
        maxKeys?: number;
        continuationToken?: string;
        startAfter?: string;
        fetchOwner?: boolean;
    }
    interface S3ListVersionsOptions extends S3CommonOptions {
        prefix?: string;
        delimiter?: string;
        maxKeys?: number;
        keyMarker?: string;
        versionIdMarker?: string;
    }
    interface S3ListPartsOptions extends S3SseCOptions {
        maxParts?: number;
        partNumberMarker?: number;
    }
    interface S3ListUploadsOptions extends S3CommonOptions {
        prefix?: string;
        delimiter?: string;
        keyMarker?: string;
        uploadIdMarker?: string;
        maxUploads?: number;
    }
    interface S3PresignOptions {
        /** Seconds, 1..604800, default 900. */
        expiresIn?: number;
        versionId?: string;
        partNumber?: number;
        uploadId?: string;
        /** Signed: the request must send the same Content-Type. */
        contentType?: string;
        responseContentType?: string;
        responseContentDisposition?: string;
        responseContentEncoding?: string;
        responseContentLanguage?: string;
        responseCacheControl?: string;
        responseExpires?: string;
    }

    /** Response header fields; absent ones are omitted. */
    interface S3Head {
        etag?: string;
        versionId?: string;
        contentType?: string;
        contentLength?: number;
        lastModified?: Date;
        cacheControl?: string;
        contentDisposition?: string;
        contentEncoding?: string;
        contentLanguage?: string;
        expires?: string;
        contentRange?: string;
        acceptRanges?: string;
        storageClass?: string;
        serverSideEncryption?: string;
        sseKmsKeyId?: string;
        bucketKeyEnabled?: boolean;
        sseCustomerAlgorithm?: string;
        deleteMarker?: boolean;
        partsCount?: number;
        restore?: string;
        expiration?: string;
        tagCount?: number;
        requestId?: string;
        copySourceVersionId?: string;
        checksumType?: string;
        checksumCRC32?: string;
        checksumCRC32C?: string;
        checksumCRC64NVME?: string;
        checksumSHA1?: string;
        checksumSHA256?: string;
        /** Present for GET and HEAD. */
        metadata?: Record<string, string>;
    }
    interface S3Result {
        etag?: string;
        versionId?: string;
        copySourceVersionId?: string;
        lastModified?: Date;
        bucket?: string;
        key?: string;
        location?: string;
        uploadId?: string;
        partNumber?: number;
        partsCount?: number;
        checksumType?: string;
        checksumCRC32?: string;
        checksumCRC32C?: string;
        checksumCRC64NVME?: string;
        checksumSHA1?: string;
        checksumSHA256?: string;
    }
    /** completeMultipartUpload part, as uploadPart/uploadPartCopy/listParts return it; keep them in ascending partNumber. */
    interface S3PartRef {
        partNumber: number;
        etag: string;
        checksumCRC32?: string;
        checksumCRC32C?: string;
        checksumCRC64NVME?: string;
        checksumSHA1?: string;
        checksumSHA256?: string;
    }
    interface S3Object {
        key: string;
        versionId?: string;
        isLatest?: boolean;
        lastModified?: Date;
        etag?: string;
        size?: number;
        storageClass?: string;
        checksumAlgorithm?: string;
        owner?: { id?: string; displayName?: string };
    }
    /** One listing page; keys and prefixes are already URL-decoded. */
    interface S3ObjectPage {
        bucket: string;
        prefix?: string;
        delimiter?: string;
        keyCount?: number;
        maxKeys?: number;
        isTruncated: boolean;
        nextContinuationToken?: string;
        contents: S3Object[];
        commonPrefixes: string[];
    }
    interface S3VersionPage {
        bucket: string;
        isTruncated: boolean;
        nextKeyMarker?: string;
        nextVersionIdMarker?: string;
        versions: S3Object[];
        deleteMarkers: S3Object[];
        commonPrefixes: string[];
    }
    interface S3PartPage {
        bucket: string;
        isTruncated: boolean;
        nextPartNumberMarker?: number;
        storageClass?: string;
        parts: (S3PartRef & { size?: number; lastModified?: Date })[];
    }
    interface S3UploadPage {
        bucket: string;
        isTruncated: boolean;
        nextKeyMarker?: string;
        nextUploadIdMarker?: string;
        uploads: { key: string; uploadId: string; initiated?: Date; storageClass?: string }[];
        commonPrefixes: string[];
    }
    /** Async iterator over pages, finished after a rejection; one next() at a time (TypeError, rejected). */
    class S3Pager<T> {
        next(): Promise<IteratorResult<T, undefined>>;
        return(): Promise<IteratorResult<T, undefined>>;
        [Symbol.asyncIterator](): this;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
    }

    /** code is the S3 <Code> (HEAD and bodyless errors: NotFound, AccessDenied, ...) or NetworkError, ConnectError, ResolveError, TlsError,
     *  MalformedResponse, CredentialsError, InvalidInput, ResponseTooLarge, ChecksumMismatch; status is 0 for all of these. */
    class S3Error extends Error {
        constructor(code?: string, message?: string);
        code: string;
        status: number;
        attempts?: number;
        requestId?: string;
        hostId?: string;
        resource?: string;
        bucketRegion?: string;
    }

    /** Thread-safe connection reuse (idle <= 4 s, 16 per client). Each call runs on a worker; close() drops idle connections. */
    class S3Client implements DynResource {
        constructor(opts?: S3ClientOptions);
        /** body streams the object; a checksum mismatch errors the stream at its end. */
        getObject(bucket: string, key: string, opts?: S3GetOptions): Promise<S3Head & { body: ReadableStream<Uint8Array> }>;
        getObjectBytes(bucket: string, key: string, opts?: S3GetBytesOptions): Promise<S3Head & { body: Uint8Array }>;
        headObject(bucket: string, key: string, opts?: S3ReadOptions): Promise<S3Head>;
        /** One request, at most 5 GiB; contentLength is mandatory for a stream. */
        putObject(bucket: string, key: string, body: S3Body, opts?: S3PutOptions): Promise<S3Head>;
        /** One request from a regular file; plain http sends it with sendfile (no copy into user space). */
        putFile(bucket: string, key: string, path: string, opts?: S3PutOptions): Promise<S3Head>;
        /** PutObject when the body fits one part, else parallel multipart (at most 10000 parts); aborts the upload on any failure. */
        upload(bucket: string, key: string, body: S3Body, opts?: S3UploadOptions): Promise<S3Head & S3Result>;
        uploadFile(bucket: string, key: string, path: string, opts?: S3UploadOptions): Promise<S3Head & S3Result>;
        deleteObject(bucket: string, key: string, opts?: S3DeleteOptions): Promise<S3Head>;
        /** 1..1000 objects; per-object failures are listed in errors, not rejected. */
        deleteObjects(bucket: string, objects: (string | { key: string; versionId?: string })[], opts?: S3DeleteManyOptions): Promise<{ deleted: { key: string; versionId?: string; deleteMarker?: boolean; deleteMarkerVersionId?: string }[]; errors: { key: string; code: string; message?: string; versionId?: string }[] }>;
        /** A 200 carrying <Error> is an error (retried when retryable); same for uploadPartCopy and completeMultipartUpload. */
        copyObject(bucket: string, key: string, source: S3CopySource, opts?: S3CopyOptions): Promise<S3Result>;
        createMultipartUpload(bucket: string, key: string, opts?: S3CreateOptions): Promise<S3Result>;
        uploadPart(bucket: string, key: string, uploadId: string, partNumber: number, body: S3Body, opts?: S3PartOptions): Promise<S3Head & S3PartRef>;
        uploadPartCopy(bucket: string, key: string, uploadId: string, partNumber: number, source: S3CopySource, opts?: S3PartCopyOptions): Promise<S3Result>;
        completeMultipartUpload(bucket: string, key: string, uploadId: string, parts: S3PartRef[], opts?: S3CompleteOptions): Promise<S3Result>;
        abortMultipartUpload(bucket: string, key: string, uploadId: string, opts?: S3CommonOptions): Promise<S3Head>;
        listObjectsV2(bucket: string, opts?: S3ListOptions): Promise<S3ObjectPage>;
        listObjectVersions(bucket: string, opts?: S3ListVersionsOptions): Promise<S3VersionPage>;
        listParts(bucket: string, key: string, uploadId: string, opts?: S3ListPartsOptions): Promise<S3PartPage>;
        listMultipartUploads(bucket: string, opts?: S3ListUploadsOptions): Promise<S3UploadPage>;
        paginateObjects(bucket: string, opts?: S3ListOptions): S3Pager<S3ObjectPage>;
        paginateVersions(bucket: string, opts?: S3ListVersionsOptions): S3Pager<S3VersionPage>;
        paginateParts(bucket: string, key: string, uploadId: string, opts?: S3ListPartsOptions): S3Pager<S3PartPage>;
        paginateUploads(bucket: string, opts?: S3ListUploadsOptions): S3Pager<S3UploadPage>;
        /** Query-signed URL; credentials may be fetched first. */
        presign(method: "GET" | "PUT" | "HEAD" | "DELETE" | "POST", bucket: string, key: string, opts?: S3PresignOptions): Promise<string>;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
