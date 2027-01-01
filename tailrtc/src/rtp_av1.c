#include "tailrtc_internal.h"

#include <string.h>

#define AV1_OBU_SEQ_HDR 1u
#define AV1_OBU_TD      2u
#define AV1_OBU_PADDING 15u
#define AV1_MAX_OBUS    128u

typedef struct {
    uint8_t hdr;
    uint8_t ext;
    uint8_t has_ext;
    const uint8_t *payload;
    size_t payload_len;
} av1_obu_t;

static int read_leb128(const uint8_t *buf, size_t len, size_t *off_io, uint64_t *val_out) {
    uint64_t val = 0;
    size_t off = *off_io;
    for (int i = 0; i < 8; i++) {
        if (off >= len) return -1;
        uint8_t b = buf[off++];
        val |= ((uint64_t)(b & 0x7Fu)) << (i * 7);
        if ((b & 0x80u) == 0) {
            *off_io = off;
            *val_out = val;
            return 0;
        }
    }
    return -1;
}

static size_t leb128_size(size_t v) {
    size_t n = 1;
    while (v >= 0x80u) {
        v >>= 7;
        n++;
    }
    return n;
}

static size_t write_leb128(uint8_t *dst, size_t v) {
    size_t n = 0;
    do {
        uint8_t b = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        if (v > 0) b |= 0x80u;
        dst[n++] = b;
    } while (v > 0);
    return n;
}

static size_t parse_obus(const uint8_t *data, size_t len,
                         av1_obu_t *out, size_t max_obus, int *has_seq_hdr) {
    size_t off = 0;
    size_t count = 0;
    if (has_seq_hdr) *has_seq_hdr = 0;

    while (off < len && count < max_obus) {
        uint8_t raw_hdr = data[off++];
        uint8_t obu_type = (uint8_t)((raw_hdr >> 3) & 0x0Fu);
        uint8_t has_ext = (uint8_t)((raw_hdr >> 2) & 0x01u);
        uint8_t has_size = (uint8_t)((raw_hdr >> 1) & 0x01u);
        uint8_t ext = 0;
        if (has_ext) {
            if (off >= len) break;
            ext = data[off++];
        }

        size_t pay_len = 0;
        if (has_size) {
            uint64_t sz = 0;
            if (read_leb128(data, len, &off, &sz) != 0 || sz > len - off) break;
            pay_len = (size_t)sz;
        } else {
            pay_len = len - off;
        }

        const uint8_t *pay = data + off;
        off += pay_len;

        if (obu_type == AV1_OBU_TD || obu_type == AV1_OBU_PADDING) {
            continue;
        }
        if (obu_type == AV1_OBU_SEQ_HDR && has_seq_hdr) {
            *has_seq_hdr = 1;
        }

        out[count].hdr = (uint8_t)(raw_hdr & ~0x02u); /* strip obu_has_size_field */
        out[count].ext = ext;
        out[count].has_ext = has_ext;
        out[count].payload = pay;
        out[count].payload_len = pay_len;
        count++;
    }
    return count;
}

static size_t obu_wire_len(const av1_obu_t *o) {
    return 1u + (size_t)o->has_ext + o->payload_len;
}

/* Shared two-mode walker: if sender==NULL, only counts packets without emitting. */
static int walk_av1_packets(tailrtc_rtp_sender_t *sender,
                            const tailrtc_video_frame_t *frame,
                            size_t max_pay,
                            tailrtc_rtp_acquire_buf_t acquire,
                            tailrtc_rtp_commit_buf_t commit,
                            void *ctx,
                            uint32_t *out_count) {
    if (!frame || !frame->data || frame->len == 0 || max_pay <= 4u) {
        return -1;
    }

    av1_obu_t obus[AV1_MAX_OBUS];
    int has_seq_hdr = 0;
    size_t n_obus = parse_obus(frame->data, frame->len, obus, AV1_MAX_OBUS, &has_seq_hdr);
    if (n_obus == 0) {
        return -1;
    }

    size_t idx = 0;
    size_t obu_off = 0; /* byte offset within obu_wire_len(&obus[idx]) */
    int first_pkt = 1;
    int emit_n = (has_seq_hdr || frame->is_keyframe) ? 1 : 0;
    uint32_t pkts = 0;
    size_t cap_body = max_pay - 1u; /* reserve 1-byte AV1 aggregation header */

    while (idx < n_obus) {
        int z_bit = (obu_off > 0) ? 1 : 0;
        int n_bit = (first_pkt && emit_n) ? 1 : 0;
        first_pkt = 0;

        /* Collect elements for this RTP packet using W=0 framing. */
        typedef struct {
            size_t obu_idx;
            size_t start_off;
            size_t len;
        } elem_t;
        elem_t elems[AV1_MAX_OBUS];
        size_t n_elems = 0;
        size_t used = 0;
        int y_bit = 0;

        while (idx < n_obus && n_elems < AV1_MAX_OBUS) {
            size_t total = obu_wire_len(&obus[idx]);
            size_t rem = total - obu_off;

            /* Extra bytes required if a previous element is already in this packet (it needs LEB128 len). */
            size_t prev_prefix = (n_elems > 0) ? leb128_size(elems[n_elems - 1].len) : 0u;
            if (used + prev_prefix >= cap_body) {
                y_bit = (obu_off > 0) ? 1 : 0;
                break;
            }
            size_t avail = cap_body - (used + prev_prefix);
            size_t take = rem < avail ? rem : avail;
            if (take == 0) {
                break;
            }

            used += prev_prefix;
            elems[n_elems].obu_idx = idx;
            elems[n_elems].start_off = obu_off;
            elems[n_elems].len = take;
            n_elems++;
            used += take;
            obu_off += take;

            if (obu_off < total) {
                y_bit = 1;
                break;
            }
            idx++;
            obu_off = 0;
            /* Only continue packing into this packet if another OBU fits with length prefix. */
            if (idx < n_obus) {
                size_t next_need = leb128_size(take) + 2u;
                if (used + next_need > cap_body) {
                    break;
                }
            }
        }

        if (n_elems == 0) {
            return -1;
        }
        int marker = (idx >= n_obus && !y_bit) ? 1 : 0;

        if (sender && acquire && commit) {
            size_t buf_cap = 0;
            uint8_t *buf = acquire(ctx, &buf_cap);
            size_t hdr_len = tailrtc_rtp_sender_header_len(sender);
            if (!buf || buf_cap < hdr_len + 1u + used) {
                return -1;
            }
            uint16_t seq = sender->seq++;
            size_t pos = tailrtc_rtp_write_header(sender, buf, marker, seq, frame->rtp_timestamp_90khz);
            /* Aggregation header: Z(7) | Y(6) | W=0(5..4) | N(3) */
            buf[pos++] = (uint8_t)((z_bit ? 0x80u : 0u) |
                                   (y_bit ? 0x40u : 0u) |
                                   (n_bit ? 0x08u : 0u));

            for (size_t e = 0; e < n_elems; e++) {
                if (e + 1 < n_elems) {
                    pos += write_leb128(buf + pos, elems[e].len);
                }
                const av1_obu_t *o = &obus[elems[e].obu_idx];
                size_t o_off = elems[e].start_off;
                size_t o_rem = elems[e].len;
                size_t hdr_bytes = 1u + (size_t)o->has_ext;
                if (o_off == 0 && o_rem > 0) {
                    buf[pos++] = o->hdr;
                    o_off++;
                    o_rem--;
                }
                if (o->has_ext && o_off == 1 && o_rem > 0) {
                    buf[pos++] = o->ext;
                    o_off++;
                    o_rem--;
                }
                if (o_rem > 0) {
                    size_t pay_off = o_off - hdr_bytes;
                    memcpy(buf + pos, o->payload + pay_off, o_rem);
                    pos += o_rem;
                }
            }

            if (commit(ctx, pos) != 0) {
                return -1;
            }
            sender->packets_sent++;
            sender->octets_sent += (uint32_t)(pos - hdr_len);
            sender->last_rtp_ts = frame->rtp_timestamp_90khz;
        }
        pkts++;
    }

    if (out_count) *out_count = pkts;
    return (int)pkts;
}

uint32_t tailrtc_av1_packet_count(const tailrtc_video_frame_t *frame, size_t max_pay) {
    uint32_t count = 0;
    if (walk_av1_packets(NULL, frame, max_pay, NULL, NULL, NULL, &count) < 0) {
        return 0u;
    }
    return count;
}

int tailrtc_av1_packetize_frame(tailrtc_rtp_sender_t *sender,
                                const tailrtc_video_frame_t *frame,
                                tailrtc_rtp_acquire_buf_t acquire,
                                tailrtc_rtp_commit_buf_t commit,
                                void *ctx) {
    if (!sender || !acquire || !commit) return -1;
    size_t max_pay = tailrtc_rtp_effective_max_payload(sender);
    return walk_av1_packets(sender, frame, max_pay, acquire, commit, ctx, NULL);
}
