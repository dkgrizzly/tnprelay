#include "rfb.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_LIBJPEG
#include <jpeglib.h>
#endif

static inline uint32_t le32_to_px(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16);
}

static inline uint32_t cpixel_to_px(const uint8_t *p) {
    /* For XRGB8888 (rshift=16,gshift=8,bshift=0,LE), cpixel is BGR */
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16);
}

static inline uint32_t tpixel_to_px(const uint8_t *p) {
    /* Tight TPIXEL is always R, G, B */
    return ((uint32_t)p[0] << 16) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2]);
}

static void fill_rect(rfb_client_t *c, uint16_t x, uint16_t y,
                      uint16_t w, uint16_t h, uint32_t px) {
    if (!c->fb || x >= c->fb_w || y >= c->fb_h) {
        return;
    }
    if ((uint32_t)x + w > c->fb_w) w = (uint16_t)(c->fb_w - x);
    if ((uint32_t)y + h > c->fb_h) h = (uint16_t)(c->fb_h - y);
    for (uint16_t dy = 0; dy < h; dy++) {
        uint32_t *row = c->fb + (size_t)(y + dy) * c->fb_w + x;
        for (uint16_t dx = 0; dx < w; dx++) {
            row[dx] = px;
        }
    }
}

static void copy_rect_fb(rfb_client_t *c, uint16_t sx, uint16_t sy,
                         uint16_t dx, uint16_t dy, uint16_t w, uint16_t h) {
    if (!c->fb || sx >= c->fb_w || sy >= c->fb_h || dx >= c->fb_w || dy >= c->fb_h) {
        return;
    }
    if ((uint32_t)sx + w > c->fb_w) w = (uint16_t)(c->fb_w - sx);
    if ((uint32_t)sy + h > c->fb_h) h = (uint16_t)(c->fb_h - sy);
    if ((uint32_t)dx + w > c->fb_w) w = (uint16_t)(c->fb_w - dx);
    if ((uint32_t)dy + h > c->fb_h) h = (uint16_t)(c->fb_h - dy);
    if (w == 0 || h == 0) {
        return;
    }
    if (dy > sy) {
        for (int row = (int)h - 1; row >= 0; row--) {
            uint32_t *dst = c->fb + (size_t)(dy + (uint16_t)row) * c->fb_w + dx;
            const uint32_t *src = c->fb + (size_t)(sy + (uint16_t)row) * c->fb_w + sx;
            memmove(dst, src, (size_t)w * sizeof(uint32_t));
        }
    } else {
        for (uint16_t row = 0; row < h; row++) {
            uint32_t *dst = c->fb + (size_t)(dy + row) * c->fb_w + dx;
            const uint32_t *src = c->fb + (size_t)(sy + row) * c->fb_w + sx;
            memmove(dst, src, (size_t)w * sizeof(uint32_t));
        }
    }
}

int rfb_fb_alloc(rfb_client_t *c, uint16_t w, uint16_t h) {
    if (w == 0 || h == 0 || w > 8192u || h > 8192u) {
        return -1;
    }
    uint32_t *nfb = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!nfb) {
        return -1;
    }
    free(c->fb);
    c->fb = nfb;
    c->fb_w = w;
    c->fb_h = h;
    return 0;
}

static int decode_raw(rfb_client_t *c, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    size_t row_bytes = (size_t)w * 4u;
    uint8_t *row_buf = malloc(row_bytes);
    if (!row_buf) {
        return -1;
    }
    for (uint16_t dy = 0; dy < h; dy++) {
        if (rfb_read_exact(c, row_buf, row_bytes) < 0) {
            free(row_buf);
            return -1;
        }
        if ((uint32_t)y + dy < c->fb_h) {
            uint32_t *dst = c->fb + (size_t)(y + dy) * c->fb_w;
            for (uint16_t dx = 0; dx < w; dx++) {
                if ((uint32_t)x + dx < c->fb_w) {
                    dst[x + dx] = le32_to_px(row_buf + (size_t)dx * 4u);
                }
            }
        }
    }
    free(row_buf);
    if (c->on_dirty) {
        c->on_dirty(c, x, y, w, h, c->cb_ctx);
    }
    return 0;
}

static int decode_copyrect(rfb_client_t *c, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    uint8_t sb[4];
    if (rfb_read_exact(c, sb, 4) < 0) {
        return -1;
    }
    uint16_t sx = rfb_get_be16(sb);
    uint16_t sy = rfb_get_be16(sb + 2);
    copy_rect_fb(c, sx, sy, x, y, w, h);
    if (c->on_copyrect) {
        c->on_copyrect(c, sx, sy, x, y, w, h, c->cb_ctx);
    } else if (c->on_dirty) {
        c->on_dirty(c, x, y, w, h, c->cb_ctx);
    }
    return 0;
}

static int decode_rre(rfb_client_t *c, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    uint8_t hdr[8];
    if (rfb_read_exact(c, hdr, 8) < 0) {
        return -1;
    }
    uint32_t nsub = rfb_get_be32(hdr);
    uint32_t bg = le32_to_px(hdr + 4);
    fill_rect(c, x, y, w, h, bg);
    for (uint32_t i = 0; i < nsub; i++) {
        uint8_t sr[12];
        if (rfb_read_exact(c, sr, 12) < 0) {
            return -1;
        }
        uint32_t px = le32_to_px(sr);
        uint16_t sx = rfb_get_be16(sr + 4);
        uint16_t sy = rfb_get_be16(sr + 6);
        uint16_t sw = rfb_get_be16(sr + 8);
        uint16_t sh = rfb_get_be16(sr + 10);
        fill_rect(c, (uint16_t)(x + sx), (uint16_t)(y + sy), sw, sh, px);
    }
    if (c->on_dirty) {
        c->on_dirty(c, x, y, w, h, c->cb_ctx);
    }
    return 0;
}

static int decode_hextile(rfb_client_t *c, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    uint32_t bg = 0, fg = 0;
    uint8_t raw[16 * 16 * 4];

    for (uint16_t ty = 0; ty < h; ty += 16u) {
        uint16_t th = ((uint16_t)(h - ty) < 16u) ? (uint16_t)(h - ty) : 16u;
        for (uint16_t tx = 0; tx < w; tx += 16u) {
            uint16_t tw = ((uint16_t)(w - tx) < 16u) ? (uint16_t)(w - tx) : 16u;
            uint8_t sub = 0;
            if (rfb_read_exact(c, &sub, 1) < 0) {
                return -1;
            }
            if (sub & 0x01u) { /* Raw */
                size_t nb = (size_t)tw * (size_t)th * 4u;
                if (rfb_read_exact(c, raw, nb) < 0) {
                    return -1;
                }
                for (uint16_t dy = 0; dy < th; dy++) {
                    if ((uint32_t)y + ty + dy >= c->fb_h) continue;
                    uint32_t *dst = c->fb + (size_t)(y + ty + dy) * c->fb_w;
                    const uint8_t *rp = raw + (size_t)dy * tw * 4u;
                    for (uint16_t dx = 0; dx < tw; dx++) {
                        if ((uint32_t)x + tx + dx < c->fb_w) {
                            dst[x + tx + dx] = le32_to_px(rp + (size_t)dx * 4u);
                        }
                    }
                }
                continue;
            }
            if (sub & 0x02u) { /* BackgroundSpecified */
                uint8_t b[4];
                if (rfb_read_exact(c, b, 4) < 0) return -1;
                bg = le32_to_px(b);
            }
            fill_rect(c, (uint16_t)(x + tx), (uint16_t)(y + ty), tw, th, bg);
            if (sub & 0x04u) { /* ForegroundSpecified */
                uint8_t b[4];
                if (rfb_read_exact(c, b, 4) < 0) return -1;
                fg = le32_to_px(b);
            }
            if (sub & 0x08u) { /* AnySubrects */
                uint8_t nsub = 0;
                if (rfb_read_exact(c, &nsub, 1) < 0) return -1;
                bool coloured = (sub & 0x10u) != 0u;
                for (uint8_t i = 0; i < nsub; i++) {
                    uint32_t px = fg;
                    if (coloured) {
                        uint8_t b[4];
                        if (rfb_read_exact(c, b, 4) < 0) return -1;
                        px = le32_to_px(b);
                    }
                    uint8_t xywh[2];
                    if (rfb_read_exact(c, xywh, 2) < 0) return -1;
                    uint16_t sx = (uint16_t)((xywh[0] >> 4) & 0x0Fu);
                    uint16_t sy = (uint16_t)(xywh[0] & 0x0Fu);
                    uint16_t sw = (uint16_t)(((xywh[1] >> 4) & 0x0Fu) + 1u);
                    uint16_t sh = (uint16_t)((xywh[1] & 0x0Fu) + 1u);
                    fill_rect(c, (uint16_t)(x + tx + sx), (uint16_t)(y + ty + sy), sw, sh, px);
                }
            }
        }
    }
    if (c->on_dirty) {
        c->on_dirty(c, x, y, w, h, c->cb_ctx);
    }
    return 0;
}

#ifdef HAVE_ZLIB
static int zlib_inflate_exact(z_stream *zs, const uint8_t *in, size_t in_len,
                              uint8_t **out_buf, size_t *out_len) {
    size_t cap = (in_len > 1024u) ? (in_len * 4u) : 4096u;
    uint8_t *buf = malloc(cap);
    if (!buf) {
        return -1;
    }
    zs->next_in = (Bytef *)(uintptr_t)in;
    zs->avail_in = (uInt)in_len;
    size_t pos = 0;

    for (;;) {
        if (pos == cap) {
            if (cap > 64u * 1024u * 1024u) {
                free(buf);
                return -1;
            }
            size_t ncap = cap * 2u;
            uint8_t *nb = realloc(buf, ncap);
            if (!nb) {
                free(buf);
                return -1;
            }
            buf = nb;
            cap = ncap;
        }
        zs->next_out = buf + pos;
        zs->avail_out = (uInt)(cap - pos);
        int zrc = inflate(zs, Z_SYNC_FLUSH);
        pos = cap - zs->avail_out;
        if (zrc != Z_OK && zrc != Z_STREAM_END && zrc != Z_BUF_ERROR) {
            free(buf);
            return -1;
        }
        if (zs->avail_in == 0 && zs->avail_out > 0) {
            break;
        }
    }
    *out_buf = buf;
    *out_len = pos;
    return 0;
}

static int decode_zrle(rfb_client_t *c, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    if (!c->zrle_init) {
        memset(&c->zrle_zs, 0, sizeof(c->zrle_zs));
        if (inflateInit(&c->zrle_zs) != Z_OK) {
            return -1;
        }
        c->zrle_init = true;
    }
    uint8_t len_b[4];
    if (rfb_read_exact(c, len_b, 4) < 0) {
        return -1;
    }
    uint32_t zlen = rfb_get_be32(len_b);
    if (zlen > 32u * 1024u * 1024u) {
        return -1;
    }
    uint8_t *zbuf = (zlen > 0) ? malloc(zlen) : NULL;
    if (zlen > 0 && (!zbuf || rfb_read_exact(c, zbuf, zlen) < 0)) {
        free(zbuf);
        return -1;
    }

    uint8_t *raw = NULL;
    size_t raw_len = 0;
    int rc = zlib_inflate_exact(&c->zrle_zs, zbuf ? zbuf : (const uint8_t *)"", zlen,
                                &raw, &raw_len);
    free(zbuf);
    if (rc < 0) {
        return -1;
    }

    size_t p = 0;
    uint32_t tile_px[64 * 64];
    for (uint16_t ty = 0; ty < h; ty += 64u) {
        uint16_t th = ((uint16_t)(h - ty) < 64u) ? (uint16_t)(h - ty) : 64u;
        for (uint16_t tx = 0; tx < w; tx += 64u) {
            uint16_t tw = ((uint16_t)(w - tx) < 64u) ? (uint16_t)(w - tx) : 64u;
            size_t npix = (size_t)tw * (size_t)th;
            if (p >= raw_len) {
                free(raw);
                return -1;
            }
            uint8_t sub = raw[p++];
            bool rle = (sub & 0x80u) != 0u;
            uint8_t pal_sz = (uint8_t)(sub & 0x7Fu);

            if (!rle && pal_sz == 0u) {
                /* Raw cpixel */
                if (p + npix * 3u > raw_len) { free(raw); return -1; }
                for (size_t i = 0; i < npix; i++) {
                    tile_px[i] = cpixel_to_px(raw + p + i * 3u);
                }
                p += npix * 3u;
            } else if (!rle && pal_sz == 1u) {
                /* Solid tile */
                if (p + 3u > raw_len) { free(raw); return -1; }
                uint32_t px = cpixel_to_px(raw + p);
                p += 3u;
                for (size_t i = 0; i < npix; i++) tile_px[i] = px;
            } else if (!rle && pal_sz >= 2u && pal_sz <= 16u) {
                /* Packed palette */
                if (p + (size_t)pal_sz * 3u > raw_len) { free(raw); return -1; }
                uint32_t pal[16];
                for (uint8_t i = 0; i < pal_sz; i++) {
                    pal[i] = cpixel_to_px(raw + p + (size_t)i * 3u);
                }
                p += (size_t)pal_sz * 3u;
                unsigned bits = (pal_sz == 2u) ? 1u : ((pal_sz <= 4u) ? 2u : 4u);
                uint8_t mask = (uint8_t)((1u << bits) - 1u);
                size_t row_bytes = ((size_t)tw * bits + 7u) / 8u;
                if (p + row_bytes * th > raw_len) { free(raw); return -1; }
                for (uint16_t dy = 0; dy < th; dy++) {
                    const uint8_t *rb = raw + p + (size_t)dy * row_bytes;
                    for (uint16_t dx = 0; dx < tw; dx++) {
                        unsigned bitpos = (unsigned)dx * bits;
                        unsigned byte_i = bitpos / 8u;
                        unsigned shift = 8u - bits - (bitpos % 8u);
                        uint8_t idx = (uint8_t)((rb[byte_i] >> shift) & mask);
                        tile_px[(size_t)dy * tw + dx] = (idx < pal_sz) ? pal[idx] : 0u;
                    }
                }
                p += row_bytes * th;
            } else if (rle && pal_sz == 0u) {
                /* Plain RLE */
                size_t out_i = 0;
                while (out_i < npix) {
                    if (p + 3u > raw_len) { free(raw); return -1; }
                    uint32_t px = cpixel_to_px(raw + p);
                    p += 3u;
                    size_t run = 1u;
                    uint8_t b;
                    do {
                        if (p >= raw_len) { free(raw); return -1; }
                        b = raw[p++];
                        run += b;
                    } while (b == 255u);
                    if (out_i + run > npix) run = npix - out_i;
                    for (size_t k = 0; k < run; k++) tile_px[out_i++] = px;
                }
            } else if (rle && pal_sz >= 2u) {
                /* Palette RLE */
                uint32_t pal[128];
                if (p + (size_t)pal_sz * 3u > raw_len) { free(raw); return -1; }
                for (uint8_t i = 0; i < pal_sz; i++) {
                    pal[i] = cpixel_to_px(raw + p + (size_t)i * 3u);
                }
                p += (size_t)pal_sz * 3u;
                size_t out_i = 0;
                while (out_i < npix) {
                    if (p >= raw_len) { free(raw); return -1; }
                    uint8_t idx = raw[p++];
                    size_t run = 1u;
                    if (idx & 0x80u) {
                        idx &= 0x7Fu;
                        uint8_t b;
                        do {
                            if (p >= raw_len) { free(raw); return -1; }
                            b = raw[p++];
                            run += b;
                        } while (b == 255u);
                    }
                    uint32_t px = (idx < pal_sz) ? pal[idx] : 0u;
                    if (out_i + run > npix) run = npix - out_i;
                    for (size_t k = 0; k < run; k++) tile_px[out_i++] = px;
                }
            } else {
                free(raw);
                return -1;
            }

            for (uint16_t dy = 0; dy < th; dy++) {
                if ((uint32_t)y + ty + dy >= c->fb_h) continue;
                uint32_t *dst = c->fb + (size_t)(y + ty + dy) * c->fb_w;
                for (uint16_t dx = 0; dx < tw; dx++) {
                    if ((uint32_t)x + tx + dx < c->fb_w) {
                        dst[x + tx + dx] = tile_px[(size_t)dy * tw + dx];
                    }
                }
            }
        }
    }
    free(raw);
    if (c->on_dirty) {
        c->on_dirty(c, x, y, w, h, c->cb_ctx);
    }
    return 0;
}

static int tight_read_compact_len(rfb_client_t *c, size_t *out) {
    uint8_t b = 0;
    size_t len = 0;
    if (rfb_read_exact(c, &b, 1) < 0) return -1;
    len = (size_t)(b & 0x7Fu);
    if (b & 0x80u) {
        if (rfb_read_exact(c, &b, 1) < 0) return -1;
        len |= (size_t)(b & 0x7Fu) << 7;
        if (b & 0x80u) {
            if (rfb_read_exact(c, &b, 1) < 0) return -1;
            len |= (size_t)b << 14;
        }
    }
    *out = len;
    return 0;
}

static int tight_read_data(rfb_client_t *c, int stream_id, size_t raw_len,
                           uint8_t **out_buf, bool *need_free) {
    if (raw_len < 12u) {
        uint8_t *buf = malloc(raw_len ? raw_len : 1u);
        if (!buf) return -1;
        if (raw_len > 0 && rfb_read_exact(c, buf, raw_len) < 0) {
            free(buf);
            return -1;
        }
        *out_buf = buf;
        *need_free = true;
        return 0;
    }
    size_t zlen = 0;
    if (tight_read_compact_len(c, &zlen) < 0 || zlen > 16u * 1024u * 1024u) {
        return -1;
    }
    uint8_t *zbuf = malloc(zlen ? zlen : 1u);
    if (!zbuf || (zlen > 0 && rfb_read_exact(c, zbuf, zlen) < 0)) {
        free(zbuf);
        return -1;
    }
    if (!c->tight_init[stream_id]) {
        memset(&c->tight_zs[stream_id], 0, sizeof(c->tight_zs[stream_id]));
        if (inflateInit(&c->tight_zs[stream_id]) != Z_OK) {
            free(zbuf);
            return -1;
        }
        c->tight_init[stream_id] = true;
    }
    uint8_t *out = malloc(raw_len);
    if (!out) {
        free(zbuf);
        return -1;
    }
    z_stream *zs = &c->tight_zs[stream_id];
    zs->next_in = zbuf;
    zs->avail_in = (uInt)zlen;
    zs->next_out = out;
    zs->avail_out = (uInt)raw_len;
    int zrc = inflate(zs, Z_SYNC_FLUSH);
    free(zbuf);
    if ((zrc != Z_OK && zrc != Z_STREAM_END) || zs->avail_out != 0) {
        free(out);
        return -1;
    }
    *out_buf = out;
    *need_free = true;
    return 0;
}

#ifdef HAVE_LIBJPEG
struct tight_jpeg_err {
    struct jpeg_error_mgr pub;
    jmp_buf jmp;
};

static void tight_jpeg_error_exit(j_common_ptr cinfo) {
    struct tight_jpeg_err *err = (struct tight_jpeg_err *)cinfo->err;
    longjmp(err->jmp, 1);
}

static int decode_tight_jpeg(rfb_client_t *c, uint16_t x, uint16_t y,
                             uint16_t w, uint16_t h) {
    size_t jlen = 0;
    if (tight_read_compact_len(c, &jlen) < 0 || jlen == 0 || jlen > 16u * 1024u * 1024u) {
        return -1;
    }
    uint8_t *jbuf = malloc(jlen);
    if (!jbuf || rfb_read_exact(c, jbuf, jlen) < 0) {
        free(jbuf);
        return -1;
    }

    struct jpeg_decompress_struct cinfo;
    struct tight_jpeg_err jerr;
    uint8_t *scan = NULL;
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = tight_jpeg_error_exit;
    if (setjmp(jerr.jmp)) {
        jpeg_destroy_decompress(&cinfo);
        free(scan);
        free(jbuf);
        return -1;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, jbuf, (unsigned long)jlen);
    jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);

    size_t row_stride = (size_t)cinfo.output_width * 3u;
    scan = malloc(row_stride);
    if (!scan) {
        jpeg_destroy_decompress(&cinfo);
        free(jbuf);
        return -1;
    }
    uint16_t dy = 0;
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW rowptr = scan;
        jpeg_read_scanlines(&cinfo, &rowptr, 1);
        if (dy < h && (uint32_t)y + dy < c->fb_h) {
            uint32_t *dst = c->fb + (size_t)(y + dy) * c->fb_w;
            uint16_t max_dx = (w < cinfo.output_width) ? w : (uint16_t)cinfo.output_width;
            for (uint16_t dx = 0; dx < max_dx; dx++) {
                if ((uint32_t)x + dx < c->fb_w) {
                    dst[x + dx] = tpixel_to_px(scan + (size_t)dx * 3u);
                }
            }
        }
        dy++;
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    free(scan);
    free(jbuf);
    if (c->on_dirty) {
        c->on_dirty(c, x, y, w, h, c->cb_ctx);
    }
    return 0;
}
#endif

static int decode_tight(rfb_client_t *c, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    uint8_t ctrl = 0;
    if (rfb_read_exact(c, &ctrl, 1) < 0) {
        return -1;
    }
    for (int i = 0; i < 4; i++) {
        if ((ctrl & (1u << i)) && c->tight_init[i]) {
            inflateEnd(&c->tight_zs[i]);
            c->tight_init[i] = false;
        }
    }

    uint8_t comp_type = (uint8_t)(ctrl >> 4);
    if (comp_type == 0x08u) {
        /* FillCompression */
        uint8_t rgb[3];
        if (rfb_read_exact(c, rgb, 3) < 0) return -1;
        fill_rect(c, x, y, w, h, tpixel_to_px(rgb));
        if (c->on_dirty) c->on_dirty(c, x, y, w, h, c->cb_ctx);
        return 0;
    }
    if (comp_type == 0x09u) {
        /* JpegCompression */
#ifdef HAVE_LIBJPEG
        return decode_tight_jpeg(c, x, y, w, h);
#else
        return -1;
#endif
    }
    if (comp_type > 0x07u) {
        return -1;
    }

    int stream_id = (int)(comp_type & 0x03u);
    uint8_t filter_id = 0u;
    if (comp_type & 0x04u) {
        if (rfb_read_exact(c, &filter_id, 1) < 0) return -1;
    }

    if (filter_id == 0u) {
        /* CopyFilter: raw TPIXEL RGB24 */
        size_t raw_len = (size_t)w * (size_t)h * 3u;
        uint8_t *data = NULL;
        bool need_free = false;
        if (tight_read_data(c, stream_id, raw_len, &data, &need_free) < 0) return -1;
        for (uint16_t dy = 0; dy < h; dy++) {
            if ((uint32_t)y + dy >= c->fb_h) continue;
            uint32_t *dst = c->fb + (size_t)(y + dy) * c->fb_w;
            const uint8_t *rp = data + (size_t)dy * w * 3u;
            for (uint16_t dx = 0; dx < w; dx++) {
                if ((uint32_t)x + dx < c->fb_w) {
                    dst[x + dx] = tpixel_to_px(rp + (size_t)dx * 3u);
                }
            }
        }
        if (need_free) free(data);
    } else if (filter_id == 1u) {
        /* PaletteFilter */
        uint8_t ncol_m1 = 0;
        if (rfb_read_exact(c, &ncol_m1, 1) < 0) return -1;
        size_t ncol = (size_t)ncol_m1 + 1u;
        uint8_t pal_raw[256 * 3];
        uint32_t pal[256];
        if (rfb_read_exact(c, pal_raw, ncol * 3u) < 0) return -1;
        for (size_t i = 0; i < ncol; i++) {
            pal[i] = tpixel_to_px(pal_raw + i * 3u);
        }
        size_t row_bytes = (ncol <= 2u) ? (((size_t)w + 7u) / 8u) : (size_t)w;
        size_t raw_len = row_bytes * (size_t)h;
        uint8_t *data = NULL;
        bool need_free = false;
        if (tight_read_data(c, stream_id, raw_len, &data, &need_free) < 0) return -1;
        for (uint16_t dy = 0; dy < h; dy++) {
            if ((uint32_t)y + dy >= c->fb_h) continue;
            uint32_t *dst = c->fb + (size_t)(y + dy) * c->fb_w;
            const uint8_t *rb = data + (size_t)dy * row_bytes;
            for (uint16_t dx = 0; dx < w; dx++) {
                uint8_t idx = (ncol <= 2u)
                    ? (uint8_t)((rb[dx / 8u] >> (7u - (dx % 8u))) & 1u)
                    : rb[dx];
                if ((uint32_t)x + dx < c->fb_w) {
                    dst[x + dx] = (idx < ncol) ? pal[idx] : 0u;
                }
            }
        }
        if (need_free) free(data);
    } else if (filter_id == 2u) {
        /* GradientFilter */
        size_t raw_len = (size_t)w * (size_t)h * 3u;
        uint8_t *data = NULL;
        bool need_free = false;
        if (tight_read_data(c, stream_id, raw_len, &data, &need_free) < 0) return -1;
        uint8_t *prev_row = calloc((size_t)w * 3u, 1);
        uint8_t *cur_row = malloc((size_t)w * 3u);
        if (!prev_row || !cur_row) {
            free(prev_row);
            free(cur_row);
            if (need_free) free(data);
            return -1;
        }
        for (uint16_t dy = 0; dy < h; dy++) {
            const uint8_t *in_row = data + (size_t)dy * w * 3u;
            for (uint16_t dx = 0; dx < w; dx++) {
                for (int ch = 0; ch < 3; ch++) {
                    int up = (int)prev_row[(size_t)dx * 3u + ch];
                    int left = (dx > 0) ? (int)cur_row[(size_t)(dx - 1u) * 3u + ch] : 0;
                    int upleft = (dx > 0) ? (int)prev_row[(size_t)(dx - 1u) * 3u + ch] : 0;
                    int est = left + up - upleft;
                    if (est < 0) est = 0;
                    if (est > 255) est = 255;
                    cur_row[(size_t)dx * 3u + ch] =
                        (uint8_t)((est + (int)in_row[(size_t)dx * 3u + ch]) & 0xFF);
                }
                if ((uint32_t)y + dy < c->fb_h && (uint32_t)x + dx < c->fb_w) {
                    c->fb[(size_t)(y + dy) * c->fb_w + (x + dx)] =
                        tpixel_to_px(cur_row + (size_t)dx * 3u);
                }
            }
            memcpy(prev_row, cur_row, (size_t)w * 3u);
        }
        free(prev_row);
        free(cur_row);
        if (need_free) free(data);
    } else {
        return -1;
    }

    if (c->on_dirty) {
        c->on_dirty(c, x, y, w, h, c->cb_ctx);
    }
    return 0;
}
#endif

static int decode_cursor(rfb_client_t *c, uint16_t hot_x, uint16_t hot_y,
                         uint16_t w, uint16_t h) {
    if (w == 0 || h == 0) {
        if (c->on_cursor) {
            c->on_cursor(c, NULL, 0, 0, 0, 0, c->cb_ctx);
        }
        return 0;
    }
    size_t pix_bytes = (size_t)w * (size_t)h * 4u;
    size_t mask_row = ((size_t)w + 7u) / 8u;
    size_t mask_bytes = mask_row * (size_t)h;
    uint8_t *pix = malloc(pix_bytes);
    uint8_t *mask = malloc(mask_bytes);
    uint32_t *argb = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!pix || !mask || !argb) {
        free(pix); free(mask); free(argb);
        return -1;
    }
    if (rfb_read_exact(c, pix, pix_bytes) < 0 ||
        rfb_read_exact(c, mask, mask_bytes) < 0) {
        free(pix); free(mask); free(argb);
        return -1;
    }
    for (uint16_t y = 0; y < h; y++) {
        for (uint16_t x = 0; x < w; x++) {
            bool opaque = ((mask[(size_t)y * mask_row + (x / 8u)] >> (7u - (x % 8u))) & 1u) != 0u;
            uint32_t rgb = le32_to_px(pix + ((size_t)y * w + x) * 4u);
            argb[(size_t)y * w + x] = opaque ? (0xFF000000u | rgb) : 0u;
        }
    }
    if (c->on_cursor) {
        c->on_cursor(c, argb, w, h, hot_x, hot_y, c->cb_ctx);
    }
    free(pix);
    free(mask);
    free(argb);
    return 0;
}

static int decode_ext_desktop_size(rfb_client_t *c, uint16_t reason_x, uint16_t status_y,
                                   uint16_t w, uint16_t h) {
    uint8_t hdr[4];
    if (rfb_read_exact(c, hdr, 4) < 0) {
        return -1;
    }
    uint8_t nscreens = hdr[0];
    c->ext_desktop_size = true;
    c->last_resize_status = (uint32_t)status_y;
    for (uint8_t i = 0; i < nscreens; i++) {
        uint8_t sb[16];
        if (rfb_read_exact(c, sb, 16) < 0) {
            return -1;
        }
        if (i == 0) {
            c->have_screen = true;
            c->primary_screen.id    = rfb_get_be32(sb);
            c->primary_screen.x     = rfb_get_be16(sb + 4);
            c->primary_screen.y     = rfb_get_be16(sb + 6);
            c->primary_screen.w     = rfb_get_be16(sb + 8);
            c->primary_screen.h     = rfb_get_be16(sb + 10);
            c->primary_screen.flags = rfb_get_be32(sb + 12);
        }
    }
    if (c->verbose) {
        fprintf(stderr, "panovnc: ExtendedDesktopSize %ux%u (reason=%u status=%u screens=%u)\n",
                (unsigned)w, (unsigned)h, (unsigned)reason_x, (unsigned)status_y,
                (unsigned)nscreens);
    }
    if (w > 0 && h > 0 && (w != c->fb_w || h != c->fb_h)) {
        if (rfb_fb_alloc(c, w, h) < 0) {
            return -1;
        }
        if (c->on_resize) {
            c->on_resize(c, w, h, true, c->cb_ctx);
        }
    }
    return 0;
}

int rfb_decode_rect(rfb_client_t *c, uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                    int32_t enc, bool *last_rect_out) {
    if (last_rect_out) {
        *last_rect_out = false;
    }
    switch (enc) {
    case RFB_ENC_RAW:
        return decode_raw(c, x, y, w, h);
    case RFB_ENC_COPYRECT:
        return decode_copyrect(c, x, y, w, h);
    case RFB_ENC_RRE:
        return decode_rre(c, x, y, w, h);
    case RFB_ENC_HEXTILE:
        return decode_hextile(c, x, y, w, h);
#ifdef HAVE_ZLIB
    case RFB_ENC_ZRLE:
        return decode_zrle(c, x, y, w, h);
    case RFB_ENC_TIGHT:
        return decode_tight(c, x, y, w, h);
#endif
    case RFB_ENC_CURSOR:
        return decode_cursor(c, x, y, w, h);
    case RFB_ENC_DESKTOP_SIZE:
        if (w > 0 && h > 0 && (w != c->fb_w || h != c->fb_h)) {
            if (rfb_fb_alloc(c, w, h) < 0) return -1;
            if (c->on_resize) c->on_resize(c, w, h, false, c->cb_ctx);
        }
        return 0;
    case RFB_ENC_EXT_DESKTOP_SZ:
        return decode_ext_desktop_size(c, x, y, w, h);
    case RFB_ENC_QEMU_EXT_KEY:
        c->qemu_ext_key = true;
        if (c->verbose) {
            fprintf(stderr, "panovnc: server supports QEMU Extended Key Event\n");
        }
        return 0;
    case RFB_ENC_QEMU_AUDIO:
        c->qemu_audio_supported = true;
        if (c->verbose) {
            fprintf(stderr, "panovnc: server supports QEMU Audio\n");
        }
        if (c->on_qemu_audio_ready) {
            c->on_qemu_audio_ready(c, c->cb_ctx);
        }
        return 0;
    case RFB_ENC_LAST_RECT:
        if (last_rect_out) *last_rect_out = true;
        return 0;
    default:
        snprintf(c->err, sizeof(c->err), "unsupported RFB encoding %d", (int)enc);
        return -1;
    }
}

int rfb_process_server_msg(rfb_client_t *c) {
    uint8_t msg_type = 0;
    if (rfb_read_exact(c, &msg_type, 1) < 0) {
        return -1;
    }
    switch (msg_type) {
    case RFB_S2C_FB_UPDATE: {
        uint8_t hdr[3];
        if (rfb_read_exact(c, hdr, 3) < 0) {
            return -1;
        }
        uint16_t nrects = rfb_get_be16(hdr + 1);
        for (uint16_t i = 0; i < nrects; i++) {
            uint8_t rh[12];
            if (rfb_read_exact(c, rh, 12) < 0) {
                return -1;
            }
            uint16_t x = rfb_get_be16(rh);
            uint16_t y = rfb_get_be16(rh + 2);
            uint16_t w = rfb_get_be16(rh + 4);
            uint16_t h = rfb_get_be16(rh + 6);
            int32_t enc = rfb_get_be32s(rh + 8);
            bool last = false;
            if (rfb_decode_rect(c, x, y, w, h, enc, &last) < 0) {
                return -1;
            }
            c->rects_rx++;
            if (last) {
                break;
            }
        }
        c->update_in_flight = false;
        c->frames_rx++;
        if (c->on_frame_done) {
            c->on_frame_done(c, c->cb_ctx);
        }
        return 0;
    }
    case RFB_S2C_SET_COLOUR_MAP: {
        uint8_t hdr[5];
        if (rfb_read_exact(c, hdr, 5) < 0) return -1;
        uint16_t ncolors = rfb_get_be16(hdr + 3);
        return rfb_skip_bytes(c, (size_t)ncolors * 6u);
    }
    case RFB_S2C_BELL:
        return 0;
    case RFB_S2C_CUT_TEXT: {
        uint8_t hdr[7];
        if (rfb_read_exact(c, hdr, 7) < 0) return -1;
        uint32_t tlen = rfb_get_be32(hdr + 3);
        return rfb_skip_bytes(c, tlen);
    }
    case RFB_S2C_FENCE: {
        uint8_t hdr[8];
        if (rfb_read_exact(c, hdr, 8) < 0) return -1;
        uint32_t flags = rfb_get_be32(hdr + 3);
        uint8_t flen = hdr[7];
        uint8_t fdata[64];
        if (flen > 64u) {
            return rfb_skip_bytes(c, flen);
        }
        if (flen > 0 && rfb_read_exact(c, fdata, flen) < 0) return -1;
        if (flags & RFB_FENCE_REQUEST) {
            return rfb_send_fence(c, flags & ~RFB_FENCE_REQUEST, fdata, flen);
        }
        return 0;
    }
    case RFB_S2C_QEMU: {
        uint8_t hdr[3];
        if (rfb_read_exact(c, hdr, 3) < 0) return -1;
        uint8_t submsg = hdr[0];
        uint16_t op = rfb_get_be16(hdr + 1);
        if (submsg == 1u) { /* QEMU Audio */
            if (op == 0u) { /* End */
                if (c->on_qemu_audio_ctl) c->on_qemu_audio_ctl(c, false, c->cb_ctx);
                return 0;
            } else if (op == 1u) { /* Begin */
                if (c->on_qemu_audio_ctl) c->on_qemu_audio_ctl(c, true, c->cb_ctx);
                return 0;
            } else if (op == 2u) { /* Data */
                uint8_t lb[4];
                if (rfb_read_exact(c, lb, 4) < 0) return -1;
                uint32_t dlen = rfb_get_be32(lb);
                if (dlen > 2u * 1024u * 1024u) {
                    return rfb_skip_bytes(c, dlen);
                }
                if (dlen == 0u) return 0;
                uint8_t *dbuf = malloc(dlen);
                if (!dbuf) return -1;
                if (rfb_read_exact(c, dbuf, dlen) < 0) {
                    free(dbuf);
                    return -1;
                }
                if (c->on_qemu_audio_data) {
                    c->on_qemu_audio_data(c, dbuf, dlen, c->cb_ctx);
                }
                free(dbuf);
                return 0;
            }
        }
        snprintf(c->err, sizeof(c->err), "unknown QEMU server submsg=%u op=%u",
                 (unsigned)submsg, (unsigned)op);
        return -1;
    }
    default:
        snprintf(c->err, sizeof(c->err), "unknown RFB server message %u", (unsigned)msg_type);
        return -1;
    }
}
