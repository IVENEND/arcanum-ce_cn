#include "tig/font.h"

#include "tig/art.h"
#include "tig/color.h"
#include "tig/memory.h"
#include "tig/rect.h"
#include "tig/video.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#pragma comment(lib, "gdi32.lib")
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FONT_STACK_SIZE 20
#define CJK_CACHE_SIZE 2048
#define CJK_FONT_SCALE 0.90f
#define CJK_FONT_NAME L"SimSun" // 可改为 L"SimHei"(黑体) 或 L"Microsoft YaHei"(微软雅黑)

typedef struct CjkGlyphCacheEntry {
    unsigned int key; // (codepoint << 8) | (pixel_height & 0xFF)
    unsigned char* bitmap;
    int w;
    int h;
    int xoff;
    int yoff;
    int advance;
    int baseline;
} CjkGlyphCacheEntry;

#ifdef _WIN32
static HDC g_cjk_hdc = NULL;
#endif
static bool g_cjk_ready = false;
static CjkGlyphCacheEntry g_cjk_cache[CJK_CACHE_SIZE];

static bool is_gbk_char(const char* s, int remaining)
{
    if (remaining < 2 || s[0] == '\0' || s[1] == '\0') {
        return false;
    }
    unsigned char b0 = (unsigned char)s[0];
    unsigned char b1 = (unsigned char)s[1];
    return (b0 >= 0x81 && b0 <= 0xFE && b1 >= 0x40 && b1 <= 0xFE && b1 != 0x7F);
}

static int gbk_to_unicode(const char* s)
{
#ifdef _WIN32
    wchar_t wch = 0;
    if (MultiByteToWideChar(936, 0, s, 2, &wch, 1) == 1) {
        return (int)wch;
    }
#endif
    return '?';
}

static void cjk_font_init(void)
{
    memset(g_cjk_cache, 0, sizeof(g_cjk_cache));
#ifdef _WIN32
    g_cjk_hdc = CreateCompatibleDC(NULL);
    g_cjk_ready = (g_cjk_hdc != NULL);
#else
    g_cjk_ready = false;
#endif
}

static void cjk_font_exit(void)
{
    for (int i = 0; i < CJK_CACHE_SIZE; i++) {
        if (g_cjk_cache[i].bitmap) {
            free(g_cjk_cache[i].bitmap);
            g_cjk_cache[i].bitmap = NULL;
        }
        g_cjk_cache[i].key = 0;
    }
#ifdef _WIN32
    if (g_cjk_hdc) {
        DeleteDC(g_cjk_hdc);
        g_cjk_hdc = NULL;
    }
#endif
    g_cjk_ready = false;
}

static CjkGlyphCacheEntry* cjk_get_glyph(int codepoint, int pixel_height)
{
#ifdef _WIN32
    if (!g_cjk_ready || !g_cjk_hdc || pixel_height <= 0) {
        return NULL;
    }
    if (pixel_height > 255) {
        pixel_height = 255;
    }

    unsigned int key = ((unsigned int)codepoint << 8) | (unsigned int)pixel_height;
    unsigned int idx = (key * 2654435761u) % CJK_CACHE_SIZE;
    CjkGlyphCacheEntry* entry = &g_cjk_cache[idx];

    if (entry->key == key) {
        return entry;
    }

    if (entry->bitmap) {
        free(entry->bitmap);
        entry->bitmap = NULL;
    }

    int scaled_h = (int)((float)pixel_height * CJK_FONT_SCALE + 0.5f);
    if (scaled_h < 8) {
        scaled_h = 8;
    }

    bool use_bitmap = (scaled_h <= 18);
    HFONT hfont = CreateFontW(
        -scaled_h, 0, 0, 0,
        FW_NORMAL, FALSE, FALSE, FALSE,
        GB2312_CHARSET,
        OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        use_bitmap ? NONANTIALIASED_QUALITY : ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        CJK_FONT_NAME);

    if (!hfont) {
        return NULL;
    }

    HGDIOBJ old_font = SelectObject(g_cjk_hdc, hfont);

    TEXTMETRICW tm;
    memset(&tm, 0, sizeof(tm));
    GetTextMetricsW(g_cjk_hdc, &tm);

    GLYPHMETRICS gm;
    memset(&gm, 0, sizeof(gm));
    MAT2 mat = { { 0, 1 }, { 0, 0 }, { 0, 0 }, { 0, 1 } };
    UINT fmt = use_bitmap ? GGO_BITMAP : GGO_GRAY8_BITMAP;

    DWORD buf_size = GetGlyphOutlineW(g_cjk_hdc, (UINT)codepoint, fmt, &gm, 0, NULL, &mat);
    entry->w = (int)gm.gmBlackBoxX;
    entry->h = (int)gm.gmBlackBoxY;
    entry->xoff = (int)gm.gmptGlyphOrigin.x;
    entry->yoff = -(int)gm.gmptGlyphOrigin.y;
    entry->advance = (int)gm.gmCellIncX;
    if (entry->advance <= 0) {
        entry->advance = scaled_h;
    }

    int y_pad = (pixel_height - scaled_h) / 2;
    entry->baseline = y_pad + (int)tm.tmAscent;
    entry->key = key;

    if (buf_size != GDI_ERROR && buf_size > 0 && entry->w > 0 && entry->h > 0) {
        unsigned char* raw = (unsigned char*)malloc(buf_size);
        if (raw) {
            if (GetGlyphOutlineW(g_cjk_hdc, (UINT)codepoint, fmt, &gm, buf_size, raw, &mat) != GDI_ERROR) {
                entry->bitmap = (unsigned char*)malloc((size_t)(entry->w * entry->h));
                if (entry->bitmap) {
                    if (use_bitmap) {
                        int stride = ((entry->w + 31) / 32) * 4;
                        for (int r = 0; r < entry->h; r++) {
                            const unsigned char* src_row = raw + r * stride;
                            unsigned char* dst_row = entry->bitmap + r * entry->w;
                            for (int c = 0; c < entry->w; c++) {
                                dst_row[c] = (src_row[c >> 3] & (0x80 >> (c & 7))) ? 255 : 0;
                            }
                        }
                    } else {
                        int stride = (entry->w + 3) & ~3;
                        for (int r = 0; r < entry->h; r++) {
                            const unsigned char* src_row = raw + r * stride;
                            unsigned char* dst_row = entry->bitmap + r * entry->w;
                            for (int c = 0; c < entry->w; c++) {
                                int v = (src_row[c] * 255) / 64;
                                dst_row[c] = (unsigned char)(v > 255 ? 255 : v);
                            }
                        }
                    }
                }
            }
            free(raw);
        }
    }

    SelectObject(g_cjk_hdc, old_font);
    DeleteObject(hfont);

    return entry;
#else
    (void)codepoint;
    (void)pixel_height;
    return NULL;
#endif
}

static void cjk_draw_glyph(TigVideoBuffer* video_buffer, CjkGlyphCacheEntry* g, int x, int y, tig_color_t color, bool add_blend)
{
    if (!g || !g->bitmap || g->w <= 0 || g->h <= 0) {
        return;
    }

    TigVideoBufferData vb_data;
    if (tig_video_buffer_data(video_buffer, &vb_data) != TIG_OK) {
        return;
    }

    bool need_unlock = false;
    if ((vb_data.flags & TIG_VIDEO_BUFFER_LOCKED) == 0) {
        if (tig_video_buffer_lock(video_buffer) != TIG_OK) {
            return;
        }
        need_unlock = true;
        if (tig_video_buffer_data(video_buffer, &vb_data) != TIG_OK) {
            tig_video_buffer_unlock(video_buffer);
            return;
        }
    }

    if (vb_data.pixels != NULL && vb_data.bpp == 32) {
        int dst_x0 = x + g->xoff;
        int dst_y0 = y + g->baseline + g->yoff;

        for (int row = 0; row < g->h; row++) {
            int py = dst_y0 + row;
            if (py < 0 || py >= vb_data.height) {
                continue;
            }
            uint32_t* dst_row = (uint32_t*)((uint8_t*)vb_data.pixels + py * vb_data.pitch);
            const unsigned char* src_row = g->bitmap + row * g->w;

            for (int col = 0; col < g->w; col++) {
                int px = dst_x0 + col;
                if (px < 0 || px >= vb_data.width) {
                    continue;
                }
                int alpha = src_row[col];
                if (alpha == 0) {
                    continue;
                }
                tig_color_t dst_color = dst_row[px];
                if (add_blend) {
                    tig_color_t scaled = tig_color_blend_alpha(color, tig_color_make(0, 0, 0), alpha);
                    dst_row[px] = tig_color_add(scaled, dst_color);
                } else {
                    dst_row[px] = tig_color_blend_alpha(color, dst_color, alpha);
                }
            }
        }
    }

    if (need_unlock) {
        tig_video_buffer_unlock(video_buffer);
    }
}

static int sub_535850(TigVideoBuffer* video_buffer, const char* str, int length, TigArtBlitInfo* blit_info, bool shadow);
static int sub_535C40(tig_art_id_t font_art_id, const char* str, int max_width, int* width_ptr);
static bool tig_font_glyph_data(tig_art_id_t font_art_id, int ch, int* width_ptr, int* height_ptr, int* dx_ptr, int* dy_ptr);

// 0x630CFC
static int tig_font_stack_index;

// 0x630D00
static TigFont* tig_font_stack[FONT_STACK_SIZE];

// 0x630D50
static tig_color_t tig_font_shadow_color;

// 0x630D54
static tig_font_handle_t tig_font_default_font;

// 0x5351D0
int tig_font_init(TigInitInfo* init_info)
{
    TigFont font_data;

    (void)init_info;

    cjk_font_init();

    tig_font_stack_index = -1;
    tig_font_shadow_color = tig_color_make(10, 10, 10);

    font_data.flags = TIG_FONT_SHADOW;
    tig_art_misc_id_create(TIG_ART_SYSTEM_FONT, 0, &(font_data.art_id));
    font_data.scale = 1.5f;
    font_data.str = NULL;
    font_data.color = tig_color_make(255, 255, 255);
    font_data.underline_color = font_data.color;
    font_data.strike_through_color = font_data.color;
    tig_font_create(&font_data, &tig_font_default_font);
    tig_font_push(tig_font_default_font);

    return TIG_OK;
}

// 0x5352C0
void tig_font_exit(void)
{
    tig_font_pop();
    tig_font_destroy(tig_font_default_font);
    cjk_font_exit();
}

// 0x5352E0
void tig_font_create(TigFont* font_data, tig_font_handle_t* font_handle_ptr)
{
    TigFont* copy;
    TigArtAnimData art_anim_data;

    copy = (TigFont*)MALLOC(sizeof(TigFont));
    memcpy(copy, font_data, sizeof(TigFont));

    if (tig_art_anim_data(font_data->art_id, &art_anim_data) != TIG_OK) {
        // Fatal error - missing font art.
        exit(EXIT_FAILURE);
    }

    *font_handle_ptr = (tig_font_handle_t)copy;
}

// 0x535330
void tig_font_destroy(tig_font_handle_t font_handle)
{
    FREE((TigFont*)font_handle);
}

// 0x535340
int tig_font_push(tig_font_handle_t font_handle)
{
    TigFont* font = (TigFont*)font_handle;

    tig_font_stack_index++;
    if (tig_font_stack_index < FONT_STACK_SIZE) {
        tig_font_stack[tig_font_stack_index] = font;
    } else {
        // Font #0 is the default and therefore should be skipped.
        tig_font_stack_index = 1;
        tig_font_stack[tig_font_stack_index] = font;
    }

    return tig_font_stack_index;
}

// 0x535380
void tig_font_pop(void)
{
    if (tig_font_stack_index > 0) {
        tig_font_stack_index--;
    }
}

// 0x535390
void tig_font_measure(TigFont* font)
{
    const char* str;
    int width;
    int height;
    int glyph_width;
    int glyph_height;
    int glyph_dx;
    int glyph_dy;
    int pos;
    int lines;
    int line_length;
    int line_width;

    str = font->str;
    width = font->width;
    height = font->height;
    memcpy(font, tig_font_stack[tig_font_stack_index], sizeof(TigFont));
    font->str = str;
    font->width = width;
    font->height = height;

    width = 0;
    height = 0;

    if (str != NULL) {
        glyph_height = 0;
        lines = 1;
        if (!tig_font_glyph_data(tig_font_stack[tig_font_stack_index]->art_id, ' ', &glyph_width, &glyph_height, &glyph_dx, &glyph_dy)) {
            font->height = 0;
            return;
        }

        if (font->width != 0) {
            pos = 0;
            for (;;) {
                line_length = sub_535C40(tig_font_stack[tig_font_stack_index]->art_id, &(str[pos]), font->width, &line_width);
                if (line_length == -1) {
                    font->height = 0;
                    return;
                }

                pos += line_length;
                if (str[pos] == '\0') {
                    break;
                }

                lines++;
                pos++;
            }
        } else {
            pos = 0;
            while (str[pos] != '\0') {
                if (g_cjk_ready && is_gbk_char(&str[pos], 2)) {
                    int cp = gbk_to_unicode(&str[pos]);
                    CjkGlyphCacheEntry* g = cjk_get_glyph(cp, glyph_height);
                    width += g ? g->advance : glyph_height;
                    pos += 2;
                    continue;
                }

                if (!tig_font_glyph_data(tig_font_stack[tig_font_stack_index]->art_id, str[pos], &glyph_width, &glyph_height, &glyph_dx, &glyph_dy)) {
                    font->height = 0;
                    return;
                }

                if (str[pos + 1] != '\0') {
                    width += glyph_dx;
                } else {
                    width += glyph_width;
                }

                pos++;
            }
        }

        height = glyph_height * lines;

        if ((font->flags & TIG_FONT_SHADOW) != 0) {
            ++height;
            ++width;
        }

        if ((font->flags & TIG_FONT_SCALE) != 0) {
            width = (int)((float)width * font->scale);
            height = (int)((float)height * font->scale);
        }
    }

    if (font->width == 0 || str == NULL) {
        font->width = width;
    }

    font->height = height;
}

// 0x535570
int tig_font_write(TigVideoBuffer* video_buffer, const char* str, const TigRect* rect, TigRect* dirty_rect)
{
    TigArtBlitInfo blit_info;
    TigRect dst_rect;
    TigRect src_rect;
    int glyph_dx;
    int glyph_dy;
    int glyph_height;
    int glyph_width;
    int max_width;
    int max_y;
    int min_dx;
    int num_passes;
    int pass;
    bool shadow;
    int dst_rect_x;
    const char* remainder;

    // NOTE: Initialize to keep compiler happy.
    max_y = 0;

    if (str == NULL) {
        return TIG_OK;
    }

    if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_SHADOW) != 0) {
        num_passes = 2;
        shadow = true;
    } else {
        num_passes = 1;
        shadow = false;
    }

    blit_info.dst_rect = &dst_rect;
    blit_info.src_rect = &src_rect;
    blit_info.dst_video_buffer = video_buffer;

    src_rect.x = 0;
    src_rect.y = 0;

    min_dx = rect->width;
    max_width = 0;

    for (pass = 0; pass < num_passes; pass++) {
        blit_info.flags = 0;

        if (!shadow) {
            blit_info.flags |= TIG_ART_BLT_BLEND_COLOR_CONST;

            if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_BLEND_ADD) != 0) {
                blit_info.flags |= TIG_ART_BLT_BLEND_ADD;
            }

            if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_NO_ALPHA_BLEND) == 0) {
                blit_info.flags |= TIG_ART_BLT_BLEND_ALPHA_SRC;
            }

            blit_info.color = tig_font_stack[tig_font_stack_index]->color;
        }

        dst_rect.x = rect->x;
        dst_rect.y = rect->y;

        if (shadow) {
            blit_info.flags |= TIG_ART_BLT_BLEND_COLOR_CONST;
            ++dst_rect.x;
            ++dst_rect.y;
            blit_info.color = tig_font_shadow_color;
        }

        remainder = str;

        if (!tig_font_glyph_data(tig_font_stack[tig_font_stack_index]->art_id, ' ', &glyph_width, &glyph_height, &glyph_dx, &glyph_dy)) {
            return TIG_ERR_GENERIC;
        }

        max_y = rect->y;
        dst_rect_x = dst_rect.x;

        if (glyph_height <= rect->height) {
            int line_length;
            int line_width;
            int dx;
            int rc;

            while (1) {
                line_length = sub_535C40(tig_font_stack[tig_font_stack_index]->art_id, remainder, rect->width, &line_width);
                if (line_length == -1) {
                    break;
                }

                if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_CENTERED) != 0) {
                    dx = (rect->width - line_width) / 2;
                } else {
                    dx = 0;
                }

                if (dx < min_dx) {
                    min_dx = dx;
                }

                if (line_width > max_width) {
                    max_width = line_width;
                }

                dst_rect.x += dx;

                if (dx != 0 && !shadow) {
                    dst_rect.x = dst_rect_x + dx;
                }

                rc = sub_535850(video_buffer, remainder, line_length + 1, &blit_info, shadow);
                if (rc != TIG_OK) {
                    return rc;
                }

                dst_rect.y += glyph_height;
                dst_rect.x = dst_rect_x;

                max_y += glyph_height;

                if (remainder[line_length] == '\0') {
                    break;
                }

                remainder += line_length + 1;
                if (rect->y + rect->height - max_y < glyph_height) {
                    break;
                }
            }
        }

        shadow = false;
    }

    if (dirty_rect != NULL) {
        dirty_rect->x = rect->x + min_dx;
        dirty_rect->y = rect->y;
        dirty_rect->width = max_width;
        dirty_rect->height = max_y - rect->y + 1;

        if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_SHADOW) != 0) {
            ++dirty_rect->width;
            ++dirty_rect->height;
        }
    }

    return TIG_OK;
}

// 0x535850
int sub_535850(TigVideoBuffer* video_buffer, const char* str, int length, TigArtBlitInfo* blit_info, bool shadow)
{
    tig_art_id_t glyph_art_id;
    int blt_dst_rect_x;
    int blt_dst_rect_y;
    int glyph_dx;
    int glyph_dy;
    int glyph_height;
    int glyph_width;
    int space_width;
    int space_height;
    int space_dx;
    int space_dy;
    int pos;
    int rc;

    glyph_dy = 0;
    rc = TIG_OK;

    blt_dst_rect_x = blit_info->dst_rect->x;
    blt_dst_rect_y = blit_info->dst_rect->y;

    tig_font_glyph_data(tig_font_stack[tig_font_stack_index]->art_id, ' ',
        &space_width, &space_height, &space_dx, &space_dy);

    for (pos = 0; pos < length; pos++) {
        if (str[pos] == '\0') {
            break;
        }

        if (str[pos] != '\n') {
            if (g_cjk_ready && is_gbk_char(&str[pos], length - pos)) {
                int cp = gbk_to_unicode(&str[pos]);
                int target_h = space_height;
                if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_SCALE) != 0) {
                    target_h = (int)((float)target_h * tig_font_stack[tig_font_stack_index]->scale);
                }
                CjkGlyphCacheEntry* g = cjk_get_glyph(cp, target_h);
                if (g) {
                    bool add_blend = (!shadow) && ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_BLEND_ADD) != 0);
                    cjk_draw_glyph(video_buffer, g, blit_info->dst_rect->x, blit_info->dst_rect->y, blit_info->color, add_blend);
                    blit_info->dst_rect->x += g->advance;
                } else {
                    blit_info->dst_rect->x += target_h;
                }
                glyph_dy = space_dy;
                pos++; // Skip second byte of GBK char
                continue;
            }

            glyph_art_id = tig_art_id_frame_set(tig_font_stack[tig_font_stack_index]->art_id,
                (unsigned char)str[pos] - 31);

            if (!tig_font_glyph_data(glyph_art_id, str[pos], &glyph_width, &glyph_height, &glyph_dx, &glyph_dy)) {
                return TIG_ERR_GENERIC;
            }

            if (str[pos] != '\t') {
                blit_info->art_id = glyph_art_id;
                blit_info->src_rect->width = glyph_width;
                blit_info->src_rect->height = glyph_height;
                blit_info->dst_rect->width = glyph_width;
                blit_info->dst_rect->height = glyph_height;

                if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_SCALE) != 0) {
                    blit_info->dst_rect->width = (int)((float)blit_info->dst_rect->width * tig_font_stack[tig_font_stack_index]->scale);
                    blit_info->dst_rect->height = (int)((float)blit_info->dst_rect->height * tig_font_stack[tig_font_stack_index]->scale);
                }

                rc = tig_art_blit(blit_info);
                if (rc != TIG_OK) {
                    return rc;
                }
            }

            if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_SCALE) != 0) {
                blit_info->dst_rect->x += (int)((float)glyph_dx * tig_font_stack[tig_font_stack_index]->scale);
            } else {
                blit_info->dst_rect->x += glyph_dx;
            }
        }
    }

    if (*str != '\0'
        && (tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_UNDERLINE) != 0) {
        int y = blit_info->dst_rect->y;

        blit_info->dst_rect->width = blit_info->dst_rect->x - blt_dst_rect_x;
        blit_info->dst_rect->height = 1;
        blit_info->dst_rect->x = blt_dst_rect_x;
        blit_info->dst_rect->y = blt_dst_rect_y;

        if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_SCALE) != 0) {
            blit_info->dst_rect->y += (int)((float)glyph_dy * tig_font_stack[tig_font_stack_index]->scale);
        } else {
            blit_info->dst_rect->y += glyph_dy;
        }

        if (shadow) {
            ++blit_info->dst_rect->x;
            ++blit_info->dst_rect->y;
            --blit_info->dst_rect->width;
            tig_video_buffer_fill(video_buffer,
                blit_info->dst_rect,
                tig_color_make(10, 10, 10));
            --blit_info->dst_rect->x;
            --blit_info->dst_rect->y;
            ++blit_info->dst_rect->width;
        }

        rc = tig_video_buffer_fill(video_buffer,
            blit_info->dst_rect,
            tig_font_stack[tig_font_stack_index]->underline_color);

        blit_info->dst_rect->y = y;
    }

    if (*str != '\0'
        && (tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_STRIKE_THROUGH) != 0) {
        int y = blit_info->dst_rect->y;

        blit_info->dst_rect->width = blit_info->dst_rect->x - blt_dst_rect_x;
        blit_info->dst_rect->height = 1;
        blit_info->dst_rect->x = blt_dst_rect_x;
        blit_info->dst_rect->y = blt_dst_rect_y;

        if ((tig_font_stack[tig_font_stack_index]->flags & TIG_FONT_SCALE) != 0) {
            blit_info->dst_rect->y += (int)((float)glyph_dy * tig_font_stack[tig_font_stack_index]->scale / 2.0f);
        } else {
            blit_info->dst_rect->y += glyph_dy / 2;
        }

        if (shadow) {
            ++blit_info->dst_rect->x;
            ++blit_info->dst_rect->y;
            --blit_info->dst_rect->width;
            rc = tig_video_buffer_fill(video_buffer,
                blit_info->dst_rect,
                tig_color_make(10, 10, 10));
            --blit_info->dst_rect->x;
            --blit_info->dst_rect->y;
            ++blit_info->dst_rect->width;
        }

        tig_video_buffer_fill(video_buffer,
            blit_info->dst_rect,
            tig_font_stack[tig_font_stack_index]->strike_through_color);

        blit_info->dst_rect->y = y;
    }

    return rc;
}

// 0x535C40
int sub_535C40(tig_art_id_t font_art_id, const char* str, int max_width, int* width_ptr)
{
    int glyph_width;
    int glyph_height;
    int glyph_dx;
    int glyph_dy;
    int space_width;
    int space_height;
    int space_dx;
    int space_dy;
    int pos;
    int prev;
    int width;
    int total_width;

    if (!tig_font_glyph_data(font_art_id, ' ', &space_width, &space_height, &space_dx, &space_dy)) {
        return -1;
    }

    total_width = 0;
    prev = -1;
    pos = 0;
    while (str[pos] != '\0') {
        if (str[pos] == '\n') {
            prev = pos;
            *width_ptr = total_width;
            break;
        }

        if (g_cjk_ready && is_gbk_char(&str[pos], 2)) {
            int cp = gbk_to_unicode(&str[pos]);
            CjkGlyphCacheEntry* g = cjk_get_glyph(cp, space_height);
            int cjk_w = g ? g->advance : space_height;

            if (total_width + cjk_w > max_width) {
                if (prev == -1) {
                    // Force at least one CJK character on this line
                    total_width += cjk_w;
                    prev = pos + 1;
                    *width_ptr = total_width;
                }
                break;
            }

            total_width += cjk_w;
            prev = pos + 1; // Allow line break right after any CJK char
            *width_ptr = total_width;
            pos += 2;
            continue;
        }

        if (!tig_font_glyph_data(font_art_id, (unsigned char)str[pos], &glyph_width, &glyph_height, &glyph_dx, &glyph_dy)) {
            return -1;
        }

        if (str[pos] == ' ') {
            prev = pos;
            *width_ptr = total_width;
        }

        width = str[pos + 1] != '\0' ? glyph_dx : glyph_width;

        if (total_width + width > max_width) {
            break;
        }

        total_width += glyph_dx;

        if (str[pos] == '-') {
            prev = pos;
            *width_ptr = total_width;
        }

        pos++;
    }

    if (str[pos] != '\0') {
        if (prev != pos) {
            pos = prev;
        }
    } else {
        *width_ptr = total_width;
    }

    return pos;
}

// 0x535D10
bool tig_font_glyph_data(tig_art_id_t font_art_id, int ch, int* width_ptr, int* height_ptr, int* dx_ptr, int* dy_ptr)
{
    TigArtFrameData glyph_frame_data;
    tig_art_id_t glyph_art_id;

    glyph_art_id = tig_art_id_frame_set(font_art_id, (unsigned char)ch - 31);
    if (tig_art_frame_data(glyph_art_id, &glyph_frame_data) != TIG_OK) {
        return false;
    }

    *width_ptr = glyph_frame_data.width;
    *height_ptr = glyph_frame_data.height;
    *dx_ptr = glyph_frame_data.hot_x;
    *dy_ptr = glyph_frame_data.hot_y;

    if ((unsigned char)ch == '\t') {
        *dx_ptr += 20;
    }

    return true;
}
