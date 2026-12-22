#include "grpck.h"

#include <string.h>

static inline uint32_t h2_rd_u24be(const uint8_t* p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static inline uint32_t h2_rd_u32be(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

grpck_err_t grpck_h2_frame_next(const uint8_t* buf, size_t len,
    uint32_t max_frame_size, size_t* consumed, grpck_h2_frame_t* out)
{
    uint32_t flen;
    uint32_t limit;

    if (!consumed || !out || (len > 0u && !buf))
        return GRPCK_ERR_INVAL;
    if (len < GRPCK_H2_FRAME_HDR_LEN)
        return GRPCK_MORE;

    flen = h2_rd_u24be(buf);
    limit = max_frame_size ? max_frame_size : GRPCK_H2_DEFAULT_MAX_FRAME_SIZE;
    if (flen > limit)
        return GRPCK_ERR_FRAME_SIZE;
    if (len - GRPCK_H2_FRAME_HDR_LEN < (size_t)flen)
        return GRPCK_MORE;

    out->length = flen;
    out->type = buf[3];
    out->flags = buf[4];
    out->stream_id = h2_rd_u32be(buf + 5) & 0x7fffffffu;
    out->payload = buf + GRPCK_H2_FRAME_HDR_LEN;
    *consumed = GRPCK_H2_FRAME_HDR_LEN + (size_t)flen;
    return GRPCK_OK;
}

grpck_err_t grpck_h2_strip_padding(const grpck_h2_frame_t* f,
    const uint8_t** data, size_t* data_len)
{
    const uint8_t* p;
    size_t rem;
    size_t pad_len = 0u;

    if (!f || !data || !data_len || (f->length > 0u && !f->payload))
        return GRPCK_ERR_INVAL;

    p = f->payload;
    rem = (size_t)f->length;

    if ((f->flags & GRPCK_H2_FLAG_PADDED) != 0u) {
        if (rem < 1u)
            return GRPCK_ERR_PROTO;
        pad_len = (size_t)p[0];
        p++;
        rem--;
    }

    if (f->type == GRPCK_H2_HEADERS && (f->flags & GRPCK_H2_FLAG_PRIORITY) != 0u) {
        if (rem < 5u)
            return GRPCK_ERR_PROTO;
        p += 5u;
        rem -= 5u;
    }

    if (pad_len > rem)
        return GRPCK_ERR_PROTO;

    *data = p;
    *data_len = rem - pad_len;
    return GRPCK_OK;
}

grpck_err_t grpck_h2_write_frame(grpck_buf_t* out, uint8_t type, uint8_t flags,
    uint32_t stream_id, const uint8_t* payload, uint32_t length)
{
    grpck_err_t err;

    if (!out || (length > 0u && !payload))
        return GRPCK_ERR_INVAL;
    if (length > GRPCK_H2_MAX_FRAME_SIZE_LIMIT)
        return GRPCK_ERR_FRAME_SIZE;

    err = grpck_buf_reserve(out, GRPCK_H2_FRAME_HDR_LEN + (size_t)length);
    if (err != GRPCK_OK)
        return err;

    err = grpck_buf_put_u24be(out, length);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u8(out, type);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u8(out, flags);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u32be(out, stream_id & 0x7fffffffu);
    if (err != GRPCK_OK)
        return err;
    if (length > 0u) {
        err = grpck_buf_put_bytes(out, payload, (size_t)length);
        if (err != GRPCK_OK)
            return err;
    }
    return GRPCK_OK;
}

grpck_err_t grpck_h2_write_settings(grpck_buf_t* out,
    const grpck_h2_setting_t* settings, size_t count)
{
    size_t i;
    uint32_t length;
    grpck_err_t err;

    if (!out || (count > 0u && !settings))
        return GRPCK_ERR_INVAL;
    if (count > GRPCK_H2_MAX_FRAME_SIZE_LIMIT / 6u)
        return GRPCK_ERR_FRAME_SIZE;

    length = (uint32_t)(count * 6u);
    err = grpck_buf_reserve(out, GRPCK_H2_FRAME_HDR_LEN + (size_t)length);
    if (err != GRPCK_OK)
        return err;

    err = grpck_buf_put_u24be(out, length);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u8(out, GRPCK_H2_SETTINGS);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u8(out, 0u);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u32be(out, 0u);
    if (err != GRPCK_OK)
        return err;

    for (i = 0; i < count; i++) {
        err = grpck_buf_put_u16be(out, settings[i].id);
        if (err != GRPCK_OK)
            return err;
        err = grpck_buf_put_u32be(out, settings[i].val);
        if (err != GRPCK_OK)
            return err;
    }
    return GRPCK_OK;
}

grpck_err_t grpck_h2_write_settings_ack(grpck_buf_t* out)
{
    return grpck_h2_write_frame(out, GRPCK_H2_SETTINGS, GRPCK_H2_FLAG_ACK,
        0u, NULL, 0u);
}

grpck_err_t grpck_h2_write_ping(grpck_buf_t* out, uint8_t ack,
    const uint8_t opaque[8])
{
    if (!opaque)
        return GRPCK_ERR_INVAL;
    return grpck_h2_write_frame(out, GRPCK_H2_PING,
        ack ? GRPCK_H2_FLAG_ACK : 0u, 0u, opaque, 8u);
}

grpck_err_t grpck_h2_write_window_update(grpck_buf_t* out, uint32_t stream_id,
    uint32_t increment)
{
    uint8_t payload[4];
    uint32_t v;

    if (increment == 0u || increment > GRPCK_H2_MAX_WINDOW_SIZE)
        return GRPCK_ERR_INVAL;
    v = increment & 0x7fffffffu;
    payload[0] = (uint8_t)(v >> 24);
    payload[1] = (uint8_t)(v >> 16);
    payload[2] = (uint8_t)(v >> 8);
    payload[3] = (uint8_t)v;
    return grpck_h2_write_frame(out, GRPCK_H2_WINDOW_UPDATE, 0u,
        stream_id, payload, 4u);
}

grpck_err_t grpck_h2_write_rst_stream(grpck_buf_t* out, uint32_t stream_id,
    uint32_t err_code)
{
    uint8_t payload[4];

    if (stream_id == 0u)
        return GRPCK_ERR_INVAL;
    payload[0] = (uint8_t)(err_code >> 24);
    payload[1] = (uint8_t)(err_code >> 16);
    payload[2] = (uint8_t)(err_code >> 8);
    payload[3] = (uint8_t)err_code;
    return grpck_h2_write_frame(out, GRPCK_H2_RST_STREAM, 0u,
        stream_id, payload, 4u);
}

grpck_err_t grpck_h2_write_goaway(grpck_buf_t* out, uint32_t last_stream_id,
    uint32_t err_code, const uint8_t* debug, size_t debug_len)
{
    uint32_t length;
    grpck_err_t err;

    if (!out || (debug_len > 0u && !debug))
        return GRPCK_ERR_INVAL;
    if (debug_len > GRPCK_H2_MAX_FRAME_SIZE_LIMIT - 8u)
        return GRPCK_ERR_FRAME_SIZE;

    length = 8u + (uint32_t)debug_len;
    err = grpck_buf_reserve(out, GRPCK_H2_FRAME_HDR_LEN + (size_t)length);
    if (err != GRPCK_OK)
        return err;

    err = grpck_buf_put_u24be(out, length);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u8(out, GRPCK_H2_GOAWAY);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u8(out, 0u);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u32be(out, 0u);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u32be(out, last_stream_id & 0x7fffffffu);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u32be(out, err_code);
    if (err != GRPCK_OK)
        return err;
    if (debug_len > 0u) {
        err = grpck_buf_put_bytes(out, debug, debug_len);
        if (err != GRPCK_OK)
            return err;
    }
    return GRPCK_OK;
}

grpck_err_t grpck_h2_write_headers(grpck_buf_t* out, uint32_t stream_id,
    uint8_t end_stream, const uint8_t* block, size_t block_len,
    uint32_t max_frame_size)
{
    uint32_t mfs;
    size_t off = 0u;
    uint8_t first_flags;
    grpck_err_t err;

    if (!out || stream_id == 0u || (block_len > 0u && !block))
        return GRPCK_ERR_INVAL;

    mfs = max_frame_size ? max_frame_size : GRPCK_H2_DEFAULT_MAX_FRAME_SIZE;
    if (mfs > GRPCK_H2_MAX_FRAME_SIZE_LIMIT)
        mfs = GRPCK_H2_MAX_FRAME_SIZE_LIMIT;

    first_flags = end_stream ? GRPCK_H2_FLAG_END_STREAM : 0u;
    if (block_len <= (size_t)mfs) {
        return grpck_h2_write_frame(out, GRPCK_H2_HEADERS,
            (uint8_t)(first_flags | GRPCK_H2_FLAG_END_HEADERS),
            stream_id, block, (uint32_t)block_len);
    }

    err = grpck_h2_write_frame(out, GRPCK_H2_HEADERS, first_flags,
        stream_id, block, mfs);
    if (err != GRPCK_OK)
        return err;
    off = (size_t)mfs;

    while (off < block_len) {
        size_t rem = block_len - off;
        uint32_t chunk = (rem > (size_t)mfs) ? mfs : (uint32_t)rem;
        uint8_t flags = (off + (size_t)chunk == block_len)
            ? GRPCK_H2_FLAG_END_HEADERS
            : 0u;
        err = grpck_h2_write_frame(out, GRPCK_H2_CONTINUATION, flags,
            stream_id, block + off, chunk);
        if (err != GRPCK_OK)
            return err;
        off += (size_t)chunk;
    }
    return GRPCK_OK;
}

grpck_err_t grpck_h2_write_data(grpck_buf_t* out, uint32_t stream_id,
    uint8_t end_stream, const uint8_t* data, size_t data_len,
    uint32_t max_frame_size)
{
    uint32_t mfs;
    size_t off = 0u;
    grpck_err_t err;

    if (!out || stream_id == 0u || (data_len > 0u && !data))
        return GRPCK_ERR_INVAL;

    mfs = max_frame_size ? max_frame_size : GRPCK_H2_DEFAULT_MAX_FRAME_SIZE;
    if (mfs > GRPCK_H2_MAX_FRAME_SIZE_LIMIT)
        mfs = GRPCK_H2_MAX_FRAME_SIZE_LIMIT;

    if (data_len == 0u) {
        return grpck_h2_write_frame(out, GRPCK_H2_DATA,
            end_stream ? GRPCK_H2_FLAG_END_STREAM : 0u,
            stream_id, NULL, 0u);
    }

    while (off < data_len) {
        size_t rem = data_len - off;
        uint32_t chunk = (rem > (size_t)mfs) ? mfs : (uint32_t)rem;
        uint8_t flags = (end_stream && off + (size_t)chunk == data_len)
            ? GRPCK_H2_FLAG_END_STREAM
            : 0u;
        err = grpck_h2_write_frame(out, GRPCK_H2_DATA, flags,
            stream_id, data + off, chunk);
        if (err != GRPCK_OK)
            return err;
        off += (size_t)chunk;
    }
    return GRPCK_OK;
}

grpck_err_t grpck_h2_window_add(int64_t* win, uint32_t inc)
{
    if (!win)
        return GRPCK_ERR_INVAL;
    if (inc == 0u || inc > GRPCK_H2_MAX_WINDOW_SIZE)
        return GRPCK_ERR_FLOW;
    if (*win > (int64_t)GRPCK_H2_MAX_WINDOW_SIZE - (int64_t)inc)
        return GRPCK_ERR_FLOW;
    *win += (int64_t)inc;
    return GRPCK_OK;
}
