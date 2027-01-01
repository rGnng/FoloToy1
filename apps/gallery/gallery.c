#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_api.h"
#include "esp32c3/rom/tjpgd.h"
#include "miniz.h"

#define TAG "gallery"

FOLO_APP_META_DEFINE("GALLERY", 0);

// Rounded-corner safe geometry matching Host OS & M5CODE (x=20..220)
#define SAFE_X          12
#define SAFE_W          216
#define HEADER_Y        18
#define BODY_Y          46
#define BODY_H          256
#define MENU_PER_PAGE   6
#define ROW_H           38
#define ROW_GAP         5

#define HEX_BG          0x000000
#define HEX_CARD        0x141822
#define HEX_CARD_SEL    0x1C2B3E
#define HEX_BORDER      0x2A3548
#define HEX_ACCENT      0x38BDF8
#define HEX_TEXT        0xF1F5F9
#define HEX_TEXT_DIM    0x94A3B8
#define HEX_GREEN       0x34D399
#define HEX_AMBER       0xFBBF24
#define HEX_PINK        0xF472B6

#define MAX_IMAGES      48
#define NAME_STRIDE     48

typedef enum {
    IMG_FMT_NONE = 0,
    IMG_FMT_JPG,
    IMG_FMT_PNG,
    IMG_FMT_GIF,
    IMG_FMT_MJPEG,
} img_fmt_t;

typedef enum {
    VIEW_BACK = 0,
    VIEW_PREV,
    VIEW_NEXT,
} view_nav_t;

typedef struct {
    char name[NAME_STRIDE];
    char path[64];
    img_fmt_t fmt;
} img_entry_t;

typedef struct {
    const folo_host_api_t *h;
    img_entry_t imgs[MAX_IMAGES];
    int img_count;
    int cursor;
    int view_top;
    int built_top;

    folo_ui_obj_t hdr_left;
    folo_ui_obj_t hdr_right;
    folo_ui_obj_t body;
    folo_ui_obj_t sb_track;
    folo_ui_obj_t sb_thumb;
    folo_ui_obj_t row_card[MENU_PER_PAGE];
    folo_ui_obj_t row_title[MENU_PER_PAGE];
    folo_ui_obj_t row_val[MENU_PER_PAGE];
    int row_map[MENU_PER_PAGE];
    int row_count;
} gallery_t;

static inline uint16_t rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r & 0xF8) << 8) |
                      ((uint16_t)(g & 0xFC) << 3) |
                      ((uint16_t)(b >> 3)));
}

static inline char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static bool ends_with_ci(const char *s, const char *ext)
{
    size_t sl = strlen(s);
    size_t el = strlen(ext);
    if (sl < el) return false;
    s += sl - el;
    for (size_t i = 0; i < el; i++) {
        if (ascii_lower(s[i]) != ascii_lower(ext[i])) return false;
    }
    return true;
}

static img_fmt_t detect_fmt(const char *name)
{
    if (ends_with_ci(name, ".jpg") || ends_with_ci(name, ".jpeg")) return IMG_FMT_JPG;
    if (ends_with_ci(name, ".png")) return IMG_FMT_PNG;
    if (ends_with_ci(name, ".gif")) return IMG_FMT_GIF;
    if (ends_with_ci(name, ".mjpeg") || ends_with_ci(name, ".mjpg")) return IMG_FMT_MJPEG;
    return IMG_FMT_NONE;
}

static const char *fmt_tag(img_fmt_t fmt)
{
    switch (fmt) {
    case IMG_FMT_JPG:   return "JPG";
    case IMG_FMT_PNG:   return "PNG";
    case IMG_FMT_GIF:   return "GIF";
    case IMG_FMT_MJPEG: return "MJPG";
    default:            return "";
    }
}

static uint32_t fmt_color(img_fmt_t fmt)
{
    switch (fmt) {
    case IMG_FMT_JPG:   return HEX_AMBER;
    case IMG_FMT_PNG:   return HEX_GREEN;
    case IMG_FMT_GIF:   return HEX_PINK;
    case IMG_FMT_MJPEG: return HEX_ACCENT;
    default:            return HEX_TEXT_DIM;
    }
}

static const char *fmt_tts(img_fmt_t fmt)
{
    switch (fmt) {
    case IMG_FMT_JPG:   return "jpeg";
    case IMG_FMT_PNG:   return "png";
    case IMG_FMT_GIF:   return "gif";
    case IMG_FMT_MJPEG: return "mjpeg";
    default:            return "";
    }
}

static const char *ordinal_word(int idx)
{
    static const char k_ord[20][12] = {
        "first", "second", "third", "fourth", "fifth",
        "sixth", "seventh", "eighth", "ninth", "tenth",
        "eleventh", "twelfth", "thirteenth", "fourteenth", "fifteenth",
        "sixteenth", "seventeenth", "eighteenth", "nineteenth", "twentieth",
    };
    if (idx >= 0 && idx < 20) return k_ord[idx];
    return NULL;
}

static void speak_list_item(const gallery_t *app, const char *prefix)
{
    if (!app->h->tts_is_enabled()) return;
    char phrase[64];
    if (app->cursor >= 0 && app->cursor < app->img_count) {
        const char *ord = ordinal_word(app->cursor);
        const char *fmt = fmt_tts(app->imgs[app->cursor].fmt);
        if (prefix && prefix[0]) {
            if (ord) snprintf(phrase, sizeof(phrase), "%s, %s %s", prefix, ord, fmt);
            else snprintf(phrase, sizeof(phrase), "%s, %d %s", prefix, app->cursor + 1, fmt);
        } else {
            if (ord) snprintf(phrase, sizeof(phrase), "%s %s", ord, fmt);
            else snprintf(phrase, sizeof(phrase), "%d %s", app->cursor + 1, fmt);
        }
        app->h->tts_speak(phrase);
    } else {
        if (prefix && prefix[0]) snprintf(phrase, sizeof(phrase), "%s, Exit", prefix);
        else snprintf(phrase, sizeof(phrase), "Exit");
        app->h->tts_speak(phrase);
    }
}

static void sfx_click(const folo_host_api_t *h)
{
    if (!h->tts_is_enabled()) h->play_tone(1250, 16);
}

static void sfx_ok(const folo_host_api_t *h)
{
    if (!h->tts_is_enabled()) h->play_tone(920, 26);
}

// ============================================================================
// JPEG Decoder (ESP32-C3 ROM TJpgDec — 0 bytes Flash, ~4 KB RAM)
// ============================================================================
typedef struct {
    const folo_host_api_t *h;
    void *fp;
    int off_x;
    int off_y;
    uint16_t blk[256]; // up to 16x16 MCU
} jpg_ctx_t;

static UINT jpg_in_cb(JDEC *jd, BYTE *buff, UINT nbyte)
{
    jpg_ctx_t *ctx = (jpg_ctx_t *)jd->device;
    if (buff) {
        return (UINT)ctx->h->fs_read(ctx->fp, buff, nbyte);
    } else {
        return ctx->h->fs_seek(ctx->fp, (long)nbyte, SEEK_CUR) ? nbyte : 0;
    }
}

static UINT jpg_out_cb(JDEC *jd, void *bitmap, JRECT *rect)
{
    jpg_ctx_t *ctx = (jpg_ctx_t *)jd->device;
    int bw = (int)(rect->right - rect->left + 1);
    int bh = (int)(rect->bottom - rect->top + 1);
    int count = bw * bh;
    if (count <= 0 || count > 256) return 1;

    // ESP32-C3 ROM TJpgDec uses JD_FORMAT=0 (RGB888, 3 bytes/pixel)
    const uint8_t *src = (const uint8_t *)bitmap;
    for (int i = 0; i < count; i++) {
        ctx->blk[i] = rgb888_to_565(src[0], src[1], src[2]);
        src += 3;
    }
    ctx->h->lcd_blit_rgb565(ctx->off_x + (int)rect->left,
                            ctx->off_y + (int)rect->top,
                            bw, bh, ctx->blk);
    return 1;
}

static bool draw_jpeg(const folo_host_api_t *h, const char *path)
{
    void *fp = h->fs_open(path);
    if (!fp) return false;

    void *work = malloc(4096);
    if (!work) {
        h->fs_close(fp);
        return false;
    }

    jpg_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.h = h;
    ctx.fp = fp;

    JDEC jdec;
    JRESULT res = jd_prepare(&jdec, jpg_in_cb, work, 4096, &ctx);
    if (res != JDR_OK) {
        free(work);
        h->fs_close(fp);
        return false;
    }

    BYTE scale = 0;
    while (scale < 3 && ((jdec.width >> scale) > FOLO_DISP_W ||
                         (jdec.height >> scale) > FOLO_DISP_H)) {
        scale++;
    }
    int sw = (int)(jdec.width >> scale);
    int sh = (int)(jdec.height >> scale);
    ctx.off_x = (FOLO_DISP_W - sw) / 2;
    ctx.off_y = (FOLO_DISP_H - sh) / 2;

    h->lcd_fill_rect(0, 0, FOLO_DISP_W, FOLO_DISP_H, 0x0000);
    res = jd_decomp(&jdec, jpg_out_cb, scale);

    free(work);
    h->fs_close(fp);
    return (res == JDR_OK);
}

// ============================================================================
// Streaming Scanline PNG Decoder (ESP32-C3 ROM miniz tinfl_decompress)
// ============================================================================
static inline uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline uint8_t paeth_pred(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p - a; if (pa < 0) pa = -pa;
    int pb = p - b; if (pb < 0) pb = -pb;
    int pc = p - c; if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    if (pb <= pc) return (uint8_t)b;
    return (uint8_t)c;
}

static void png_unfilter(uint8_t filter, uint8_t *cur, const uint8_t *prev,
                         int stride, int bpp)
{
    switch (filter) {
    case 1: // Sub
        for (int i = bpp; i < stride; i++) {
            cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
        }
        break;
    case 2: // Up
        for (int i = 0; i < stride; i++) {
            cur[i] = (uint8_t)(cur[i] + prev[i]);
        }
        break;
    case 3: // Average
        for (int i = 0; i < stride; i++) {
            int a = (i >= bpp) ? cur[i - bpp] : 0;
            int b = prev[i];
            cur[i] = (uint8_t)(cur[i] + ((a + b) >> 1));
        }
        break;
    case 4: // Paeth
        for (int i = 0; i < stride; i++) {
            int a = (i >= bpp) ? cur[i - bpp] : 0;
            int b = prev[i];
            int c = (i >= bpp) ? prev[i - bpp] : 0;
            cur[i] = (uint8_t)(cur[i] + paeth_pred(a, b, c));
        }
        break;
    default:
        break;
    }
}

static uint16_t png_sample_pixel(const uint8_t *row, int x, int color_type, int bit_depth,
                                 const uint8_t *plte, const uint8_t *trns)
{
    uint8_t r = 0, g = 0, b = 0, a = 255;

    if (color_type == 6 && bit_depth == 8) {
        const uint8_t *p = row + x * 4;
        r = p[0]; g = p[1]; b = p[2]; a = p[3];
    } else if (color_type == 2 && bit_depth == 8) {
        const uint8_t *p = row + x * 3;
        r = p[0]; g = p[1]; b = p[2];
    } else if (color_type == 3) {
        int idx = 0;
        if (bit_depth == 8) idx = row[x];
        else if (bit_depth == 4) idx = (row[x >> 1] >> ((1 - (x & 1)) * 4)) & 0x0F;
        else if (bit_depth == 2) idx = (row[x >> 2] >> ((3 - (x & 3)) * 2)) & 0x03;
        else if (bit_depth == 1) idx = (row[x >> 3] >> (7 - (x & 7))) & 0x01;
        r = plte[idx * 3];
        g = plte[idx * 3 + 1];
        b = plte[idx * 3 + 2];
        a = trns[idx];
    } else if (color_type == 0) {
        uint8_t v = 0;
        if (bit_depth == 8) v = row[x];
        else if (bit_depth == 4) v = (uint8_t)(((row[x >> 1] >> ((1 - (x & 1)) * 4)) & 0x0F) * 17);
        else if (bit_depth == 2) v = (uint8_t)(((row[x >> 2] >> ((3 - (x & 3)) * 2)) & 0x03) * 85);
        else if (bit_depth == 1) v = ((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0;
        r = g = b = v;
    } else if (color_type == 4 && bit_depth == 8) {
        r = g = b = row[x * 2];
        a = row[x * 2 + 1];
    }

    // Alpha-blend onto pure black OLED background (#000000)
    if (a < 255) {
        r = (uint8_t)(((uint16_t)r * a) >> 8);
        g = (uint8_t)(((uint16_t)g * a) >> 8);
        b = (uint8_t)(((uint16_t)b * a) >> 8);
    }
    return rgb888_to_565(r, g, b);
}

static bool draw_png(const folo_host_api_t *h, const char *path)
{
    void *fp = h->fs_open(path);
    if (!fp) return false;

    uint8_t sig[8];
    if (h->fs_read(fp, sig, 8) != 8 ||
        memcmp(sig, "\x89PNG\r\n\x1a\n", 8) != 0) {
        h->fs_close(fp);
        return false;
    }

    uint32_t width = 0, height = 0;
    uint8_t bit_depth = 0, color_type = 0, interlace = 0;
    uint8_t *plte = NULL;
    uint8_t *trns = NULL;

    // First pass: locate IHDR, PLTE, tRNS, and first IDAT
    long first_idat_hdr = -1;
    while (1) {
        long chunk_pos = h->fs_tell(fp);
        uint8_t ch[8];
        if (h->fs_read(fp, ch, 8) != 8) break;
        uint32_t clen = read_be32(ch);

        if (memcmp(ch + 4, "IHDR", 4) == 0 && clen >= 13) {
            uint8_t ihdr[13];
            if (h->fs_read(fp, ihdr, 13) != 13) break;
            width      = read_be32(ihdr);
            height     = read_be32(ihdr + 4);
            bit_depth  = ihdr[8];
            color_type = ihdr[9];
            interlace  = ihdr[12];
            h->fs_seek(fp, (long)(clen - 13 + 4), SEEK_CUR);
        } else if (memcmp(ch + 4, "PLTE", 4) == 0 && clen <= 768) {
            plte = (uint8_t *)calloc(1, 768);
            if (plte) h->fs_read(fp, plte, clen);
            else h->fs_seek(fp, (long)clen, SEEK_CUR);
            h->fs_seek(fp, 4, SEEK_CUR);
        } else if (memcmp(ch + 4, "tRNS", 4) == 0 && clen <= 256) {
            trns = (uint8_t *)malloc(256);
            if (trns) {
                memset(trns, 255, 256);
                h->fs_read(fp, trns, clen);
            } else {
                h->fs_seek(fp, (long)clen, SEEK_CUR);
            }
            h->fs_seek(fp, 4, SEEK_CUR);
        } else if (memcmp(ch + 4, "IDAT", 4) == 0) {
            first_idat_hdr = chunk_pos;
            break;
        } else if (memcmp(ch + 4, "IEND", 4) == 0) {
            break;
        } else {
            h->fs_seek(fp, (long)(clen + 4), SEEK_CUR);
        }
    }

    int channels = 0;
    if (color_type == 0) channels = 1;
    else if (color_type == 2) channels = 3;
    else if (color_type == 3) channels = 1;
    else if (color_type == 4) channels = 2;
    else if (color_type == 6) channels = 4;

    bool valid = (width > 0 && height > 0 && width <= 4096 && height <= 4096 &&
                  channels > 0 && interlace == 0 && first_idat_hdr >= 0 &&
                  (bit_depth == 8 || ((color_type == 0 || color_type == 3) &&
                   (bit_depth == 1 || bit_depth == 2 || bit_depth == 4))));
    if (!valid) {
        free(plte);
        free(trns);
        h->fs_close(fp);
        return false;
    }

    if (color_type == 3 && !plte) plte = (uint8_t *)calloc(1, 768);
    if (!trns) {
        trns = (uint8_t *)malloc(256);
        if (trns) memset(trns, 255, 256);
    }

    int bpp_bits = channels * bit_depth;
    int stride = (int)(((uint64_t)width * (uint64_t)bpp_bits + 7ULL) / 8ULL);
    int bpp_bytes = (bpp_bits + 7) / 8;
    if (bpp_bytes < 1) bpp_bytes = 1;

    // Aspect-ratio fit inside 240x320
    int out_w = (int)width;
    int out_h = (int)height;
    if (out_w > FOLO_DISP_W || out_h > FOLO_DISP_H) {
        if ((uint64_t)width * FOLO_DISP_H >= (uint64_t)height * FOLO_DISP_W) {
            out_w = FOLO_DISP_W;
            out_h = (int)(((uint64_t)height * FOLO_DISP_W) / width);
        } else {
            out_h = FOLO_DISP_H;
            out_w = (int)(((uint64_t)width * FOLO_DISP_H) / height);
        }
        if (out_w < 1) out_w = 1;
        if (out_h < 1) out_h = 1;
    }
    int off_x = (FOLO_DISP_W - out_w) / 2;
    int off_y = (FOLO_DISP_H - out_h) / 2;

    tinfl_decompressor *infl = (tinfl_decompressor *)malloc(sizeof(tinfl_decompressor));
    uint8_t *dict = (uint8_t *)malloc(TINFL_LZ_DICT_SIZE);
    uint8_t *inbuf = (uint8_t *)malloc(1024);
    uint8_t *cur_row = (uint8_t *)calloc(1, (size_t)stride);
    uint8_t *prev_row = (uint8_t *)calloc(1, (size_t)stride);
    uint16_t *strip = (uint16_t *)malloc((size_t)out_w * 4 * sizeof(uint16_t));

    if (!infl || !dict || !inbuf || !cur_row || !prev_row || !strip || !trns) {
        free(infl); free(dict); free(inbuf); free(cur_row); free(prev_row);
        free(strip); free(plte); free(trns);
        h->fs_close(fp);
        return false;
    }

    tinfl_init(infl);
    h->lcd_fill_rect(0, 0, FOLO_DISP_W, FOLO_DISP_H, 0x0000);
    h->fs_seek(fp, first_idat_hdr, SEEK_SET);

    uint32_t idat_rem = 0;
    bool eof_idat = false;
    size_t in_pos = 0, in_len = 0;
    size_t dict_pos = 0;

    int row_pos = -1; // -1 = waiting for filter byte, 0..stride-1 = row data
    uint8_t row_filter = 0;
    uint32_t src_y = 0;
    int next_out_y = 0;
    int strip_y0 = 0;
    int strip_cnt = 0;
    bool ok = true;

    while (src_y < height && ok) {
        // Refill input buffer from consecutive IDAT chunks
        if (in_pos >= in_len && !eof_idat) {
            in_pos = 0;
            in_len = 0;
            while (in_len == 0 && !eof_idat) {
                if (idat_rem == 0) {
                    uint8_t ch[8];
                    if (h->fs_read(fp, ch, 8) != 8) {
                        eof_idat = true;
                        break;
                    }
                    uint32_t clen = read_be32(ch);
                    if (memcmp(ch + 4, "IDAT", 4) == 0) {
                        idat_rem = clen;
                    } else if (memcmp(ch + 4, "IEND", 4) == 0) {
                        eof_idat = true;
                        break;
                    } else {
                        h->fs_seek(fp, (long)(clen + 4), SEEK_CUR);
                        continue;
                    }
                }
                size_t want = idat_rem > 1024 ? 1024 : idat_rem;
                size_t got = h->fs_read(fp, inbuf, want);
                if (got == 0) { eof_idat = true; break; }
                in_len = got;
                idat_rem -= (uint32_t)got;
                if (idat_rem == 0) {
                    h->fs_seek(fp, 4, SEEK_CUR); // skip chunk CRC
                }
            }
        }

        size_t in_bytes = in_len - in_pos;
        size_t out_bytes = TINFL_LZ_DICT_SIZE - dict_pos;
        uint32_t flags = TINFL_FLAG_PARSE_ZLIB_HEADER | (eof_idat ? 0 : TINFL_FLAG_HAS_MORE_INPUT);

        tinfl_status st = tinfl_decompress(infl,
                                           inbuf + in_pos, &in_bytes,
                                           dict, dict + dict_pos, &out_bytes,
                                           flags);
        in_pos += in_bytes;

        // Consume newly decompressed bytes into scanlines
        const uint8_t *out_p = dict + dict_pos;
        for (size_t k = 0; k < out_bytes && src_y < height; k++) {
            uint8_t b = out_p[k];
            if (row_pos < 0) {
                row_filter = b;
                row_pos = 0;
            } else {
                cur_row[row_pos++] = b;
                if (row_pos == stride) {
                    png_unfilter(row_filter, cur_row, prev_row, stride, bpp_bytes);

                    while (next_out_y < out_h &&
                           ((uint64_t)next_out_y * height) / (uint64_t)out_h == src_y) {
                        if (strip_cnt == 0) strip_y0 = next_out_y;
                        uint16_t *dst = strip + (size_t)strip_cnt * (size_t)out_w;
                        for (int ox = 0; ox < out_w; ox++) {
                            int sx = (int)(((uint64_t)ox * width) / (uint64_t)out_w);
                            dst[ox] = png_sample_pixel(cur_row, sx, color_type, bit_depth, plte, trns);
                        }
                        strip_cnt++;
                        next_out_y++;
                        if (strip_cnt == 4) {
                            h->lcd_blit_rgb565(off_x, off_y + strip_y0, out_w, strip_cnt, strip);
                            strip_cnt = 0;
                        }
                    }

                    uint8_t *tmp = prev_row;
                    prev_row = cur_row;
                    cur_row = tmp;
                    row_pos = -1;
                    src_y++;
                }
            }
        }

        dict_pos = (dict_pos + out_bytes) & (TINFL_LZ_DICT_SIZE - 1);

        if (st == TINFL_STATUS_DONE) break;
        if (st < 0) { ok = false; break; }
    }

    if (strip_cnt > 0) {
        h->lcd_blit_rgb565(off_x, off_y + strip_y0, out_w, strip_cnt, strip);
    }

    free(infl); free(dict); free(inbuf); free(cur_row); free(prev_row);
    free(strip); free(plte); free(trns);
    h->fs_close(fp);
    return ok && (src_y > 0);
}

// ============================================================================
// Animated GIF87a / GIF89a LZW Decoder (supports transparency, disposal, loops)
// ============================================================================
typedef struct {
    const folo_host_api_t *h;
    void *fp;
    uint8_t sub_buf[256];
    int sub_len;
    int sub_pos;
    bool sub_eof;
    uint32_t bit_buf;
    int bit_cnt;
} gif_bs_t;

static void gif_bs_init(gif_bs_t *bs, const folo_host_api_t *h, void *fp)
{
    bs->h = h;
    bs->fp = fp;
    bs->sub_len = 0;
    bs->sub_pos = 0;
    bs->sub_eof = false;
    bs->bit_buf = 0;
    bs->bit_cnt = 0;
}

static int gif_read_code(gif_bs_t *bs, int bits)
{
    while (bs->bit_cnt < bits) {
        if (bs->sub_pos >= bs->sub_len) {
            if (bs->sub_eof) return -1;
            uint8_t sz = 0;
            if (bs->h->fs_read(bs->fp, &sz, 1) != 1 || sz == 0) {
                bs->sub_eof = true;
                return -1;
            }
            bs->sub_len = (int)bs->h->fs_read(bs->fp, bs->sub_buf, sz);
            bs->sub_pos = 0;
            if (bs->sub_len <= 0) {
                bs->sub_eof = true;
                return -1;
            }
        }
        bs->bit_buf |= ((uint32_t)bs->sub_buf[bs->sub_pos++]) << bs->bit_cnt;
        bs->bit_cnt += 8;
    }
    int code = (int)(bs->bit_buf & ((1U << bits) - 1U));
    bs->bit_buf >>= bits;
    bs->bit_cnt -= bits;
    return code;
}

static void gif_skip_subblocks(const folo_host_api_t *h, void *fp)
{
    uint8_t sz = 0;
    while (h->fs_read(fp, &sz, 1) == 1 && sz > 0) {
        h->fs_seek(fp, (long)sz, SEEK_CUR);
    }
}

static void gif_load_palette(const folo_host_api_t *h, void *fp, int entries, uint16_t *pal)
{
    uint8_t rgb[3 * 256];
    size_t bytes = (size_t)entries * 3;
    if (h->fs_read(fp, rgb, bytes) != bytes) return;
    for (int i = 0; i < entries; i++) {
        pal[i] = rgb888_to_565(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]);
    }
}

static view_nav_t run_gif_viewer(const folo_host_api_t *h, const char *path)
{
    void *fp = h->fs_open(path);
    if (!fp) return VIEW_BACK;

    uint8_t hdr[13];
    if (h->fs_read(fp, hdr, 13) != 13 ||
        (memcmp(hdr, "GIF87a", 6) != 0 && memcmp(hdr, "GIF89a", 6) != 0)) {
        h->fs_close(fp);
        return VIEW_BACK;
    }

    int gif_w = (int)(hdr[6] | (hdr[7] << 8));
    int gif_h = (int)(hdr[8] | (hdr[9] << 8));
    uint8_t gflags = hdr[10];
    uint8_t bg_idx = hdr[11];
    if (gif_w <= 0 || gif_h <= 0 || gif_w > 2048 || gif_h > 2048) {
        h->fs_close(fp);
        return VIEW_BACK;
    }

    uint16_t gct[256];
    memset(gct, 0, sizeof(gct));
    if (gflags & 0x80) {
        int gcnt = 1 << ((gflags & 0x07) + 1);
        gif_load_palette(h, fp, gcnt, gct);
    }
    long first_block_off = h->fs_tell(fp);

    // Aspect-preserving target fit inside 240x320
    int out_w = gif_w;
    int out_h = gif_h;
    if (out_w > FOLO_DISP_W || out_h > FOLO_DISP_H) {
        if ((uint64_t)gif_w * FOLO_DISP_H >= (uint64_t)gif_h * FOLO_DISP_W) {
            out_w = FOLO_DISP_W;
            out_h = (int)(((uint64_t)gif_h * FOLO_DISP_W) / (uint64_t)gif_w);
        } else {
            out_h = FOLO_DISP_H;
            out_w = (int)(((uint64_t)gif_w * FOLO_DISP_H) / (uint64_t)gif_h);
        }
        if (out_w < 1) out_w = 1;
        if (out_h < 1) out_h = 1;
    }

    // Allocate LZW tables first (16 KB) + coordinate LUTs so canvas adapts safely to free heap (even with Wi-Fi ON!)
    uint16_t *lzw_prefix = (uint16_t *)malloc(4096 * sizeof(uint16_t));
    uint8_t *lzw_suffix  = (uint8_t *)malloc(4096);
    uint8_t *lzw_stack   = (uint8_t *)malloc(4096);
    int16_t *map_x       = (int16_t *)malloc((size_t)gif_w * sizeof(int16_t));
    int16_t *map_y       = (int16_t *)malloc((size_t)gif_h * sizeof(int16_t));
    uint16_t *strip16    = (uint16_t *)malloc((size_t)FOLO_DISP_W * 8 * sizeof(uint16_t));

    // Adaptive 8-bit paletted canvas (up to full 240x320 = 76.8 KB now that Wi-Fi is suspended)
    uint8_t *fb8 = NULL;
    while (out_w >= 48 && out_h >= 48) {
        size_t need = (size_t)out_w * (size_t)out_h;
        if (need <= 76800U) {
            fb8 = (uint8_t *)malloc(need);
            if (fb8) {
                memset(fb8, bg_idx, need);
                break;
            }
        }
        out_w = (out_w * 85) / 100;
        out_h = (out_h * 85) / 100;
    }

    if (!lzw_prefix || !lzw_suffix || !lzw_stack || !map_x || !map_y || !strip16 || !fb8) {
        h->log_info(TAG, "GIF OOM");
        free(lzw_prefix); free(lzw_suffix); free(lzw_stack);
        free(map_x); free(map_y); free(strip16); free(fb8);
        h->fs_close(fp);
        return VIEW_BACK;
    }

    // Precompute fast source->canvas coordinate maps (zero per-pixel division!)
    for (int x = 0; x < gif_w; x++) map_x[x] = (int16_t)((x * out_w) / gif_w);
    for (int y = 0; y < gif_h; y++) map_y[y] = (int16_t)((y * out_h) / gif_h);

    int off_x = (FOLO_DISP_W - out_w) / 2;
    int off_y = (FOLO_DISP_H - out_h) / 2;

    h->lcd_fill_rect(0, 0, FOLO_DISP_W, FOLO_DISP_H, 0x0000);

    uint16_t active_pal[256];
    memcpy(active_pal, gct, sizeof(active_pal));

    // Per-frame GCE state
    int gce_disposal = 0;
    bool gce_has_trans = false;
    uint8_t gce_trans_idx = 0;
    int gce_delay_ms = 80;

    // Previous frame disposal tracking
    int prev_disposal = 0;
    int prev_fx = 0, prev_fy = 0, prev_fw = 0, prev_fh = 0;

    int frame_count = 0;
    bool paused = false;
    view_nav_t nav = VIEW_BACK;
    bool done = false;

    while (!done) {
        uint8_t intro = 0;
        if (h->fs_read(fp, &intro, 1) != 1 || intro == 0x3B) {
            if (frame_count <= 1) {
                while (1) {
                    folo_app_input_t in;
                    if (!h->poll_input(&in, 50)) continue;
                    if (in.key == FOLO_IN_LEFT || in.key == FOLO_IN_UP) { nav = VIEW_PREV; break; }
                    if (in.key == FOLO_IN_RIGHT || in.key == FOLO_IN_DOWN) { nav = VIEW_NEXT; break; }
                    if (in.key == FOLO_IN_BACK) { nav = VIEW_BACK; break; }
                }
                break;
            }
            // Loop animated GIF
            h->fs_seek(fp, first_block_off, SEEK_SET);
            prev_disposal = 0;
            gce_disposal = 0;
            gce_has_trans = false;
            gce_delay_ms = 80;
            continue;
        }

        if (intro == 0x21) {
            uint8_t label = 0;
            if (h->fs_read(fp, &label, 1) != 1) break;
            if (label == 0xF9) {
                uint8_t gce[6];
                if (h->fs_read(fp, gce, 6) == 6 && gce[0] == 4) {
                    gce_disposal  = (gce[1] >> 2) & 0x07;
                    gce_has_trans = (gce[1] & 0x01) != 0;
                    gce_delay_ms  = (int)(gce[2] | (gce[3] << 8)) * 10;
                    gce_trans_idx = gce[4];
                    if (gce_delay_ms < 20) gce_delay_ms = 60;
                }
            } else {
                gif_skip_subblocks(h, fp);
            }
            continue;
        }

        if (intro != 0x2C) continue;

        uint8_t imgd[9];
        if (h->fs_read(fp, imgd, 9) != 9) break;
        int fx = (int)(imgd[0] | (imgd[1] << 8));
        int fy = (int)(imgd[2] | (imgd[3] << 8));
        int fw = (int)(imgd[4] | (imgd[5] << 8));
        int fh = (int)(imgd[6] | (imgd[7] << 8));
        uint8_t lflags = imgd[8];
        bool interlaced = (lflags & 0x40) != 0;

        if (lflags & 0x80) {
            int lcnt = 1 << ((lflags & 0x07) + 1);
            gif_load_palette(h, fp, lcnt, active_pal);
        } else {
            memcpy(active_pal, gct, sizeof(active_pal));
        }

        // Apply previous frame disposal = 2 (restore previous frame rect to background)
        if (prev_disposal == 2 && prev_fw > 0 && prev_fh > 0) {
            int x0 = (prev_fx * out_w) / gif_w;
            int y0 = (prev_fy * out_h) / gif_h;
            int x1 = ((prev_fx + prev_fw) * out_w + gif_w - 1) / gif_w;
            int y1 = ((prev_fy + prev_fh) * out_h + gif_h - 1) / gif_h;
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 > out_w) x1 = out_w;
            if (y1 > out_h) y1 = out_h;
            for (int yy = y0; yy < y1; yy++) {
                memset(fb8 + (size_t)yy * (size_t)out_w + x0, bg_idx, (size_t)(x1 - x0));
            }
        }

        uint8_t min_code_sz = 0;
        if (h->fs_read(fp, &min_code_sz, 1) != 1 || min_code_sz < 2 || min_code_sz > 11) {
            gif_skip_subblocks(h, fp);
            continue;
        }

        int clear_code = 1 << min_code_sz;
        int eoi_code   = clear_code + 1;
        int code_size  = min_code_sz + 1;
        int next_code  = eoi_code + 1;
        int old_code   = -1;
        uint8_t first_char = 0;

        for (int i = 0; i < clear_code; i++) {
            lzw_prefix[i] = 0;
            lzw_suffix[i] = (uint8_t)i;
        }

        gif_bs_t bs;
        gif_bs_init(&bs, h, fp);

        int px = 0, py = 0;
        int pass = 0;
        static const int interlace_start[4] = { 0, 4, 2, 1 };
        static const int interlace_step[4]  = { 8, 8, 4, 2 };
        if (interlaced) py = interlace_start[0];

        while (py < fh) {
            int code = gif_read_code(&bs, code_size);
            if (code < 0 || code == eoi_code) break;

            if (code == clear_code) {
                code_size = min_code_sz + 1;
                next_code = eoi_code + 1;
                old_code = -1;
                continue;
            }

            int sp = 0;
            int in_code = code;
            if (code >= next_code) {
                if (old_code < 0) break;
                lzw_stack[sp++] = first_char;
                code = old_code;
            }
            while (code >= clear_code && sp < 4095) {
                lzw_stack[sp++] = lzw_suffix[code];
                code = lzw_prefix[code];
            }
            first_char = lzw_suffix[code];
            lzw_stack[sp++] = first_char;

            if (old_code >= 0 && next_code < 4096) {
                lzw_prefix[next_code] = (uint16_t)old_code;
                lzw_suffix[next_code] = first_char;
                next_code++;
                if (next_code == (1 << code_size) && code_size < 12) {
                    code_size++;
                }
            }
            old_code = in_code;

            while (sp > 0 && py < fh) {
                uint8_t idx = lzw_stack[--sp];
                int gx = fx + px;
                int gy = fy + py;
                if ((!gce_has_trans || idx != gce_trans_idx) &&
                    gx >= 0 && gx < gif_w && gy >= 0 && gy < gif_h) {
                    fb8[(size_t)map_y[gy] * (size_t)out_w + (size_t)map_x[gx]] = idx;
                }
                px++;
                if (px >= fw) {
                    px = 0;
                    if (!interlaced) {
                        py++;
                    } else {
                        py += interlace_step[pass];
                        while (py >= fh && pass < 3) {
                            pass++;
                            py = interlace_start[pass];
                        }
                    }
                }
            }
        }

        if (!bs.sub_eof) gif_skip_subblocks(h, fp);

        // Blit 8-bit paletted canvas -> RGB565 strips to ST7789 LCD
        for (int y = 0; y < out_h; y += 8) {
            int lines = out_h - y;
            if (lines > 8) lines = 8;
            uint16_t *dst = strip16;
            for (int ly = 0; ly < lines; ly++) {
                const uint8_t *src = fb8 + (size_t)(y + ly) * (size_t)out_w;
                for (int x = 0; x < out_w; x++) *dst++ = active_pal[src[x]];
            }
            h->lcd_blit_rgb565(off_x, off_y + y, out_w, lines, strip16);
        }

        frame_count++;
        prev_disposal = gce_disposal;
        prev_fx = fx; prev_fy = fy; prev_fw = fw; prev_fh = fh;

        int wait_ms = gce_delay_ms;
        gce_disposal = 0;
        gce_has_trans = false;
        gce_delay_ms = 80;

        uint32_t target = h->millis() + (uint32_t)wait_ms;
        while (paused || (int32_t)(target - h->millis()) > 0) {
            uint32_t poll_ms = 20;
            if (!paused) {
                int32_t rem = (int32_t)(target - h->millis());
                if (rem <= 0) break;
                if ((uint32_t)rem < poll_ms) poll_ms = (uint32_t)rem;
            }
            folo_app_input_t in;
            if (h->poll_input(&in, poll_ms)) {
                if (in.key == FOLO_IN_OK) {
                    paused = !paused;
                    h->tts_speak(paused ? "Pause" : "Play");
                    if (!paused) target = h->millis() + (uint32_t)wait_ms;
                } else if (in.key == FOLO_IN_LEFT || in.key == FOLO_IN_UP) {
                    nav = VIEW_PREV;
                    done = true;
                    break;
                } else if (in.key == FOLO_IN_RIGHT || in.key == FOLO_IN_DOWN) {
                    nav = VIEW_NEXT;
                    done = true;
                    break;
                } else if (in.key == FOLO_IN_BACK) {
                    nav = VIEW_BACK;
                    done = true;
                    break;
                }
            }
        }
    }

    free(lzw_prefix); free(lzw_suffix); free(lzw_stack);
    free(map_x); free(map_y); free(strip16); free(fb8);
    h->fs_close(fp);
    return nav;
}

// ============================================================================
// Streaming MJPEG Player (ESP32-C3 ROM TJpgDec, 15-30 FPS, ~28 KB RAM)
// ============================================================================
#define MJPEG_IO_BUF    2048
#define MJPEG_MAX_FRAME 16384

typedef struct {
    const folo_host_api_t *h;
    void *fp;
    uint8_t *io;
    size_t io_pos;
    size_t io_len;
    bool eof;
} mjpg_rd_t;

static int mjpg_getc(mjpg_rd_t *r)
{
    if (r->io_pos >= r->io_len) {
        if (r->eof) return -1;
        r->io_len = r->h->fs_read(r->fp, r->io, MJPEG_IO_BUF);
        r->io_pos = 0;
        if (r->io_len == 0) {
            r->eof = true;
            return -1;
        }
    }
    return (int)r->io[r->io_pos++];
}

static bool mjpg_read_bytes(mjpg_rd_t *r, uint8_t *dst, size_t n)
{
    size_t got = 0;
    while (got < n) {
        if (r->io_pos >= r->io_len) {
            if (r->eof) return false;
            r->io_len = r->h->fs_read(r->fp, r->io, MJPEG_IO_BUF);
            r->io_pos = 0;
            if (r->io_len == 0) { r->eof = true; return false; }
        }
        size_t avail = r->io_len - r->io_pos;
        size_t take = (n - got < avail) ? (n - got) : avail;
        memcpy(dst + got, r->io + r->io_pos, take);
        r->io_pos += take;
        got += take;
    }
    return true;
}

// Extract one complete JPEG frame (FF D8 ... FF D9) into fbuf using proper marker parsing
static size_t mjpg_next_frame(mjpg_rd_t *r, uint8_t *fbuf, size_t cap)
{
    // Scan for SOI (0xFF 0xD8)
    int prev = -1;
    while (1) {
        int c = mjpg_getc(r);
        if (c < 0) return 0;
        if (prev == 0xFF && c == 0xD8) break;
        prev = c;
    }

    size_t pos = 0;
    fbuf[pos++] = 0xFF;
    fbuf[pos++] = 0xD8;

    bool in_scan = false;
    while (pos + 2 < cap) {
        int c = mjpg_getc(r);
        if (c < 0) return 0;
        fbuf[pos++] = (uint8_t)c;

        if (!in_scan) {
            if (c != 0xFF) continue;
            int m;
            do {
                m = mjpg_getc(r);
                if (m < 0) return 0;
            } while (m == 0xFF);
            if (pos >= cap) return 0;
            fbuf[pos++] = (uint8_t)m;

            if (m == 0xD9) return pos; // EOI
            if (m == 0x00 || m == 0x01 || (m >= 0xD0 && m <= 0xD8)) continue;

            // Segment with 16-bit big-endian length (includes the 2 length bytes)
            uint8_t lb[2];
            if (!mjpg_read_bytes(r, lb, 2)) return 0;
            uint16_t seg_len = (uint16_t)(((uint16_t)lb[0] << 8) | lb[1]);
            if (seg_len < 2 || pos + seg_len > cap) return 0;
            fbuf[pos++] = lb[0];
            fbuf[pos++] = lb[1];
            if (seg_len > 2) {
                if (!mjpg_read_bytes(r, fbuf + pos, (size_t)(seg_len - 2))) return 0;
                pos += (size_t)(seg_len - 2);
            }
            if (m == 0xDA) in_scan = true; // Start of Scan: entropy-coded stream follows
        } else {
            if (c == 0xFF) {
                int m = mjpg_getc(r);
                if (m < 0) return 0;
                if (pos >= cap) return 0;
                fbuf[pos++] = (uint8_t)m;
                if (m == 0xD9) return pos; // True EOI!
                // Stuffed 0xFF00 or restart markers 0xFFD0..0xFFD7 continue scan
                if (m != 0x00 && !(m >= 0xD0 && m <= 0xD7)) {
                    // Another marker (rare progressive/multi-scan): drop out of scan
                    in_scan = false;
                }
            }
        }
    }
    return 0;
}

typedef struct {
    const folo_host_api_t *h;
    const uint8_t *data;
    size_t len;
    size_t pos;
    int off_x;
    int off_y;
    int sw;
    int sh;
    uint16_t *fb;      // Full-frame RGB565 buffer (zero jello, 1 blit/frame)
    uint16_t *band;    // Fallback multi-row horizontal band buffer
    int band_cap;      // Band height in rows (16..64)
    int band_y;
    int band_h;
} mjpg_dec_ctx_t;

static UINT mjpg_mem_in_cb(JDEC *jd, BYTE *buff, UINT nbyte)
{
    mjpg_dec_ctx_t *ctx = (mjpg_dec_ctx_t *)jd->device;
    size_t rem = (ctx->pos < ctx->len) ? (ctx->len - ctx->pos) : 0;
    size_t take = ((size_t)nbyte < rem) ? (size_t)nbyte : rem;
    if (buff && take > 0) {
        memcpy(buff, ctx->data + ctx->pos, take);
    }
    ctx->pos += take;
    return (UINT)take;
}

static UINT mjpg_out_cb(JDEC *jd, void *bitmap, JRECT *rect)
{
    mjpg_dec_ctx_t *ctx = (mjpg_dec_ctx_t *)jd->device;
    int rx = (int)rect->left;
    int ry = (int)rect->top;
    int bw = (int)(rect->right - rect->left + 1);
    int bh = (int)(rect->bottom - rect->top + 1);
    if (bw <= 0 || bh <= 0) return 1;

    const uint8_t *src = (const uint8_t *)bitmap;
    if (ctx->fb) {
        // Off-screen full-frame render: zero SPI overhead per MCU
        int sw = ctx->sw;
        for (int ly = 0; ly < bh; ly++) {
            int y = ry + ly;
            if (y >= ctx->sh) break;
            uint16_t *dst = ctx->fb + (size_t)y * (size_t)sw + rx;
            int cw = (rx + bw > sw) ? (sw - rx) : bw;
            for (int lx = 0; lx < cw; lx++) {
                dst[lx] = rgb888_to_565(src[0], src[1], src[2]);
                src += 3;
            }
            if (cw < bw) src += (size_t)(bw - cw) * 3;
        }
        return 1;
    }

    if (ctx->band) {
        // Multi-row horizontal band (up to band_cap rows) to minimize SPI calls & tearing
        int sw = ctx->sw;
        if (ctx->band_h > 0 && (ry < ctx->band_y || ry + bh > ctx->band_y + ctx->band_cap)) {
            ctx->h->lcd_blit_rgb565(ctx->off_x, ctx->off_y + ctx->band_y, sw, ctx->band_h, ctx->band);
            ctx->band_h = 0;
        }
        if (ctx->band_h == 0) {
            ctx->band_y = ry;
        }
        int row_off = ry - ctx->band_y;
        int max_ly = (row_off + bh > ctx->band_cap) ? (ctx->band_cap - row_off) : bh;
        if (row_off + max_ly > ctx->band_h) ctx->band_h = row_off + max_ly;
        for (int ly = 0; ly < max_ly; ly++) {
            uint16_t *dst = ctx->band + (size_t)(row_off + ly) * (size_t)sw + rx;
            int cw = (rx + bw > sw) ? (sw - rx) : bw;
            for (int lx = 0; lx < cw; lx++) {
                dst[lx] = rgb888_to_565(src[0], src[1], src[2]);
                src += 3;
            }
            if (cw < bw) src += (size_t)(bw - cw) * 3;
        }
        if ((int)rect->right + 1 >= sw && ctx->band_h >= ctx->band_cap) {
            ctx->h->lcd_blit_rgb565(ctx->off_x, ctx->off_y + ctx->band_y, sw, ctx->band_h, ctx->band);
            ctx->band_h = 0;
        }
    }
    return 1;
}

static view_nav_t run_mjpeg_viewer(const folo_host_api_t *h, const char *path)
{
    void *fp = h->fs_open(path);
    if (!fp) return VIEW_BACK;

    uint8_t *io   = (uint8_t *)malloc(MJPEG_IO_BUF);
    uint8_t *fbuf = (uint8_t *)malloc(MJPEG_MAX_FRAME);
    void *work    = malloc(4096);
    if (!io || !fbuf || !work) {
        free(io); free(fbuf); free(work);
        h->fs_close(fp);
        return VIEW_BACK;
    }

    h->lcd_fill_rect(0, 0, FOLO_DISP_W, FOLO_DISP_H, 0x0000);

    mjpg_rd_t rd = { .h = h, .fp = fp, .io = io, .io_pos = 0, .io_len = 0, .eof = false };
    uint16_t *fb = NULL;
    uint16_t *band = NULL;
    int band_cap = 16;
    int buf_w = 0, buf_h = 0;
    int frame_count = 0;
    uint32_t stat_t0 = h->millis();
    uint32_t stat_dec_ms = 0, stat_blit_ms = 0;
    int stat_frames = 0;
    bool done = false;
    view_nav_t nav = VIEW_BACK;

    while (!done) {
        uint32_t t0 = h->millis();
        size_t flen = mjpg_next_frame(&rd, fbuf, MJPEG_MAX_FRAME);
        if (flen == 0) {
            if (frame_count == 0) {
                h->log_info(TAG, "MJPEG: no valid frames");
                break;
            }
            // Loop seamlessly from beginning of file
            h->fs_seek(fp, 0, SEEK_SET);
            rd.io_pos = 0;
            rd.io_len = 0;
            rd.eof = false;
            continue;
        }

        mjpg_dec_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.h = h;
        ctx.data = fbuf;
        ctx.len = flen;

        JDEC jdec;
        if (jd_prepare(&jdec, mjpg_mem_in_cb, work, 4096, &ctx) == JDR_OK) {
            BYTE scale = 0;
            while (scale < 3 && ((jdec.width >> scale) > FOLO_DISP_W ||
                                 (jdec.height >> scale) > FOLO_DISP_H)) {
                scale++;
            }
            int sw = (int)(jdec.width >> scale);
            int sh = (int)(jdec.height >> scale);
            if (sw != buf_w || sh != buf_h) {
                free(fb); fb = NULL;
                free(band); band = NULL;
                buf_w = sw;
                buf_h = sh;
                size_t fb_bytes = (size_t)sw * (size_t)sh * sizeof(uint16_t);
                if (fb_bytes <= 116000U) {
                    fb = (uint16_t *)malloc(fb_bytes);
                }
                if (!fb) {
                    // Try largest possible band (64 -> 48 -> 32 -> 16 rows) to reduce tearing
                    static const int k_bands[] = { 64, 48, 32, 16 };
                    for (int bi = 0; bi < 4 && !band; bi++) {
                        int rows = (k_bands[bi] > sh) ? sh : k_bands[bi];
                        band = (uint16_t *)malloc((size_t)sw * (size_t)rows * sizeof(uint16_t));
                        if (band) band_cap = rows;
                    }
                }
                char msg[80];
                snprintf(msg, sizeof(msg), "MJPEG %dx%d (src %ux%u s=%u) mode=%s (%u B)",
                         sw, sh, (unsigned)jdec.width, (unsigned)jdec.height, (unsigned)scale,
                         fb ? "full-fb" : (band ? "band" : "none"),
                         (unsigned)(fb ? fb_bytes : (size_t)sw * (size_t)band_cap * 2U));
                h->log_info(TAG, msg);
            }

            ctx.sw = sw;
            ctx.sh = sh;
            ctx.off_x = (FOLO_DISP_W - sw) / 2;
            ctx.off_y = (FOLO_DISP_H - sh) / 2;
            ctx.fb = fb;
            ctx.band = band;
            ctx.band_cap = band_cap;

            uint32_t td0 = h->millis();
            if ((fb || band) && jd_decomp(&jdec, mjpg_out_cb, scale) == JDR_OK) {
                uint32_t td1 = h->millis();
                if (fb) {
                    h->lcd_blit_rgb565(ctx.off_x, ctx.off_y, sw, sh, fb);
                } else if (band && ctx.band_h > 0) {
                    h->lcd_blit_rgb565(ctx.off_x, ctx.off_y + ctx.band_y, sw, ctx.band_h, band);
                }
                uint32_t td2 = h->millis();
                stat_dec_ms += (td1 - td0);
                stat_blit_ms += (td2 - td1);
                frame_count++;
                stat_frames++;
                uint32_t dt = td2 - stat_t0;
                if (stat_frames >= 30 && dt > 0) {
                    uint32_t fps10 = ((uint32_t)stat_frames * 10000U) / dt;
                    char fps_msg[72];
                    snprintf(fps_msg, sizeof(fps_msg), "MJPEG %u.%u fps (%u ms/f: dec=%u blit=%u)",
                             (unsigned)(fps10 / 10U), (unsigned)(fps10 % 10U),
                             (unsigned)(dt / (uint32_t)stat_frames),
                             (unsigned)(stat_dec_ms / (uint32_t)stat_frames),
                             (unsigned)(stat_blit_ms / (uint32_t)stat_frames));
                    h->log_info(TAG, fps_msg);
                    stat_frames = 0;
                    stat_dec_ms = 0;
                    stat_blit_ms = 0;
                    stat_t0 = td2;
                }
            }
        }

        // Smooth 24 FPS pacing (41 ms/frame) + responsive input polling (OK/BACK returns to list like JPEG)
        uint32_t target = t0 + 41U;
        do {
            uint32_t poll_ms = 0;
            int32_t rem = (int32_t)(target - h->millis());
            if (rem > 0) poll_ms = (uint32_t)(rem > 20 ? 20 : rem);
            folo_app_input_t in;
            if (h->poll_input(&in, poll_ms)) {
                if (in.key == FOLO_IN_LEFT || in.key == FOLO_IN_UP) {
                    nav = VIEW_PREV;
                    done = true;
                    break;
                } else if (in.key == FOLO_IN_RIGHT || in.key == FOLO_IN_DOWN) {
                    nav = VIEW_NEXT;
                    done = true;
                    break;
                } else if (in.key == FOLO_IN_BACK || in.key == FOLO_IN_OK) {
                    nav = VIEW_BACK;
                    done = true;
                    break;
                }
            }
        } while ((int32_t)(target - h->millis()) > 0);
    }

    free(fb); free(band);
    free(io); free(fbuf); free(work);
    h->fs_close(fp);
    return nav;
}

// ============================================================================
// Image Viewer Loop (handles JPG / PNG / GIF / MJPEG with L/R switching)
// ============================================================================
static void run_image_viewer(gallery_t *app, int start_idx)
{
    const folo_host_api_t *h = app->h;
    if (app->img_count <= 0) return;

    h->tts_speak("Open");
    int idx = start_idx;
    if (idx < 0 || idx >= app->img_count) idx = 0;

    // Clear LVGL widgets so LVGL does not repaint over our direct-blitted canvas
    if (h->ui_lock(200)) {
        h->ui_clear(HEX_BG);
        h->ui_unlock();
    }
    h->delay_ms(30); // Let LVGL flush the clean black root frame once

    while (1) {
        const img_entry_t *im = &app->imgs[idx];
        app->cursor = idx;

        if (im->fmt == IMG_FMT_GIF || im->fmt == IMG_FMT_MJPEG) {
            view_nav_t nav = (im->fmt == IMG_FMT_GIF)
                                 ? run_gif_viewer(h, im->path)
                                 : run_mjpeg_viewer(h, im->path);
            if (nav == VIEW_PREV) {
                h->tts_speak("Previous");
                idx = (idx + app->img_count - 1) % app->img_count;
                continue;
            } else if (nav == VIEW_NEXT) {
                h->tts_speak("Next");
                idx = (idx + 1) % app->img_count;
                continue;
            } else {
                break;
            }
        }

        bool ok = false;
        if (im->fmt == IMG_FMT_JPG) ok = draw_jpeg(h, im->path);
        else if (im->fmt == IMG_FMT_PNG) ok = draw_png(h, im->path);

        if (!ok) {
            h->lcd_fill_rect(0, 0, FOLO_DISP_W, FOLO_DISP_H, 0x0000);
            if (h->ui_lock(150)) {
                h->ui_label(NULL, 20, 140, 200, "Decode failed", 16, 0xF87171, FOLO_ALIGN_CENTER);
                h->ui_unlock();
            }
        }

        bool exit_view = false;
        while (1) {
            folo_app_input_t in;
            if (!h->poll_input(&in, 50)) continue;
            if (in.key == FOLO_IN_LEFT || in.key == FOLO_IN_UP) {
                h->tts_speak("Previous");
                idx = (idx + app->img_count - 1) % app->img_count;
                break;
            } else if (in.key == FOLO_IN_RIGHT || in.key == FOLO_IN_DOWN) {
                h->tts_speak("Next");
                idx = (idx + 1) % app->img_count;
                break;
            } else if (in.key == FOLO_IN_BACK || in.key == FOLO_IN_OK) {
                exit_view = true;
                break;
            }
        }
        if (exit_view) break;
    }
}

// ============================================================================
// File List UI (consistent 16px JetBrains Mono & x=20..220 alignment grid)
// ============================================================================
static void scan_images(gallery_t *app)
{
    static char names[MAX_IMAGES][NAME_STRIDE];
    int n = app->h->fs_list("/storage", &names[0][0], NAME_STRIDE, MAX_IMAGES);
    app->img_count = 0;
    for (int i = 0; i < n && app->img_count < MAX_IMAGES; i++) {
        img_fmt_t f = detect_fmt(names[i]);
        if (f == IMG_FMT_NONE) continue;
        img_entry_t *e = &app->imgs[app->img_count++];
        snprintf(e->name, sizeof(e->name), "%.47s", names[i]);
        snprintf(e->path, sizeof(e->path), "/storage/%.47s", names[i]);
        e->fmt = f;
    }
}

static void ui_init_shell(gallery_t *app)
{
    const folo_host_api_t *h = app->h;
    if (!h->ui_lock(200)) return;
    h->ui_clear(HEX_BG);

    app->hdr_left  = h->ui_label(NULL, 20, HEADER_Y - 1, 130, "GALLERY", 16, HEX_ACCENT, FOLO_ALIGN_LEFT);
    app->hdr_right = h->ui_label(NULL, 150, HEADER_Y + 2, 70, "", 12, HEX_TEXT_DIM, FOLO_ALIGN_RIGHT);
    h->ui_box(NULL, 20, 38, 200, 1, HEX_BORDER, HEX_BORDER, 0, 0);

    app->body = h->ui_box(NULL, SAFE_X, BODY_Y, SAFE_W, BODY_H, HEX_BG, HEX_BG, 0, 0);

    // Flush-right page scrollbar (x=236..239, 0px gap)
    app->sb_track = h->ui_box(NULL, 236, 54, 4, 236, 0x222222, 0x222222, 0, 0);
    app->sb_thumb = h->ui_box(app->sb_track, 0, 0, 4, 118, 0x909090, 0x909090, 0, 0);
    h->ui_obj_set_hidden(app->sb_track, true);

    app->built_top = -1;
    app->row_count = 0;
    h->ui_unlock();
}

static void trim_basename(char *dst, size_t dst_sz, const char *filename, int max_chars)
{
    const char *dot = strrchr(filename, '.');
    int len = dot ? (int)(dot - filename) : (int)strlen(filename);
    if (len <= max_chars) {
        snprintf(dst, dst_sz, "%.*s", len, filename);
    } else if (max_chars > 2) {
        snprintf(dst, dst_sz, "%.*s..", max_chars - 2, filename);
    } else {
        snprintf(dst, dst_sz, "%.*s", max_chars, filename);
    }
}

static void ui_render_list(gallery_t *app, bool force_rebuild)
{
    const folo_host_api_t *h = app->h;
    int total = app->img_count + 1; // images + Exit
    if (app->cursor < 0) app->cursor = 0;
    if (app->cursor >= total) app->cursor = total - 1;
    app->view_top = (app->cursor / MENU_PER_PAGE) * MENU_PER_PAGE;

    if (!h->ui_lock(200)) return;

    char rbuf[16];
    snprintf(rbuf, sizeof(rbuf), "%d FILE%s", app->img_count, app->img_count == 1 ? "" : "S");
    h->ui_label_set_text(app->hdr_right, rbuf);

    int total_pages = (total + MENU_PER_PAGE - 1) / MENU_PER_PAGE;
    int cur_page = app->view_top / MENU_PER_PAGE;
    if (total_pages > 1) {
        int track_h = 236;
        int thumb_h = track_h / total_pages;
        if (thumb_h < 24) thumb_h = 24;
        int thumb_y = (cur_page == total_pages - 1) ? (track_h - thumb_h) : (cur_page * thumb_h);
        h->ui_obj_set_hidden(app->sb_track, false);
        h->ui_obj_set_size(app->sb_thumb, 4, thumb_h);
        h->ui_obj_set_pos(app->sb_thumb, 0, thumb_y);
    } else {
        h->ui_obj_set_hidden(app->sb_track, true);
    }

    if (force_rebuild || app->view_top != app->built_top) {
        h->ui_obj_clean(app->body);
        app->built_top = app->view_top;
        app->row_count = 0;

        int start = app->view_top;
        int end = start + MENU_PER_PAGE;
        if (end > total) end = total;

        for (int i = start; i < end; i++) {
            int slot = i - start;
            int y = slot * (ROW_H + ROW_GAP);
            char title[20];
            const char *tag = "";
            uint32_t vcol = HEX_TEXT_DIM;

            if (i < app->img_count) {
                trim_basename(title, sizeof(title), app->imgs[i].name, 14);
                tag = fmt_tag(app->imgs[i].fmt);
                vcol = fmt_color(app->imgs[i].fmt);
            } else {
                snprintf(title, sizeof(title), "Exit");
            }

            folo_ui_obj_t card = h->ui_box(app->body, 0, y, SAFE_W, ROW_H, HEX_CARD, HEX_CARD, 1, 10);
            folo_ui_obj_t tl   = h->ui_label(card, 8, 10, 150, title, 16, HEX_TEXT_DIM, FOLO_ALIGN_LEFT);
            folo_ui_obj_t vl   = h->ui_label(card, 158, 10, 50, tag, 16, vcol, FOLO_ALIGN_RIGHT);

            app->row_card[slot]  = card;
            app->row_title[slot] = tl;
            app->row_val[slot]   = vl;
            app->row_map[slot]   = i;
            app->row_count++;
        }
    }

    for (int slot = 0; slot < app->row_count; slot++) {
        int idx = app->row_map[slot];
        bool sel = (idx == app->cursor);
        h->ui_obj_set_style(app->row_card[slot], sel ? HEX_CARD_SEL : HEX_CARD,
                            sel ? HEX_ACCENT : HEX_CARD, 1);
        h->ui_label_set_color(app->row_title[slot], sel ? HEX_TEXT : HEX_TEXT_DIM);
    }

    h->ui_unlock();
}

__attribute__((visibility("default")))
int folo_app_main(const folo_host_api_t *host)
{
    if (!host || host->api_version < FOLO_HOST_API_VERSION) {
        return -1;
    }

    static gallery_t s_app;
    memset(&s_app, 0, sizeof(s_app));
    s_app.h = host;
    s_app.built_top = -1;

    scan_images(&s_app);
    ui_init_shell(&s_app);
    ui_render_list(&s_app, true);
    speak_list_item(&s_app, "Gallery");

    int total = s_app.img_count + 1;
    bool exit_req = false;

    while (!exit_req) {
        folo_app_input_t in;
        if (!host->poll_input(&in, 50)) continue;

        if (in.key == FOLO_IN_UP) {
            s_app.cursor = (s_app.cursor + total - 1) % total;
            sfx_click(host);
            ui_render_list(&s_app, false);
            speak_list_item(&s_app, NULL);
        } else if (in.key == FOLO_IN_DOWN) {
            s_app.cursor = (s_app.cursor + 1) % total;
            sfx_click(host);
            ui_render_list(&s_app, false);
            speak_list_item(&s_app, NULL);
        } else if (in.key == FOLO_IN_BACK) {
            sfx_ok(host);
            exit_req = true;
        } else if (in.key == FOLO_IN_OK) {
            sfx_ok(host);
            if (s_app.cursor < s_app.img_count) {
                run_image_viewer(&s_app, s_app.cursor);
                ui_init_shell(&s_app);
                ui_render_list(&s_app, true);
                speak_list_item(&s_app, "Menu");
            } else {
                exit_req = true;
            }
        }
    }

    return 0;
}
