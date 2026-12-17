#ifndef OTELK_H
#define OTELK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OTELK_OK = 0,
    OTELK_ERR_INVAL = -1,
    OTELK_ERR_PROTO = -2,
    OTELK_ERR_OVERFLOW = -3,
    OTELK_ERR_NOMEM = -4,
    OTELK_ERR_LIMIT = -5
} otelk_err_t;

#define OTELK_FLAG_SAMPLED 0x01u
#define OTELK_TRACEPARENT_LEN 55u
#define OTELK_TRACESTATE_MAX_ENTRIES 32u

#define OTELK_SPAN_KIND_UNSPECIFIED 0u
#define OTELK_SPAN_KIND_INTERNAL 1u
#define OTELK_SPAN_KIND_SERVER 2u
#define OTELK_SPAN_KIND_CLIENT 3u
#define OTELK_SPAN_KIND_PRODUCER 4u
#define OTELK_SPAN_KIND_CONSUMER 5u

#define OTELK_STATUS_UNSET 0u
#define OTELK_STATUS_OK 1u
#define OTELK_STATUS_ERROR 2u

#define OTELK_AGG_TEMPORALITY_UNSPECIFIED 0u
#define OTELK_AGG_TEMPORALITY_DELTA 1u
#define OTELK_AGG_TEMPORALITY_CUMULATIVE 2u

typedef struct {
    uint8_t* p;
    size_t len;
    size_t cap;
} otelk_buf_t;

typedef struct {
    uint8_t version;
    uint8_t trace_id[16];
    uint8_t span_id[8];
    uint8_t flags;
} otelk_traceparent_t;

typedef struct {
    const char* key;
    size_t key_len;
    const char* val;
    size_t val_len;
} otelk_tracestate_entry_t;

typedef enum {
    OTELK_ATTR_STR = 0,
    OTELK_ATTR_BOOL = 1,
    OTELK_ATTR_INT = 2,
    OTELK_ATTR_DOUBLE = 3
} otelk_attr_kind_t;

typedef struct {
    const char* key;
    size_t key_len;
    otelk_attr_kind_t kind;
    union {
        struct {
            const char* p;
            size_t len;
        } str;
        int b;
        int64_t i64;
        double f64;
    } v;
} otelk_attr_t;

typedef struct {
    const char* name;
    size_t name_len;
    uint64_t time_unix_nano;
    const otelk_attr_t* attrs;
    size_t nattrs;
} otelk_event_t;

typedef struct {
    uint8_t trace_id[16];
    uint8_t span_id[8];
    uint8_t parent_span_id[8];
    uint8_t has_parent;
    uint8_t kind;
    uint8_t status_code;
    const char* name;
    size_t name_len;
    uint64_t start_time_unix_nano;
    uint64_t end_time_unix_nano;
    const char* status_msg;
    size_t status_msg_len;
    const otelk_attr_t* attrs;
    size_t nattrs;
    const otelk_event_t* events;
    size_t nevents;
} otelk_span_t;

typedef enum {
    OTELK_METRIC_GAUGE = 0,
    OTELK_METRIC_SUM = 1,
    OTELK_METRIC_HISTOGRAM = 2
} otelk_metric_kind_t;

typedef struct {
    const char* name;
    size_t name_len;
    const char* description;
    size_t description_len;
    const char* unit;
    size_t unit_len;
    otelk_metric_kind_t kind;
    uint64_t start_time_unix_nano;
    uint64_t time_unix_nano;
    uint8_t is_monotonic;
    double value;
    const double* bounds;
    size_t nbounds;
    const uint64_t* counts;
    size_t ncounts;
    uint64_t count;
    double sum;
    const otelk_attr_t* attrs;
    size_t nattrs;
} otelk_metric_t;

typedef struct {
    uint64_t time_unix_nano;
    uint8_t severity_number;
    uint8_t has_trace;
    uint8_t trace_flags;
    const char* severity_text;
    size_t severity_text_len;
    const char* body;
    size_t body_len;
    uint8_t trace_id[16];
    uint8_t span_id[8];
    const otelk_attr_t* attrs;
    size_t nattrs;
} otelk_log_t;

/* Growable byte buffer; caller owns backing memory and must call otelk_buf_free. */
void otelk_buf_init(otelk_buf_t* b);
void otelk_buf_free(otelk_buf_t* b);
void otelk_buf_reset(otelk_buf_t* b);
otelk_err_t otelk_buf_reserve(otelk_buf_t* b, size_t extra);
otelk_err_t otelk_buf_put_u8(otelk_buf_t* b, uint8_t v);
otelk_err_t otelk_buf_put_bytes(otelk_buf_t* b, const void* data, size_t len);
otelk_err_t otelk_buf_put_varint(otelk_buf_t* b, uint64_t v);
otelk_err_t otelk_buf_put_fixed64(otelk_buf_t* b, uint64_t v);
otelk_err_t otelk_buf_put_double(otelk_buf_t* b, double v);
otelk_err_t otelk_buf_put_tag(otelk_buf_t* b, uint32_t field_num, uint32_t wire_type);
otelk_err_t otelk_buf_put_ld_bytes(otelk_buf_t* b, uint32_t field_num, const void* data, size_t len);
otelk_err_t otelk_buf_put_ld_str(otelk_buf_t* b, uint32_t field_num, const char* s, size_t len);

/* Parse W3C Trace Context Level 1 traceparent header into out. */
otelk_err_t otelk_parse_traceparent(const char* s, size_t len, otelk_traceparent_t* out);

/* Format canonical 55-char lowercase W3C traceparent plus NUL terminator into out. */
otelk_err_t otelk_format_traceparent(const otelk_traceparent_t* tp, char out[56]);

/* Generate cryptographically random non-zero 16-byte trace ID or 8-byte span ID. */
otelk_err_t otelk_gen_trace_id(uint8_t out[16]);
otelk_err_t otelk_gen_span_id(uint8_t out[8]);

/* Parse W3C tracestate header as zero-copy views into s; rejects duplicates and >32 entries. */
otelk_err_t otelk_parse_tracestate(const char* s, size_t len,
    otelk_tracestate_entry_t* out, size_t cap, size_t* out_count);

/* Format validated W3C tracestate entries into out buffer. */
otelk_err_t otelk_format_tracestate(const otelk_tracestate_entry_t* entries, size_t nentries,
    otelk_buf_t* out);

/* Deterministic OTel TraceIdRatio sampler using lower 56 bits of trace_id. */
int otelk_sample_ratio_decision(const uint8_t trace_id[16], double ratio);

/* Binary search returning smallest i with val <= bounds[i], or nbounds for +Inf/NaN. */
size_t otelk_histogram_bucket(double val, const double* bounds, size_t nbounds);

/* Encode ExportTraceServiceRequest OTLP/Protobuf v1 payload into out. */
otelk_err_t otelk_encode_otlp_traces(const otelk_attr_t* resource_attrs, size_t nres,
    const char* scope_name, const char* scope_version,
    const otelk_span_t* spans, size_t nspans, otelk_buf_t* out);

/* Encode ExportMetricsServiceRequest OTLP/Protobuf v1 payload into out. */
otelk_err_t otelk_encode_otlp_metrics(const otelk_attr_t* resource_attrs, size_t nres,
    const char* scope_name, const char* scope_version,
    const otelk_metric_t* metrics, size_t nmetrics, otelk_buf_t* out);

/* Encode ExportLogsServiceRequest OTLP/Protobuf v1 payload into out. */
otelk_err_t otelk_encode_otlp_logs(const otelk_attr_t* resource_attrs, size_t nres,
    const char* scope_name, const char* scope_version,
    const otelk_log_t* logs, size_t nlogs, otelk_buf_t* out);

#ifdef __cplusplus
}
#endif

#endif
