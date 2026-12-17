#ifndef MQTTK_H
#define MQTTK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MQTTK_OK = 0,
    MQTTK_MORE = 1,
    MQTTK_ERR_PROTO = -1,
    MQTTK_ERR_OVERFLOW = -2,
    MQTTK_ERR_NOMEM = -3,
    MQTTK_ERR_INVAL = -4,
    MQTTK_ERR_LIMIT = -5
} mqttk_err_t;

#define MQTTK_VER_311 4u
#define MQTTK_VER_50 5u

#define MQTTK_VBI_MAX 268435455u
#define MQTTK_MAX_STR_LEN 65535u
#define MQTTK_DEFAULT_PORT 1883u
#define MQTTK_DEFAULT_TLS_PORT 8883u

#define MQTTK_PKT_CONNECT 1u
#define MQTTK_PKT_CONNACK 2u
#define MQTTK_PKT_PUBLISH 3u
#define MQTTK_PKT_PUBACK 4u
#define MQTTK_PKT_PUBREC 5u
#define MQTTK_PKT_PUBREL 6u
#define MQTTK_PKT_PUBCOMP 7u
#define MQTTK_PKT_SUBSCRIBE 8u
#define MQTTK_PKT_SUBACK 9u
#define MQTTK_PKT_UNSUBSCRIBE 10u
#define MQTTK_PKT_UNSUBACK 11u
#define MQTTK_PKT_PINGREQ 12u
#define MQTTK_PKT_PINGRESP 13u
#define MQTTK_PKT_DISCONNECT 14u
#define MQTTK_PKT_AUTH 15u

typedef struct {
    const char* p;
    size_t len;
} mqttk_str_t;

typedef struct {
    uint8_t* p;
    size_t len;
    size_t cap;
} mqttk_buf_t;

typedef struct {
    uint8_t type;
    uint8_t flags;
    const uint8_t* body;
    size_t body_len;
} mqttk_pkt_t;

typedef struct {
    uint8_t version;
    uint8_t clean_session;
    uint16_t keep_alive;
    const char* client_id;
    size_t client_id_len;
    const char* username;
    size_t username_len;
    const uint8_t* password;
    size_t password_len;
    const char* will_topic;
    size_t will_topic_len;
    const uint8_t* will_payload;
    size_t will_payload_len;
    uint8_t will_qos;
    uint8_t will_retain;
    uint32_t session_expiry;
    uint8_t has_session_expiry;
} mqttk_connect_opts_t;

typedef struct {
    uint8_t session_present;
    uint8_t reason_code;
    uint16_t keep_alive;
    uint32_t max_pkt_size;
    uint16_t topic_alias_max;
    uint8_t has_keep_alive;
    uint8_t has_max_pkt_size;
    uint8_t has_topic_alias_max;
} mqttk_connack_t;

typedef struct {
    const char* topic;
    size_t topic_len;
    const uint8_t* payload;
    size_t payload_len;
    uint8_t qos;
    uint8_t retain;
    uint8_t dup;
    uint16_t packet_id;
    const char* response_topic;
    size_t response_topic_len;
    const char* content_type;
    size_t content_type_len;
    uint32_t message_expiry;
    uint8_t has_message_expiry;
} mqttk_publish_t;

typedef struct {
    uint16_t packet_id;
    uint8_t reason_code;
} mqttk_ack_t;

typedef struct {
    const char* filter;
    size_t filter_len;
    uint8_t qos;
} mqttk_sub_t;

typedef struct {
    uint16_t packet_id;
    const uint8_t* reason_codes;
    size_t count;
} mqttk_suback_t;

typedef struct {
    uint16_t packet_id;
    const uint8_t* reason_codes;
    size_t count;
} mqttk_unsuback_t;

void mqttk_buf_init(mqttk_buf_t* b);
void mqttk_buf_free(mqttk_buf_t* b);
void mqttk_buf_reset(mqttk_buf_t* b);
mqttk_err_t mqttk_buf_reserve(mqttk_buf_t* b, size_t extra);
mqttk_err_t mqttk_buf_put_u8(mqttk_buf_t* b, uint8_t v);
mqttk_err_t mqttk_buf_put_u16be(mqttk_buf_t* b, uint16_t v);
mqttk_err_t mqttk_buf_put_u32be(mqttk_buf_t* b, uint32_t v);
mqttk_err_t mqttk_buf_put_bytes(mqttk_buf_t* b, const void* data, size_t len);
mqttk_err_t mqttk_buf_put_utf8(mqttk_buf_t* b, const char* s, size_t len);

/* Encode a Variable Byte Integer (0..268435455) into 1..4 bytes. */
mqttk_err_t mqttk_vbi_encode(uint32_t v, uint8_t out[4], size_t* out_len);

/* Decode a canonical Variable Byte Integer; returns MQTTK_MORE if incomplete. */
mqttk_err_t mqttk_vbi_decode(const uint8_t* p, size_t len, uint32_t* out_v, size_t* consumed);

/* Frame one MQTT control packet; out->body borrows buf and validates fixed-header flags. */
mqttk_err_t mqttk_pkt_next(const uint8_t* buf, size_t len, uint32_t max_pkt_bytes,
    size_t* consumed, mqttk_pkt_t* out);

/* Validate an MQTT topic name (non-empty, <= 65535, no NUL, no '+' or '#'). */
int mqttk_topic_name_valid(const char* s, size_t len);

/* Validate an MQTT topic filter per MQTT 3.1.1/5.0 section 4.7. */
int mqttk_topic_filter_valid(const char* s, size_t len);

/* Match a topic name against a topic filter per MQTT section 4.7 including '$'-topic rules. */
int mqttk_topic_match(const char* filter, size_t flen, const char* topic, size_t tlen);

mqttk_err_t mqttk_encode_connect(mqttk_buf_t* out, const mqttk_connect_opts_t* opts);
mqttk_err_t mqttk_decode_connack(const mqttk_pkt_t* pkt, uint8_t version, mqttk_connack_t* out);

mqttk_err_t mqttk_encode_publish(mqttk_buf_t* out, uint8_t version, const mqttk_publish_t* pub);

/* Decode a PUBLISH packet; topic, payload, response_topic, content_type borrow pkt->body. */
mqttk_err_t mqttk_decode_publish(const mqttk_pkt_t* pkt, uint8_t version, mqttk_publish_t* out);

mqttk_err_t mqttk_encode_puback(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    uint8_t reason_code);
mqttk_err_t mqttk_encode_pubrec(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    uint8_t reason_code);
mqttk_err_t mqttk_encode_pubrel(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    uint8_t reason_code);
mqttk_err_t mqttk_encode_pubcomp(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    uint8_t reason_code);
mqttk_err_t mqttk_decode_ack(const mqttk_pkt_t* pkt, uint8_t version, mqttk_ack_t* out);

mqttk_err_t mqttk_encode_subscribe(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    const mqttk_sub_t* subs, size_t nsubs);

/* Decode a SUBACK packet; out->reason_codes borrows pkt->body. */
mqttk_err_t mqttk_decode_suback(const mqttk_pkt_t* pkt, uint8_t version, mqttk_suback_t* out);

mqttk_err_t mqttk_encode_unsubscribe(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    const mqttk_str_t* filters, size_t nfilters);

/* Decode an UNSUBACK packet; out->reason_codes borrows pkt->body in MQTT 5.0. */
mqttk_err_t mqttk_decode_unsuback(const mqttk_pkt_t* pkt, uint8_t version, mqttk_unsuback_t* out);

mqttk_err_t mqttk_encode_pingreq(mqttk_buf_t* out);
mqttk_err_t mqttk_encode_pingresp(mqttk_buf_t* out);
mqttk_err_t mqttk_encode_disconnect(mqttk_buf_t* out, uint8_t version, uint8_t reason_code);

#ifdef __cplusplus
}
#endif

#endif
