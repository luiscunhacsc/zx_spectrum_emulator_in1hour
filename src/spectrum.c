#ifndef _WIN32
#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>
#endif

#ifdef ZX_WIN32_CUSTOM_MAIN
#define SDL_MAIN_HANDLED
#endif
#include <SDL2/SDL.h>
#include "z80.h"
#include "ay8912.h"

/* Display & Audio Constants */
#define SCREEN_W          256
#define SCREEN_H          192
#define BORDER_PX         32
#define TOTAL_W           (SCREEN_W + BORDER_PX * 2)
#define TOTAL_H           (SCREEN_H + BORDER_PX * 2)
#define TV_W              1200
#define TV_H              900
#define TV_SCREEN_SCALE   3
#define TV_SCREEN_W       (TOTAL_W * TV_SCREEN_SCALE)
#define TV_SCREEN_H       (TOTAL_H * TV_SCREEN_SCALE)
#define TV_SCREEN_X       ((TV_W - TV_SCREEN_W) / 2)
#define TV_SCREEN_Y       ((TV_H - TV_SCREEN_H) / 2)
#define SAMPLE_RATE       44100
#define SAMPLES_PER_FRAME (SAMPLE_RATE / 50)

/* OSD Menu Resolution (80x60 character cells using 8x8 ROM font) */
#define OSD_W             640
#define OSD_H             480
#define MAX_PATH_BYTES    1024
#define MAX_MENU_ITEMS    512
#define MENU_VISIBLE_ROWS 18

typedef enum {
    MODEL_48K  = 0,
    MODEL_128K = 1
} zx_model_t;

typedef enum {
    UI_NONE     = 0,
    UI_MENU_F5  = 1,
    UI_KEYB_F8  = 2
} ui_mode_t;

typedef enum {
    ENTRY_DIR = 0,
    ENTRY_TAP = 1,
    ENTRY_SNA = 2,
    ENTRY_Z80 = 3
} entry_kind_t;

typedef struct {
    char         name[256];
    char         full_path[MAX_PATH_BYTES];
    entry_kind_t kind;
} menu_entry_t;

typedef struct {
    char         current_dir[MAX_PATH_BYTES];
    menu_entry_t items[MAX_MENU_ITEMS];
    int          count;
    int          program_count;
    int          selected;
    int          scroll;
    char         status_msg[128];
} program_menu_t;

typedef struct {
    bool key_matrix[8][5];
    bool lshift, rshift;
    bool lctrl, rctrl;
    bool tab_ext;
    bool backspace;
    bool left, down, up, right;
    bool comma, period, semicolon;
} zx_kbd_state_t;

typedef struct {
    z80_t          cpu;
    ay8912_t       ay;
    zx_model_t     model;
    uint32_t       tstates_per_frame;

    /* Available ROM images */
    uint8_t        rom48[16384];
    uint8_t        rom128[2][16384];
    bool           has_rom48;
    bool           has_rom128;

    /* Active Memory: 2 x 16KB ROM slots + 8 x 16KB RAM Banks */
    uint8_t        rom[2][16384];
    uint8_t        ram[8][16384];

    /* 0x7FFD Paging State */
    uint8_t        ram_bank;
    bool           shadow_screen;
    uint8_t        rom_bank;
    bool           paging_locked;

    /* ULA State */
    uint8_t        border_color;
    uint8_t        speaker_level;
    uint8_t        key_rows[8];
    zx_kbd_state_t kbd;
    uint32_t       frame_counter;

    /* Audio Buffer */
    int16_t        audio_buf[SAMPLES_PER_FRAME];
    uint32_t       audio_pos;

    /* .TAP Tape State */
    uint8_t       *tap_data;
    size_t         tap_size;
    size_t         tap_pos;
    uint32_t       tap_blocks_loaded;
    bool           tap_trap_fired;
} zx_t;

static const uint32_t zx_palette[16] = {
    0xFF000000, 0xFF0000D7, 0xFFD70000, 0xFFD700D7,
    0xFF00D700, 0xFF00D7D7, 0xFFD7D700, 0xFFD7D7D7,
    0xFF000000, 0xFF0000FF, 0xFFFF0000, 0xFFFF00FF,
    0xFF00FF00, 0xFF00FFFF, 0xFFFFFF00, 0xFFFFFFFF
};

static int str_icmp(const char *a, const char *b) {
    while (*a && *b) {
        int d = tolower((unsigned char)*a) - tolower((unsigned char)*b);
        if (d != 0) return d;
        a++; b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

/* --- Cross-Platform UTF-8 File & Directory Helpers --- */

#ifdef _WIN32
static bool win32_to_wide(const char *src, wchar_t *dst, int dst_cap) {
    if (!src || dst_cap <= 0) return false;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, -1, dst, dst_cap);
    if (n > 0) return true;
    n = MultiByteToWideChar(CP_ACP, 0, src, -1, dst, dst_cap);
    return n > 0;
}

static bool win32_to_utf8(const wchar_t *src, char *dst, int dst_cap) {
    if (!src || dst_cap <= 0) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, dst_cap, NULL, NULL);
    return n > 0;
}
#endif

static FILE *fopen_utf8(const char *path, const char *mode) {
#ifdef _WIN32
    wchar_t wpath[MAX_PATH_BYTES];
    wchar_t wmode[16];
    if (!win32_to_wide(path, wpath, MAX_PATH_BYTES)) return NULL;
    if (!win32_to_wide(mode, wmode, 16)) return NULL;
    return _wfopen(wpath, wmode);
#else
    return fopen(path, mode);
#endif
}

static bool get_cwd_utf8(char *out, size_t cap) {
#ifdef _WIN32
    wchar_t wbuf[MAX_PATH_BYTES];
    DWORD len = GetCurrentDirectoryW(MAX_PATH_BYTES, wbuf);
    if (len == 0 || len >= MAX_PATH_BYTES) return false;
    return win32_to_utf8(wbuf, out, (int)cap);
#else
    return getcwd(out, cap) != NULL;
#endif
}

static bool resolve_dir_utf8(const char *base, const char *rel, char *out, size_t cap) {
    char combined[MAX_PATH_BYTES * 2];
    if (!rel || rel[0] == '\0') {
        snprintf(combined, sizeof(combined), "%s", base);
    } else {
#ifdef _WIN32
        snprintf(combined, sizeof(combined), "%s\\%s", base, rel);
#else
        snprintf(combined, sizeof(combined), "%s/%s", base, rel);
#endif
    }

#ifdef _WIN32
    wchar_t wcomb[MAX_PATH_BYTES * 2];
    wchar_t wfull[MAX_PATH_BYTES];
    if (!win32_to_wide(combined, wcomb, MAX_PATH_BYTES * 2)) return false;
    DWORD n = GetFullPathNameW(wcomb, MAX_PATH_BYTES, wfull, NULL);
    if (n == 0 || n >= MAX_PATH_BYTES) return false;
    DWORD attr = GetFileAttributesW(wfull);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
    if (!win32_to_utf8(wfull, out, (int)cap)) return false;
    size_t slen = strlen(out);
    while (slen > 3 && (out[slen - 1] == '\\' || out[slen - 1] == '/')) {
        out[--slen] = '\0';
    }
    return true;
#else
    char resolved[PATH_MAX];
    if (!realpath(combined, resolved)) return false;
    struct stat st;
    if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    snprintf(out, cap, "%s", resolved);
    return true;
#endif
}

static entry_kind_t classify_program_ext(const char *filename, bool *supported) {
    const char *ext = strrchr(filename, '.');
    *supported = false;
    if (!ext) return ENTRY_TAP;
    if (str_icmp(ext, ".tap") == 0) { *supported = true; return ENTRY_TAP; }
    if (str_icmp(ext, ".sna") == 0) { *supported = true; return ENTRY_SNA; }
    if (str_icmp(ext, ".z80") == 0) { *supported = true; return ENTRY_Z80; }
    return ENTRY_TAP;
}

static int compare_menu_entries(const void *pa, const void *pb) {
    const menu_entry_t *a = (const menu_entry_t *)pa;
    const menu_entry_t *b = (const menu_entry_t *)pb;
    if (a->kind == ENTRY_DIR && b->kind != ENTRY_DIR) return -1;
    if (a->kind != ENTRY_DIR && b->kind == ENTRY_DIR) return 1;
    if (a->kind == ENTRY_DIR && b->kind == ENTRY_DIR) {
        if (strcmp(a->name, "..") == 0) return -1;
        if (strcmp(b->name, "..") == 0) return 1;
    }
    return str_icmp(a->name, b->name);
}

static void menu_scan_directory(program_menu_t *menu, const char *dir_path) {
    char canonical[MAX_PATH_BYTES];
    if (resolve_dir_utf8(dir_path, NULL, canonical, sizeof(canonical))) {
        snprintf(menu->current_dir, sizeof(menu->current_dir), "%s", canonical);
    } else {
        snprintf(menu->current_dir, sizeof(menu->current_dir), "%s", dir_path);
    }

    menu->count = 0;
    menu->program_count = 0;
    menu->selected = 0;
    menu->scroll = 0;
    menu->status_msg[0] = '\0';

    /* Parent directory entry [..] if not already at filesystem root */
    char parent_dir[MAX_PATH_BYTES];
    if (resolve_dir_utf8(menu->current_dir, "..", parent_dir, sizeof(parent_dir)) &&
        str_icmp(parent_dir, menu->current_dir) != 0) {
        menu_entry_t *e = &menu->items[menu->count++];
        snprintf(e->name, sizeof(e->name), "..");
        snprintf(e->full_path, sizeof(e->full_path), "%s", parent_dir);
        e->kind = ENTRY_DIR;
    }

#ifdef _WIN32
    char pattern[MAX_PATH_BYTES + 8];
    snprintf(pattern, sizeof(pattern), "%s\\*", menu->current_dir);
    wchar_t wpattern[MAX_PATH_BYTES + 8];
    if (win32_to_wide(pattern, wpattern, MAX_PATH_BYTES + 8)) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(wpattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) continue;
                if (menu->count >= MAX_MENU_ITEMS) break;

                char fname[256];
                if (!win32_to_utf8(fd.cFileName, fname, sizeof(fname))) continue;
                if (fname[0] == '.') continue;

                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    menu_entry_t *e = &menu->items[menu->count++];
                    snprintf(e->name, sizeof(e->name), "%s", fname);
                    snprintf(e->full_path, sizeof(e->full_path), "%s\\%s", menu->current_dir, fname);
                    e->kind = ENTRY_DIR;
                } else {
                    bool ok = false;
                    entry_kind_t kind = classify_program_ext(fname, &ok);
                    if (ok) {
                        menu_entry_t *e = &menu->items[menu->count++];
                        snprintf(e->name, sizeof(e->name), "%s", fname);
                        snprintf(e->full_path, sizeof(e->full_path), "%s\\%s", menu->current_dir, fname);
                        e->kind = kind;
                        menu->program_count++;
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
#else
    DIR *d = opendir(menu->current_dir);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL && menu->count < MAX_MENU_ITEMS) {
            if (ent->d_name[0] == '.') continue;
            char full[MAX_PATH_BYTES];
            snprintf(full, sizeof(full), "%s/%s", menu->current_dir, ent->d_name);
            struct stat st;
            if (stat(full, &st) != 0) continue;
            if (S_ISDIR(st.st_mode)) {
                menu_entry_t *e = &menu->items[menu->count++];
                snprintf(e->name, sizeof(e->name), "%s", ent->d_name);
                snprintf(e->full_path, sizeof(e->full_path), "%s", full);
                e->kind = ENTRY_DIR;
            } else if (S_ISREG(st.st_mode)) {
                bool ok = false;
                entry_kind_t kind = classify_program_ext(ent->d_name, &ok);
                if (ok) {
                    menu_entry_t *e = &menu->items[menu->count++];
                    snprintf(e->name, sizeof(e->name), "%s", ent->d_name);
                    snprintf(e->full_path, sizeof(e->full_path), "%s", full);
                    e->kind = kind;
                    menu->program_count++;
                }
            }
        }
        closedir(d);
    }
#endif

    if (menu->count > 1) {
        qsort(menu->items, (size_t)menu->count, sizeof(menu_entry_t), compare_menu_entries);
    }

    /* Pre-select the first playable program in the folder if one exists */
    for (int i = 0; i < menu->count; i++) {
        if (menu->items[i].kind != ENTRY_DIR) {
            menu->selected = i;
            if (menu->selected >= MENU_VISIBLE_ROWS) {
                menu->scroll = menu->selected - MENU_VISIBLE_ROWS + 1;
            }
            break;
        }
    }
}

/* --- Memory Bus --- */

static uint8_t zx_mem_read(void *ud, uint16_t addr) {
    zx_t *zx = (zx_t *)ud;
    uint16_t offset = addr & 0x3FFF;

    switch (addr >> 14) {
        case 0: return zx->rom[zx->rom_bank][offset];
        case 1: return zx->ram[5][offset];
        case 2: return zx->ram[2][offset];
        case 3: return zx->ram[zx->ram_bank][offset];
    }
    return 0xFF;
}

static void zx_mem_write(void *ud, uint16_t addr, uint8_t val) {
    zx_t *zx = (zx_t *)ud;
    uint16_t offset = addr & 0x3FFF;

    switch (addr >> 14) {
        case 0: return;
        case 1: zx->ram[5][offset] = val; break;
        case 2: zx->ram[2][offset] = val; break;
        case 3: zx->ram[zx->ram_bank][offset] = val; break;
    }
}

/* --- I/O Bus --- */

static uint8_t zx_io_read(void *ud, uint16_t port) {
    zx_t *zx = (zx_t *)ud;

    if (zx->model == MODEL_128K && (port & 0xC002) == 0xC000) {
        return zx->ay.regs[zx->ay.selected_reg & 0x0F];
    }

    if ((port & 0x0001) == 0) {
        uint8_t high_byte = (uint8_t)(port >> 8);
        uint8_t result = 0xBF;
        for (int row = 0; row < 8; row++) {
            if ((high_byte & (1 << row)) == 0) {
                result &= zx->key_rows[row];
            }
        }
        return result;
    }

    if ((port & 0x00FF) == 0x001F) {
        return 0x00; /* Kempston Joystick */
    }

    return 0xFF;
}

static void zx_io_write(void *ud, uint16_t port, uint8_t val) {
    zx_t *zx = (zx_t *)ud;

    if (zx->model == MODEL_128K) {
        if ((port & 0x8002) == 0x0000 && !zx->paging_locked) {
            zx->ram_bank      = val & 0x07;
            zx->shadow_screen = (val & 0x08) != 0;
            zx->rom_bank      = (val & 0x10) ? 1 : 0;
            zx->paging_locked = (val & 0x20) != 0;
        }
        if ((port & 0xC002) == 0xC000) {
            zx->ay.selected_reg = val & 0x0F;
        }
        if ((port & 0xC002) == 0x8000) {
            ay_write_reg(&zx->ay, zx->ay.selected_reg, val);
        }
    }

    if ((port & 0x0001) == 0) {
        zx->border_color  = val & 0x07;
        zx->speaker_level = (val & 0x10) ? 1 : 0;
    }
}

/* --- Keyboard Matrix (Modifier-Safe with Extended Shift Support) --- */

static void zx_clear_keys(zx_t *zx) {
    memset(&zx->kbd, 0, sizeof(zx->kbd));
    memset(zx->key_rows, 0xFF, sizeof(zx->key_rows));
}

static void zx_rebuild_key_rows(zx_t *zx) {
    for (int r = 0; r < 8; r++) {
        uint8_t row_val = 0xFF;
        for (int b = 0; b < 5; b++) {
            if (zx->kbd.key_matrix[r][b]) {
                row_val &= (uint8_t)~(1 << b);
            }
        }
        zx->key_rows[r] = row_val;
    }

    bool shift_held = zx->kbd.lshift || zx->kbd.rshift;
    bool ctrl_held  = zx->kbd.lctrl  || zx->kbd.rctrl;

    /* CAPS SHIFT: Left/Right Shift, Extended Shift (Tab), or Cursor/Backspace shortcuts */
    if (shift_held || zx->kbd.tab_ext || zx->kbd.backspace ||
        zx->kbd.left || zx->kbd.down || zx->kbd.up || zx->kbd.right) {
        zx->key_rows[0] &= ~1;
    }

    /* SYMBOL SHIFT: Left/Right Ctrl, Extended Shift (Tab), or 128K punctuation shortcuts */
    if (ctrl_held || zx->kbd.tab_ext) {
        zx->key_rows[7] &= ~(1 << 1);
    }

    /* Convenience 128K+ keys */
    if (zx->kbd.backspace) zx->key_rows[4] &= ~1;          /* CAPS + 0 (DELETE) */
    if (zx->kbd.left)      zx->key_rows[3] &= ~(1 << 4);   /* CAPS + 5 */
    if (zx->kbd.down)      zx->key_rows[4] &= ~(1 << 4);   /* CAPS + 6 */
    if (zx->kbd.up)        zx->key_rows[4] &= ~(1 << 3);   /* CAPS + 7 */
    if (zx->kbd.right)     zx->key_rows[4] &= ~(1 << 2);   /* CAPS + 8 */

    if (!shift_held) {
        if (zx->kbd.comma) {
            zx->key_rows[7] &= ~(1 << 1);
            zx->key_rows[7] &= ~(1 << 3); /* SYMBOL + N */
        }
        if (zx->kbd.period) {
            zx->key_rows[7] &= ~(1 << 1);
            zx->key_rows[7] &= ~(1 << 2); /* SYMBOL + M */
        }
        if (zx->kbd.semicolon) {
            zx->key_rows[7] &= ~(1 << 1);
            zx->key_rows[5] &= ~(1 << 1); /* SYMBOL + O */
        }
    }
}

static void zx_update_key(zx_t *zx, SDL_Keycode key, bool pressed) {
    switch (key) {
        case SDLK_LSHIFT:    zx->kbd.lshift    = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_RSHIFT:    zx->kbd.rshift    = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_LCTRL:     zx->kbd.lctrl     = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_RCTRL:     zx->kbd.rctrl     = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_TAB:       zx->kbd.tab_ext   = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_BACKSPACE: zx->kbd.backspace = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_LEFT:      zx->kbd.left      = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_DOWN:      zx->kbd.down      = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_UP:        zx->kbd.up        = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_RIGHT:     zx->kbd.right     = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_COMMA:     zx->kbd.comma     = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_PERIOD:    zx->kbd.period    = pressed; zx_rebuild_key_rows(zx); return;
        case SDLK_SEMICOLON: zx->kbd.semicolon = pressed; zx_rebuild_key_rows(zx); return;
        default: break;
    }

    int row = -1, bit = -1;
    switch (key) {
        case SDLK_z: row = 0; bit = 1; break;
        case SDLK_x: row = 0; bit = 2; break;
        case SDLK_c: row = 0; bit = 3; break;
        case SDLK_v: row = 0; bit = 4; break;

        case SDLK_a: row = 1; bit = 0; break;
        case SDLK_s: row = 1; bit = 1; break;
        case SDLK_d: row = 1; bit = 2; break;
        case SDLK_f: row = 1; bit = 3; break;
        case SDLK_g: row = 1; bit = 4; break;

        case SDLK_q: row = 2; bit = 0; break;
        case SDLK_w: row = 2; bit = 1; break;
        case SDLK_e: row = 2; bit = 2; break;
        case SDLK_r: row = 2; bit = 3; break;
        case SDLK_t: row = 2; bit = 4; break;

        case SDLK_1: row = 3; bit = 0; break;
        case SDLK_2: row = 3; bit = 1; break;
        case SDLK_3: row = 3; bit = 2; break;
        case SDLK_4: row = 3; bit = 3; break;
        case SDLK_5: row = 3; bit = 4; break;

        case SDLK_0: row = 4; bit = 0; break;
        case SDLK_9: row = 4; bit = 1; break;
        case SDLK_8: row = 4; bit = 2; break;
        case SDLK_7: row = 4; bit = 3; break;
        case SDLK_6: row = 4; bit = 4; break;

        case SDLK_p: row = 5; bit = 0; break;
        case SDLK_o: row = 5; bit = 1; break;
        case SDLK_i: row = 5; bit = 2; break;
        case SDLK_u: row = 5; bit = 3; break;
        case SDLK_y: row = 5; bit = 4; break;

        case SDLK_RETURN: case SDLK_KP_ENTER: row = 6; bit = 0; break;
        case SDLK_l: row = 6; bit = 1; break;
        case SDLK_k: row = 6; bit = 2; break;
        case SDLK_j: row = 6; bit = 3; break;
        case SDLK_h: row = 6; bit = 4; break;

        case SDLK_SPACE: row = 7; bit = 0; break;
        case SDLK_m:     row = 7; bit = 2; break;
        case SDLK_n:     row = 7; bit = 3; break;
        case SDLK_b:     row = 7; bit = 4; break;
        default: return;
    }

    zx->kbd.key_matrix[row][bit] = pressed;
    zx_rebuild_key_rows(zx);
}

/* --- ROM Trap at 0x0556 / 0x0562 (LD-BYTES) --- */

static void zx_trap_tape_load(zx_t *zx, bool after_ex_af) {
    z80_t *c = &zx->cpu;
    uint8_t expected_flag = after_ex_af ? c->a_ : c->a;
    bool is_load = ((after_ex_af ? c->f_ : c->f) & Z80_FLAG_C) != 0;

    #define ROM_RET() do { \
        uint16_t lo = zx_mem_read(zx, c->sp); \
        uint16_t hi = zx_mem_read(zx, c->sp + 1); \
        c->sp += 2; \
        c->pc = (uint16_t)((hi << 8) | lo); \
    } while (0)

    while (zx->tap_pos + 2 <= zx->tap_size) {
        uint16_t block_len = (uint16_t)(zx->tap_data[zx->tap_pos] |
                                       (zx->tap_data[zx->tap_pos + 1] << 8));
        zx->tap_pos += 2;

        if (block_len < 2 || zx->tap_pos + block_len > zx->tap_size) {
            zx->tap_pos = zx->tap_size;
            c->f &= ~Z80_FLAG_C;
            ROM_RET();
            return;
        }

        uint8_t flag = zx->tap_data[zx->tap_pos];
        uint8_t *payload = &zx->tap_data[zx->tap_pos + 1];
        uint16_t payload_len = (uint16_t)(block_len - 2);
        zx->tap_pos += block_len;

        if (flag != expected_flag) continue;

        uint8_t checksum = flag;
        uint16_t bytes_to_copy = (c->de < payload_len) ? c->de : payload_len;

        bool force_basic_autostart = (is_load && zx->tap_blocks_loaded == 0 &&
                                      flag == 0x00 && payload_len == 17 &&
                                      payload[0] == 0x00 && (payload[14] & 0x80) != 0);

        for (uint16_t i = 0; i < bytes_to_copy; i++) {
            uint8_t byte = payload[i];
            checksum ^= byte;
            if (is_load) {
                uint8_t mem_byte = (force_basic_autostart && (i == 13 || i == 14)) ? 0x00 : byte;
                zx_mem_write(zx, c->ix, mem_byte);
            } else if (zx_mem_read(zx, c->ix) != byte) {
                c->f &= ~Z80_FLAG_C;
                ROM_RET();
                return;
            }
            c->ix++;
            c->de--;
        }

        if (c->de == 0 && checksum == payload[payload_len]) c->f |= Z80_FLAG_C;
        else c->f &= ~Z80_FLAG_C;

        zx->border_color = 5;
        zx->tap_blocks_loaded++;
        zx->tap_trap_fired = true;
        ROM_RET();
        return;
    }

    c->f &= ~Z80_FLAG_C;
    ROM_RET();
    #undef ROM_RET
}

/* --- Machine Setup & File Loaders (.TAP, .SNA, .Z80) --- */

static void zx_apply_model_roms(zx_t *zx, zx_model_t target_model) {
    if (target_model == MODEL_128K && zx->has_rom128) {
        zx->model = MODEL_128K;
        memcpy(zx->rom[0], zx->rom128[0], 16384);
        memcpy(zx->rom[1], zx->rom128[1], 16384);
        zx->tstates_per_frame = 70908;
    } else if (zx->has_rom48) {
        zx->model = MODEL_48K;
        memcpy(zx->rom[0], zx->rom48, 16384);
        zx->tstates_per_frame = 69888;
    } else if (zx->has_rom128) {
        zx->model = MODEL_128K;
        memcpy(zx->rom[0], zx->rom128[0], 16384);
        memcpy(zx->rom[1], zx->rom128[1], 16384);
        zx->tstates_per_frame = 70908;
    }
}

static void zx_reset_machine(zx_t *zx) {
    z80_reset(&zx->cpu);
    ay_init(&zx->ay);
    memset(zx->ram, 0, sizeof(zx->ram));
    zx_clear_keys(zx);
    zx->border_color = 7;
    zx->speaker_level = 0;
    zx->ram_bank = 0;
    zx->shadow_screen = false;
    zx->rom_bank = 0;
    zx->paging_locked = (zx->model == MODEL_48K);
}

static void zx_step_silent_frames(zx_t *zx, int count) {
    for (int f = 0; f < count; f++) {
        z80_set_int(&zx->cpu, true, 0xFF);
        uint32_t frame_cycles = 0;
        while (frame_cycles < zx->tstates_per_frame) {
            bool basic_rom_active = (zx->model == MODEL_48K) || (zx->rom_bank == 1);
            if (basic_rom_active && zx->tap_data != NULL && zx->tap_pos < zx->tap_size) {
                if (zx->cpu.pc == 0x0556) {
                    zx_trap_tape_load(zx, false);
                } else if (zx->cpu.pc == 0x0562) {
                    zx_trap_tape_load(zx, true);
                }
            }
            uint32_t step = z80_step(&zx->cpu);
            frame_cycles += step;
            if (zx->model == MODEL_128K) {
                (void)ay_step(&zx->ay, step);
            }
            if (frame_cycles >= 32 && zx->cpu.int_line) {
                z80_set_int(&zx->cpu, false, 0xFF);
            }
        }
    }
}

static bool zx_load_tap(zx_t *zx, const char *path) {
    FILE *f = fopen_utf8(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return false; }

    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    size_t nread = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (nread == 0) { free(buf); return false; }

    free(zx->tap_data);
    zx->tap_data = buf;
    zx->tap_size = nread;
    zx->tap_pos = 0;
    zx->tap_blocks_loaded = 0;
    return true;
}

static bool zx_run_tap_immediately(zx_t *zx, const char *path) {
    if (!zx_load_tap(zx, path)) return false;

    zx_reset_machine(zx);
    zx->tap_pos = 0;
    zx->tap_blocks_loaded = 0;

    if (zx->model == MODEL_128K) {
        /* Boot to 128K Startup Menu and select "Tape Loader" (first item) */
        zx_step_silent_frames(zx, 85);
        zx->key_rows[6] &= ~1; /* Press ENTER */
        zx_step_silent_frames(zx, 4);
        zx->key_rows[6] |= 1;  /* Release ENTER */
    } else {
        /* Boot to 48K BASIC prompt and enter LOAD "" */
        zx_step_silent_frames(zx, 120);
        zx->key_rows[6] &= ~(1 << 3); zx_step_silent_frames(zx, 4);
        zx->key_rows[6] |=  (1 << 3); zx_step_silent_frames(zx, 4);
        zx->key_rows[7] &= ~(1 << 1); zx_step_silent_frames(zx, 2);
        zx->key_rows[5] &= ~1;        zx_step_silent_frames(zx, 4);
        zx->key_rows[5] |=  1;        zx_step_silent_frames(zx, 4);
        zx->key_rows[5] &= ~1;        zx_step_silent_frames(zx, 4);
        zx->key_rows[5] |=  1;
        zx->key_rows[7] |=  (1 << 1); zx_step_silent_frames(zx, 4);
        zx->key_rows[6] &= ~1;        zx_step_silent_frames(zx, 4);
        zx->key_rows[6] |=  1;
    }

    /* Fast-forward through ROM tape trap calls until initial program starts executing */
    int idle_frames = 0;
    for (int f = 0; f < 650; f++) {
        zx->tap_trap_fired = false;
        zx_step_silent_frames(zx, 1);

        if (zx->tap_trap_fired) {
            idle_frames = 0;
        } else {
            idle_frames++;
        }

        if (zx->tap_blocks_loaded > 0) {
            if (zx->tap_pos >= zx->tap_size) {
                zx_step_silent_frames(zx, 8);
                break;
            }
            if (idle_frames >= 60) {
                break;
            }
        } else if (idle_frames >= 120) {
            break;
        }
    }

    zx_clear_keys(zx);
    return true;
}

static bool zx_load_sna(zx_t *zx, const char *path) {
    FILE *f = fopen_utf8(path, "rb");
    if (!f) return false;

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 49179) { fclose(f); return false; }

    if (size >= 131103 && zx->model == MODEL_48K && zx->has_rom128) {
        zx_apply_model_roms(zx, MODEL_128K);
    }

    zx_reset_machine(zx);
    free(zx->tap_data);
    zx->tap_data = NULL;
    zx->tap_size = 0;
    zx->tap_pos = 0;

    uint8_t header[27];
    if (fread(header, 1, 27, f) != 27) { fclose(f); return false; }

    if (fread(zx->ram[5], 1, 16384, f) != 16384 ||
        fread(zx->ram[2], 1, 16384, f) != 16384 ||
        fread(zx->ram[0], 1, 16384, f) != 16384) {
        fclose(f);
        return false;
    }

    zx->cpu.i   = header[0];
    zx->cpu.hl_ = (uint16_t)(header[1] | (header[2] << 8));
    zx->cpu.de_ = (uint16_t)(header[3] | (header[4] << 8));
    zx->cpu.bc_ = (uint16_t)(header[5] | (header[6] << 8));
    zx->cpu.af_ = (uint16_t)(header[7] | (header[8] << 8));
    zx->cpu.hl  = (uint16_t)(header[9] | (header[10] << 8));
    zx->cpu.de  = (uint16_t)(header[11] | (header[12] << 8));
    zx->cpu.bc  = (uint16_t)(header[13] | (header[14] << 8));
    zx->cpu.iy  = (uint16_t)(header[15] | (header[16] << 8));
    zx->cpu.ix  = (uint16_t)(header[17] | (header[18] << 8));
    zx->cpu.iff1 = zx->cpu.iff2 = (header[19] & 0x04) != 0;
    zx->cpu.r   = header[20];
    zx->cpu.af  = (uint16_t)(header[21] | (header[22] << 8));
    zx->cpu.sp  = (uint16_t)(header[23] | (header[24] << 8));
    zx->cpu.im  = header[25] & 0x03;
    zx->border_color = header[26] & 0x07;

    if (size >= 131103 && zx->model == MODEL_128K) {
        uint8_t ext[4];
        if (fread(ext, 1, 4, f) != 4) { fclose(f); return false; }
        zx->cpu.pc = (uint16_t)(ext[0] | (ext[1] << 8));
        uint8_t port_7ffd = ext[2];

        uint8_t active_bank = port_7ffd & 0x07;
        if (active_bank != 0) {
            memcpy(zx->ram[active_bank], zx->ram[0], 16384);
        }

        for (int b = 0; b < 8; b++) {
            if (b == 2 || b == 5 || b == active_bank) continue;
            (void)fread(zx->ram[b], 1, 16384, f);
        }

        zx->paging_locked = false;
        zx_io_write(zx, 0x7FFD, port_7ffd);
    } else {
        zx->paging_locked = false;
        if (zx->model == MODEL_128K) {
            zx_io_write(zx, 0x7FFD, 0x30);
        } else {
            zx->paging_locked = true;
        }
        zx->cpu.pc = (uint16_t)(zx_mem_read(zx, zx->cpu.sp) |
                               (zx_mem_read(zx, (uint16_t)(zx->cpu.sp + 1)) << 8));
        zx->cpu.sp += 2;
    }

    fclose(f);
    return true;
}

static size_t z80_decompress_block(const uint8_t *src, size_t src_len,
                                   uint8_t *dst, size_t dst_cap, bool stop_at_end_marker) {
    size_t si = 0, di = 0;
    while (si < src_len && di < dst_cap) {
        if (stop_at_end_marker && si + 4 <= src_len &&
            src[si] == 0x00 && src[si + 1] == 0xED &&
            src[si + 2] == 0xED && src[si + 3] == 0x00) {
            break;
        }
        if (si + 4 <= src_len && src[si] == 0xED && src[si + 1] == 0xED) {
            uint8_t count = src[si + 2];
            uint8_t val   = src[si + 3];
            si += 4;
            for (uint8_t k = 0; k < count && di < dst_cap; k++) {
                dst[di++] = val;
            }
        } else {
            dst[di++] = src[si++];
        }
    }
    return di;
}

static bool zx_load_z80(zx_t *zx, const char *path) {
    FILE *f = fopen_utf8(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 30) { fclose(f); return false; }

    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    size_t len = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (len < 30) { free(buf); return false; }

    uint16_t pc = (uint16_t)(buf[6] | (buf[7] << 8));
    bool is_v23 = (pc == 0);
    bool is_128k_snap = false;

    if (is_v23) {
        if (len < 55) { free(buf); return false; }
        uint16_t ext_len = (uint16_t)(buf[30] | (buf[31] << 8));
        if (32u + ext_len > len) { free(buf); return false; }
        uint8_t hw = buf[34];
        if (ext_len == 23) {
            is_128k_snap = (hw >= 3);
        } else {
            is_128k_snap = (hw >= 4);
        }
        if (buf[37] & 0x80) is_128k_snap = false;
    }

    if (is_128k_snap && zx->has_rom128) {
        zx_apply_model_roms(zx, MODEL_128K);
    }

    zx_reset_machine(zx);
    free(zx->tap_data);
    zx->tap_data = NULL;
    zx->tap_size = 0;
    zx->tap_pos = 0;

    uint8_t fl1 = buf[12];
    if (fl1 == 255) fl1 = 1;

    zx->cpu.a    = buf[0];
    zx->cpu.f    = buf[1];
    zx->cpu.bc   = (uint16_t)(buf[2] | (buf[3] << 8));
    zx->cpu.hl   = (uint16_t)(buf[4] | (buf[5] << 8));
    zx->cpu.sp   = (uint16_t)(buf[8] | (buf[9] << 8));
    zx->cpu.i    = buf[10];
    zx->cpu.r    = (uint8_t)((buf[11] & 0x7F) | ((fl1 & 0x01) << 7));
    zx->border_color = (fl1 >> 1) & 0x07;
    zx->cpu.de   = (uint16_t)(buf[13] | (buf[14] << 8));
    zx->cpu.bc_  = (uint16_t)(buf[15] | (buf[16] << 8));
    zx->cpu.de_  = (uint16_t)(buf[17] | (buf[18] << 8));
    zx->cpu.hl_  = (uint16_t)(buf[19] | (buf[20] << 8));
    zx->cpu.a_   = buf[21];
    zx->cpu.f_   = buf[22];
    zx->cpu.iy   = (uint16_t)(buf[23] | (buf[24] << 8));
    zx->cpu.ix   = (uint16_t)(buf[25] | (buf[26] << 8));
    zx->cpu.iff1 = buf[27] != 0;
    zx->cpu.iff2 = buf[28] != 0;
    zx->cpu.im   = buf[29] & 0x03;

    if (!is_v23) {
        zx->cpu.pc = pc;
        zx->paging_locked = false;
        if (zx->model == MODEL_128K) zx_io_write(zx, 0x7FFD, 0x30);
        else zx->paging_locked = true;

        uint8_t raw48[49152];
        memset(raw48, 0, sizeof(raw48));
        if (fl1 & 0x20) {
            z80_decompress_block(buf + 30, len - 30, raw48, sizeof(raw48), true);
        } else {
            size_t copy_n = (len - 30 < sizeof(raw48)) ? (len - 30) : sizeof(raw48);
            memcpy(raw48, buf + 30, copy_n);
        }
        memcpy(zx->ram[5], raw48,         16384);
        memcpy(zx->ram[2], raw48 + 16384, 16384);
        memcpy(zx->ram[0], raw48 + 32768, 16384);
    } else {
        uint16_t ext_len = (uint16_t)(buf[30] | (buf[31] << 8));
        zx->cpu.pc = (uint16_t)(buf[32] | (buf[33] << 8));

        zx->paging_locked = false;
        if (is_128k_snap && zx->model == MODEL_128K) {
            zx_io_write(zx, 0x7FFD, buf[35]);
            for (int r = 0; r < 16; r++) {
                ay_write_reg(&zx->ay, (uint8_t)r, buf[39 + r]);
            }
            zx->ay.selected_reg = buf[38] & 0x0F;
        } else if (zx->model == MODEL_128K) {
            zx_io_write(zx, 0x7FFD, 0x30);
        } else {
            zx->paging_locked = true;
        }

        size_t pos = 32u + ext_len;
        while (pos + 3 <= len) {
            uint16_t blen = (uint16_t)(buf[pos] | (buf[pos + 1] << 8));
            uint8_t  page = buf[pos + 2];
            pos += 3;

            int bank = -1;
            if (is_128k_snap) {
                if (page >= 3 && page <= 10) bank = page - 3;
            } else {
                if (page == 8) bank = 5;
                else if (page == 4) bank = 2;
                else if (page == 5) bank = 0;
            }

            if (blen == 0xFFFF) {
                if (pos + 16384 > len) break;
                if (bank >= 0 && bank < 8) memcpy(zx->ram[bank], buf + pos, 16384);
                pos += 16384;
            } else {
                if (pos + blen > len) break;
                if (bank >= 0 && bank < 8) {
                    z80_decompress_block(buf + pos, blen, zx->ram[bank], 16384, false);
                }
                pos += blen;
            }
        }
    }

    free(buf);
    return true;
}

static bool zx_run_program(zx_t *zx, const char *path) {
    bool supported = false;
    entry_kind_t kind = classify_program_ext(path, &supported);
    if (!supported) {
        /* Fallback for extensionless snapshot files */
        return zx_load_sna(zx, path);
    }
    switch (kind) {
        case ENTRY_TAP: return zx_run_tap_immediately(zx, path);
        case ENTRY_SNA: return zx_load_sna(zx, path);
        case ENTRY_Z80: return zx_load_z80(zx, path);
        default:        return false;
    }
}

/* --- ULA Screen & OSD Menu Renderers --- */

static void zx_render_screen(zx_t *zx, uint32_t *pixels) {
    uint32_t border_rgb = zx_palette[zx->border_color];
    bool flash_invert = (zx->frame_counter & 16) != 0;
    const uint8_t *vram = zx->shadow_screen ? zx->ram[7] : zx->ram[5];

    for (int i = 0; i < TOTAL_W * TOTAL_H; i++) pixels[i] = border_rgb;

    for (int y = 0; y < SCREEN_H; y++) {
        uint16_t line_addr = (uint16_t)(((y & 0xC0) << 5) | ((y & 0x07) << 8) | ((y & 0x38) << 2));
        uint16_t attr_row_addr = (uint16_t)(0x1800 + ((y >> 3) * 32));
        uint32_t *dst = &pixels[(y + BORDER_PX) * TOTAL_W + BORDER_PX];

        for (int col = 0; col < 32; col++) {
            uint8_t byte = vram[line_addr + col];
            uint8_t attr = vram[attr_row_addr + col];

            uint8_t ink    = attr & 0x07;
            uint8_t paper  = (attr >> 3) & 0x07;
            uint8_t bright = (attr & 0x40) ? 8 : 0;
            bool flash     = (attr & 0x80) != 0;

            if (flash && flash_invert) {
                uint8_t tmp = ink; ink = paper; paper = tmp;
            }

            uint32_t ink_rgb   = zx_palette[ink + bright];
            uint32_t paper_rgb = zx_palette[paper + bright];

            for (int bit = 7; bit >= 0; bit--) {
                *dst++ = (byte & (1 << bit)) ? ink_rgb : paper_rgb;
            }
        }
    }
}

static const uint8_t *zx_get_rom_font(const zx_t *zx) {
    if (zx->has_rom128) return &zx->rom128[1][0x3D00];
    if (zx->has_rom48)  return &zx->rom48[0x3D00];
    return &zx->rom[0][0x3D00];
}

static void osd_fill_rect(uint32_t *px, int x, int y, int w, int h, uint32_t color) {
    int x0 = (x < 0) ? 0 : x;
    int y0 = (y < 0) ? 0 : y;
    int x1 = (x + w > OSD_W) ? OSD_W : (x + w);
    int y1 = (y + h > OSD_H) ? OSD_H : (y + h);
    for (int ry = y0; ry < y1; ry++) {
        uint32_t *row = &px[ry * OSD_W + x0];
        for (int rx = x0; rx < x1; rx++) {
            *row++ = color;
        }
    }
}

static void osd_draw_border(uint32_t *px, int x, int y, int w, int h, uint32_t color) {
    osd_fill_rect(px, x, y, w, 1, color);
    osd_fill_rect(px, x, y + h - 1, w, 1, color);
    osd_fill_rect(px, x, y, 1, h, color);
    osd_fill_rect(px, x + w - 1, y, 1, h, color);
}

/* Transliterate common UTF-8 Latin accents to clean ASCII for the 8x8 ROM font */
static char utf8_next_ascii(const char **p) {
    unsigned char c = (unsigned char)**p;
    if (c == 0) return 0;
    (*p)++;
    if (c < 0x80) {
        if (c < 0x20 || c > 0x7E || c == '^' || c == '`') return ' ';
        return (char)c;
    }
    if (c == 0xC3 && **p != 0) {
        unsigned char c2 = (unsigned char)*(*p)++;
        switch (c2) {
            case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: return 'A';
            case 0x87: return 'C';
            case 0x88: case 0x89: case 0x8A: case 0x8B: return 'E';
            case 0x8C: case 0x8D: case 0x8E: case 0x8F: return 'I';
            case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: return 'O';
            case 0x99: case 0x9A: case 0x9B: case 0x9C: return 'U';
            case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: return 'a';
            case 0xA7: return 'c';
            case 0xA8: case 0xA9: case 0xAA: case 0xAB: return 'e';
            case 0xAC: case 0xAD: case 0xAE: case 0xAF: return 'i';
            case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: return 'o';
            case 0xB9: case 0xBA: case 0xBB: case 0xBC: return 'u';
            default: return '?';
        }
    }
    while (((unsigned char)**p & 0xC0) == 0x80) (*p)++;
    return '?';
}

static void osd_draw_char(uint32_t *px, const uint8_t *font, int x, int y,
                          char ch, uint32_t fg, int scale) {
    if (ch < 0x20 || ch > 0x7E) ch = '?';
    const uint8_t *glyph = &font[(ch - 0x20) * 8];
    for (int gy = 0; gy < 8; gy++) {
        uint8_t bits = glyph[gy];
        for (int gx = 0; gx < 8; gx++) {
            if (bits & (0x80 >> gx)) {
                osd_fill_rect(px, x + gx * scale, y + gy * scale, scale, scale, fg);
            }
        }
    }
}

static void osd_draw_text(uint32_t *px, const uint8_t *font, int x, int y,
                          const char *text, uint32_t fg, int scale, int max_chars) {
    const char *p = text;
    int drawn = 0;
    while (*p && (max_chars <= 0 || drawn < max_chars)) {
        char ch = utf8_next_ascii(&p);
        if (!ch) break;
        osd_draw_char(px, font, x + drawn * 8 * scale, y, ch, fg, scale);
        drawn++;
    }
}

static void zx_render_menu_osd(const zx_t *zx, const program_menu_t *menu, uint32_t *px) {
    const uint8_t *font = zx_get_rom_font(zx);

    /* Outer card background & frame */
    osd_fill_rect(px, 0, 0, OSD_W, OSD_H, 0xFF15171C);
    osd_draw_border(px, 0, 0, OSD_W, OSD_H, 0xFF525868);
    osd_draw_border(px, 2, 2, OSD_W - 4, OSD_H - 4, 0xFF2B2F3A);

    /* Header bar */
    osd_fill_rect(px, 4, 4, OSD_W - 8, 42, 0xFF20242E);
    osd_fill_rect(px, 4, 45, OSD_W - 8, 2, 0xFF3E4454);

    /* ZX Spectrum 128K diagonal 4-color rainbow stripe in header */
    static const uint32_t stripe_cols[4] = { 0xFFE42323, 0xFFF2CA00, 0xFF00B844, 0xFF00B2E4 };
    for (int s = 0; s < 4; s++) {
        int bx = OSD_W - 108 + s * 16;
        for (int ry = 4; ry < 45; ry++) {
            int shift = (45 - ry) / 3;
            osd_fill_rect(px, bx + shift, ry, 10, 1, stripe_cols[s]);
        }
    }

    osd_draw_text(px, font, 18, 17, "SELECT PROGRAM TO RUN", 0xFFF4F6FA, 2, 26);

    /* Current directory bar */
    osd_fill_rect(px, 14, 54, OSD_W - 28, 22, 0xFF101216);
    osd_draw_border(px, 14, 54, OSD_W - 28, 22, 0xFF343846);
    osd_draw_text(px, font, 22, 61, "Folder:", 0xFF8CA0C0, 1, 8);

    const char *dir_view = menu->current_dir;
    size_t dlen = strlen(dir_view);
    if (dlen > 64) dir_view += (dlen - 64);
    osd_draw_text(px, font, 84, 61, dir_view, 0xFFD6DCE8, 1, 64);

    /* File list box */
    int list_x = 14, list_y = 84, list_w = OSD_W - 28, list_h = MENU_VISIBLE_ROWS * 17 + 10;
    osd_fill_rect(px, list_x, list_y, list_w, list_h, 0xFF0D0E12);
    osd_draw_border(px, list_x, list_y, list_w, list_h, 0xFF3A4050);

    for (int row = 0; row < MENU_VISIBLE_ROWS; row++) {
        int idx = menu->scroll + row;
        if (idx >= menu->count) break;

        const menu_entry_t *item = &menu->items[idx];
        int ry = list_y + 5 + row * 17;
        bool is_sel = (idx == menu->selected);

        if (is_sel) {
            osd_fill_rect(px, list_x + 3, ry - 2, list_w - 16, 16, 0xFF1E4E79);
            osd_draw_border(px, list_x + 3, ry - 2, list_w - 16, 16, 0xFF4BA3E3);
        }

        const char *tag = "[TAP]";
        uint32_t tag_col = 0xFF4DD0E1;
        uint32_t name_col = is_sel ? 0xFFFFFFFF : 0xFFDCE2EE;

        switch (item->kind) {
            case ENTRY_DIR:
                tag = "[DIR]";
                tag_col = 0xFFFFCA4B;
                name_col = is_sel ? 0xFFFFECA8 : 0xFFE8C872;
                break;
            case ENTRY_TAP:
                tag = "[TAP]";
                tag_col = 0xFF4DD0E1;
                break;
            case ENTRY_SNA:
                tag = "[SNA]";
                tag_col = 0xFF6AE38B;
                break;
            case ENTRY_Z80:
                tag = "[Z80]";
                tag_col = 0xFFFF8A65;
                break;
        }

        if (is_sel) {
            osd_draw_text(px, font, list_x + 10, ry + 2, ">", 0xFFFFFFFF, 1, 1);
        }
        osd_draw_text(px, font, list_x + 24, ry + 2, tag, tag_col, 1, 5);
        osd_draw_text(px, font, list_x + 74, ry + 2, item->name, name_col, 1, 64);
    }

    /* Scrollbar if needed */
    if (menu->count > MENU_VISIBLE_ROWS) {
        int sb_x = list_x + list_w - 9;
        int sb_y = list_y + 4;
        int sb_h = list_h - 8;
        osd_fill_rect(px, sb_x, sb_y, 5, sb_h, 0xFF1D2028);
        int thumb_h = (sb_h * MENU_VISIBLE_ROWS) / menu->count;
        if (thumb_h < 14) thumb_h = 14;
        int max_scroll = menu->count - MENU_VISIBLE_ROWS;
        int thumb_y = sb_y + ((sb_h - thumb_h) * menu->scroll) / max_scroll;
        osd_fill_rect(px, sb_x, thumb_y, 5, thumb_h, 0xFF6E7A94);
    }

    /* Helpful English notice when current folder has no .TAP / .SNA / .Z80 programs yet */
    if (menu->program_count == 0) {
        int msg_y = list_y + list_h - 46;
        osd_fill_rect(px, list_x + 12, msg_y, list_w - 32, 36, 0xFF1A1D26);
        osd_draw_border(px, list_x + 12, msg_y, list_w - 32, 36, 0xFF3E4558);
        osd_draw_text(px, font, list_x + 24, msg_y + 7,
                      "No .TAP, .SNA, or .Z80 programs found in this folder.",
                      0xFFFFCA64, 1, 68);
        osd_draw_text(px, font, list_x + 24, msg_y + 20,
                      "Place program files here or open [DIR] folders above to browse.",
                      0xFFB4BECE, 1, 68);
    }

    /* Status / Item Counter Line */
    int info_y = list_y + list_h + 8;
    if (menu->status_msg[0] != '\0') {
        osd_draw_text(px, font, 16, info_y, menu->status_msg, 0xFFFF6E6E, 1, 76);
    } else {
        char summary[96];
        snprintf(summary, sizeof(summary),
                 "Item %d of %d   (%d playable program%s in folder - runs immediately)",
                 (menu->count > 0) ? (menu->selected + 1) : 0,
                 menu->count,
                 menu->program_count,
                 (menu->program_count == 1) ? "" : "s");
        osd_draw_text(px, font, 16, info_y, summary, 0xFF9AA6BC, 1, 76);
    }

    /* Footer Controls Panel */
    int foot_y = OSD_H - 54;
    osd_fill_rect(px, 14, foot_y, OSD_W - 28, 42, 0xFF1F232D);
    osd_draw_border(px, 14, foot_y, OSD_W - 28, 42, 0xFF3A4152);
    osd_draw_text(px, font, 24, foot_y + 9,
                  "UP/DOWN: Select     ENTER: Run Program / Open Folder     BKSP: Parent",
                  0xFFE6ECF5, 1, 73);
    osd_draw_text(px, font, 24, foot_y + 24,
                  "PGUP/PGDN: Page     F8: 128K Keyboard Reference          F5/ESC: Close",
                  0xFFB0BACB, 1, 73);
}

static void zx_render_keyb_fallback_osd(const zx_t *zx, uint32_t *px) {
    const uint8_t *font = zx_get_rom_font(zx);
    osd_fill_rect(px, 0, 0, OSD_W, OSD_H, 0xFF15171C);
    osd_draw_border(px, 0, 0, OSD_W, OSD_H, 0xFF525868);
    osd_draw_text(px, font, 24, 24, "ZX SPECTRUM 128K KEYBOARD REFERENCE", 0xFFFFFFFF, 2, 35);
    osd_draw_text(px, font, 24, 90,  "CAPS SHIFT     : Left Shift or Right Shift", 0xFFFFCA4B, 1, 70);
    osd_draw_text(px, font, 24, 120, "SYMBOL SHIFT   : Left Ctrl or Right Ctrl", 0xFFFF6E6E, 1, 70);
    osd_draw_text(px, font, 24, 150, "EXTENDED SHIFT : Shift + Ctrl (or Tab)", 0xFF6AE38B, 1, 70);
    osd_draw_text(px, font, 24, 430, "Press F8 or ESC to close", 0xFFB8C0D0, 1, 70);
}

static SDL_Rect zx_scale_tv_rect(int x, int y, int w, int h,
                                 float scale, int offset_x, int offset_y) {
    SDL_Rect rect = {
        offset_x + (int)(x * scale),
        offset_y + (int)(y * scale),
        (int)(w * scale),
        (int)(h * scale)
    };
    return rect;
}

static void zx_render_tv(SDL_Renderer *ren, SDL_Texture *tex,
                         SDL_Texture *osd_tex, SDL_Texture *kb_tex,
                         int kb_w, int kb_h, ui_mode_t ui_mode,
                         int output_w, int output_h) {
    float scale_x = output_w / (float)TV_W;
    float scale_y = output_h / (float)TV_H;
    float scale = (scale_x < scale_y) ? scale_x : scale_y;
    int tv_w = (int)(TV_W * scale);
    int tv_h = (int)(TV_H * scale);
    int offset_x = (output_w - tv_w) / 2;
    int offset_y = (output_h - tv_h) / 2;

    SDL_Rect tv_body = zx_scale_tv_rect(24, 20, TV_W - 48, TV_H - 40,
                                        scale, offset_x, offset_y);
    SDL_Rect tv_bezel = zx_scale_tv_rect(85, 42, TV_W - 170, TV_H - 84,
                                         scale, offset_x, offset_y);
    SDL_Rect screen_rim = zx_scale_tv_rect(TV_SCREEN_X - 12,
        TV_SCREEN_Y - 12, TV_SCREEN_W + 24, TV_SCREEN_H + 24,
        scale, offset_x, offset_y);
    SDL_Rect screen = zx_scale_tv_rect(TV_SCREEN_X, TV_SCREEN_Y,
        TV_SCREEN_W, TV_SCREEN_H, scale, offset_x, offset_y);
    int scanline_spacing = (int)(TV_SCREEN_SCALE * scale + 0.5f);
    if (scanline_spacing < 1) scanline_spacing = 1;

    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(ren, 17, 17, 16, 255);
    SDL_RenderClear(ren);

    SDL_SetRenderDrawColor(ren, 47, 46, 43, 255);
    SDL_RenderFillRect(ren, &tv_body);
    SDL_SetRenderDrawColor(ren, 91, 88, 80, 255);
    SDL_RenderFillRect(ren, &tv_bezel);
    SDL_SetRenderDrawColor(ren, 12, 12, 11, 255);
    SDL_RenderFillRect(ren, &screen_rim);
    SDL_RenderCopy(ren, tex, NULL, &screen);

    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 24);
    for (int y = screen.y; y < screen.y + screen.h; y += scanline_spacing) {
        SDL_RenderDrawLine(ren, screen.x, y, screen.x + screen.w - 1, y);
    }

    if (ui_mode == UI_MENU_F5) {
        SDL_Rect full = { 0, 0, output_w, output_h };
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 170);
        SDL_RenderFillRect(ren, &full);

        SDL_Rect menu_dst = zx_scale_tv_rect(
            (TV_W - 920) / 2, (TV_H - 690) / 2, 920, 690,
            scale, offset_x, offset_y);
        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
        SDL_RenderCopy(ren, osd_tex, NULL, &menu_dst);
    } else if (ui_mode == UI_KEYB_F8) {
        SDL_Rect full = { 0, 0, output_w, output_h };
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 215);
        SDL_RenderFillRect(ren, &full);

        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
        if (kb_tex && kb_w > 0 && kb_h > 0) {
            float max_w = output_w * 0.92f;
            float max_h = output_h * 0.90f;
            float sx = max_w / (float)kb_w;
            float sy = max_h / (float)kb_h;
            float kscale = (sx < sy) ? sx : sy;
            int dw = (int)(kb_w * kscale);
            int dh = (int)(kb_h * kscale);
            SDL_Rect kb_dst = { (output_w - dw) / 2, (output_h - dh) / 2, dw, dh };
            SDL_Rect frame = { kb_dst.x - 3, kb_dst.y - 3, kb_dst.w + 6, kb_dst.h + 6 };
            SDL_SetRenderDrawColor(ren, 74, 78, 90, 255);
            SDL_RenderFillRect(ren, &frame);
            SDL_RenderCopy(ren, kb_tex, NULL, &kb_dst);
        } else {
            SDL_Rect menu_dst = zx_scale_tv_rect(
                (TV_W - 920) / 2, (TV_H - 690) / 2, 920, 690,
                scale, offset_x, offset_y);
            SDL_RenderCopy(ren, osd_tex, NULL, &menu_dst);
        }
    }

    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_RenderPresent(ren);
}

static bool load_rom_file(const char *base_dir, const char *rel_path, uint8_t *dst, size_t size) {
    FILE *f = fopen_utf8(rel_path, "rb");
    if (!f && base_dir && base_dir[0] != '\0') {
        char full[MAX_PATH_BYTES];
        snprintf(full, sizeof(full), "%s%s", base_dir, rel_path);
        f = fopen_utf8(full, "rb");
    }
    if (!f) return false;
    size_t n = fread(dst, 1, size, f);
    fclose(f);
    return n == size;
}

static SDL_Texture *load_keyboard_texture(SDL_Renderer *ren, const char *base_dir,
                                          int *out_w, int *out_h) {
    *out_w = 0;
    *out_h = 0;
    const char *candidates[2] = { "assets/keyboard_128k.bmp", "keyboard_128k.bmp" };
    SDL_Surface *surf = NULL;

    for (int i = 0; i < 2 && !surf; i++) {
        surf = SDL_LoadBMP(candidates[i]);
        if (!surf && base_dir && base_dir[0] != '\0') {
            char full[MAX_PATH_BYTES];
            snprintf(full, sizeof(full), "%s%s", base_dir, candidates[i]);
            surf = SDL_LoadBMP(full);
        }
    }
    if (!surf) return NULL;

    /* Use linear filtering so small keycap labels stay crisp at any display size */
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, surf);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    SDL_FreeSurface(surf);

    if (tex) {
        SDL_QueryTexture(tex, NULL, NULL, out_w, out_h);
    }
    return tex;
}

static void menu_adjust_scroll(program_menu_t *menu) {
    if (menu->count <= 0) {
        menu->selected = 0;
        menu->scroll = 0;
        return;
    }
    if (menu->selected < 0) menu->selected = 0;
    if (menu->selected >= menu->count) menu->selected = menu->count - 1;
    if (menu->selected < menu->scroll) menu->scroll = menu->selected;
    if (menu->selected >= menu->scroll + MENU_VISIBLE_ROWS) {
        menu->scroll = menu->selected - MENU_VISIBLE_ROWS + 1;
    }
}

int main(int argc, char **argv) {
#ifdef ZX_WIN32_CUSTOM_MAIN
    SDL_SetMainReady();
#endif

    static zx_t zx;
    static program_menu_t menu;
    memset(&zx, 0, sizeof(zx));
    memset(&menu, 0, sizeof(menu));
    zx_clear_keys(&zx);

    zx_model_t requested_model = MODEL_128K;
    const char *media_file = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-48k") == 0) requested_model = MODEL_48K;
        else if (strcmp(argv[i], "-128k") == 0) requested_model = MODEL_128K;
        else media_file = argv[i];
    }

    char *sdl_base = SDL_GetBasePath();
    const char *base_dir = sdl_base ? sdl_base : "";

    /* Load 128K ROMs */
    uint8_t rom128_combined[32768];
    if (load_rom_file(base_dir, "roms/128.rom", rom128_combined, sizeof(rom128_combined)) ||
        load_rom_file(base_dir, "128.rom", rom128_combined, sizeof(rom128_combined))) {
        memcpy(zx.rom128[0], rom128_combined, 16384);
        memcpy(zx.rom128[1], rom128_combined + 16384, 16384);
        zx.has_rom128 = true;
    } else if ((load_rom_file(base_dir, "roms/128-0.rom", zx.rom128[0], 16384) ||
                load_rom_file(base_dir, "128-0.rom", zx.rom128[0], 16384)) &&
               (load_rom_file(base_dir, "roms/128-1.rom", zx.rom128[1], 16384) ||
                load_rom_file(base_dir, "128-1.rom", zx.rom128[1], 16384))) {
        zx.has_rom128 = true;
    }

    /* Load 48K ROM */
    if (load_rom_file(base_dir, "roms/48.rom", zx.rom48, 16384) ||
        load_rom_file(base_dir, "48.rom", zx.rom48, 16384)) {
        zx.has_rom48 = true;
    }

    if (requested_model == MODEL_128K && !zx.has_rom128) {
        fprintf(stderr, "Error: Could not load the 128K ROMs.\n");
        fprintf(stderr, "Expected roms/128.rom (32,768 bytes), or both\n");
        fprintf(stderr, "roms/128-0.rom and roms/128-1.rom (16,384 bytes each).\n");
        if (sdl_base) SDL_free(sdl_base);
        return 1;
    }
    if (requested_model == MODEL_48K && !zx.has_rom48) {
        fprintf(stderr, "Error: Could not open 'roms/48.rom' (16,384 bytes).\n");
        fprintf(stderr, "Place official Amstrad/Sinclair ROM dumps in the 'roms/' folder.\n");
        if (sdl_base) SDL_free(sdl_base);
        return 1;
    }

    zx_apply_model_roms(&zx, requested_model);

    z80_init(&zx.cpu);
    zx.cpu.userdata  = &zx;
    zx.cpu.mem_read  = zx_mem_read;
    zx.cpu.mem_write = zx_mem_write;
    zx.cpu.io_read   = zx_io_read;
    zx.cpu.io_write  = zx_io_write;
    zx_reset_machine(&zx);

    /* Initialize initial directory for F5 Program Selector */
    if (!get_cwd_utf8(menu.current_dir, sizeof(menu.current_dir))) {
        snprintf(menu.current_dir, sizeof(menu.current_dir), ".");
    }
    menu_scan_directory(&menu, menu.current_dir);
    if (menu.program_count == 0) {
        const char *subdirs[3] = { "programs", "games", "tapes" };
        for (int i = 0; i < 3; i++) {
            char candidate[MAX_PATH_BYTES];
            if (resolve_dir_utf8(menu.current_dir, subdirs[i], candidate, sizeof(candidate))) {
                menu_scan_directory(&menu, candidate);
                if (menu.program_count > 0) break;
                menu_scan_directory(&menu, ".");
            }
        }
    }

    if (media_file) {
        if (zx_run_program(&zx, media_file)) {
            printf("Running program: %s\n", media_file);
        }
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
        fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
        if (sdl_base) SDL_free(sdl_base);
        free(zx.tap_data);
        return 1;
    }

    const char *title = (zx.model == MODEL_128K) ? "ZX Spectrum 128K" : "ZX Spectrum 48K";
    SDL_Window *win = SDL_CreateWindow(title,
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        TV_W, TV_H, SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (!win) {
        fprintf(stderr, "Could not create SDL window: %s\n", SDL_GetError());
        SDL_Quit();
        if (sdl_base) SDL_free(sdl_base);
        free(zx.tap_data);
        return 1;
    }

    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) {
        fprintf(stderr, "Could not create SDL renderer: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        if (sdl_base) SDL_free(sdl_base);
        free(zx.tap_data);
        return 1;
    }

    int output_w = TV_W, output_h = TV_H;
    if (SDL_GetRendererOutputSize(ren, &output_w, &output_h) != 0) {
        fprintf(stderr, "Could not get SDL renderer size: %s\n", SDL_GetError());
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        if (sdl_base) SDL_free(sdl_base);
        free(zx.tap_data);
        return 1;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
        SDL_TEXTUREACCESS_STREAMING, TOTAL_W, TOTAL_H);
    SDL_Texture *osd_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
        SDL_TEXTUREACCESS_STREAMING, OSD_W, OSD_H);

    int kb_w = 0, kb_h = 0;
    SDL_Texture *kb_tex = load_keyboard_texture(ren, base_dir, &kb_w, &kb_h);
    if (sdl_base) {
        SDL_free(sdl_base);
        sdl_base = NULL;
    }

    if (!tex || !osd_tex) {
        fprintf(stderr, "Could not create SDL textures: %s\n", SDL_GetError());
        if (kb_tex) SDL_DestroyTexture(kb_tex);
        if (osd_tex) SDL_DestroyTexture(osd_tex);
        if (tex) SDL_DestroyTexture(tex);
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        free(zx.tap_data);
        return 1;
    }

    SDL_AudioSpec want = {0};
    want.freq = SAMPLE_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 512;

    SDL_AudioDeviceID audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    if (audio_dev == 0) {
        fprintf(stderr, "Could not open SDL audio device: %s\n", SDL_GetError());
        if (kb_tex) SDL_DestroyTexture(kb_tex);
        SDL_DestroyTexture(osd_tex);
        SDL_DestroyTexture(tex);
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        free(zx.tap_data);
        return 1;
    }
    SDL_PauseAudioDevice(audio_dev, 0);

    static uint32_t pixels[TOTAL_W * TOTAL_H];
    static uint32_t osd_pixels[OSD_W * OSD_H];
    ui_mode_t ui_mode = UI_NONE;
    bool osd_dirty = true;
    bool running = true;
    uint64_t performance_frequency = SDL_GetPerformanceFrequency();
    uint64_t frame_duration = performance_frequency / 50;

    while (running) {
        uint64_t frame_start = SDL_GetPerformanceCounter();
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                running = false;
            } else if (ev.type == SDL_KEYDOWN) {
                SDL_Keycode sym = ev.key.keysym.sym;

                /* Global function keys */
                if (sym == SDLK_F12 && ev.key.repeat == 0) {
                    running = false;
                    continue;
                }
                if (sym == SDLK_F11 && ev.key.repeat == 0) {
                    ui_mode = UI_NONE;
                    zx_reset_machine(&zx);
                    if (zx.tap_data) zx.tap_pos = 0;
                    SDL_ClearQueuedAudio(audio_dev);
                    continue;
                }
                if (sym == SDLK_F5 && ev.key.repeat == 0) {
                    zx_clear_keys(&zx);
                    SDL_ClearQueuedAudio(audio_dev);
                    if (ui_mode == UI_MENU_F5) {
                        ui_mode = UI_NONE;
                    } else {
                        int prev_sel = menu.selected;
                        menu_scan_directory(&menu, menu.current_dir);
                        if (prev_sel >= 0 && prev_sel < menu.count) {
                            menu.selected = prev_sel;
                            menu_adjust_scroll(&menu);
                        }
                        ui_mode = UI_MENU_F5;
                        osd_dirty = true;
                    }
                    continue;
                }
                if (sym == SDLK_F8 && ev.key.repeat == 0) {
                    zx_clear_keys(&zx);
                    SDL_ClearQueuedAudio(audio_dev);
                    if (ui_mode == UI_KEYB_F8) {
                        ui_mode = UI_NONE;
                    } else {
                        ui_mode = UI_KEYB_F8;
                        osd_dirty = true;
                    }
                    continue;
                }

                /* Modal Overlay Controls */
                if (ui_mode == UI_MENU_F5) {
                    menu.status_msg[0] = '\0';
                    if (sym == SDLK_ESCAPE) {
                        ui_mode = UI_NONE;
                        zx_clear_keys(&zx);
                    } else if (sym == SDLK_UP) {
                        if (menu.count > 0) {
                            menu.selected = (menu.selected > 0) ? (menu.selected - 1) : (menu.count - 1);
                            menu_adjust_scroll(&menu);
                            osd_dirty = true;
                        }
                    } else if (sym == SDLK_DOWN) {
                        if (menu.count > 0) {
                            menu.selected = (menu.selected + 1 < menu.count) ? (menu.selected + 1) : 0;
                            menu_adjust_scroll(&menu);
                            osd_dirty = true;
                        }
                    } else if (sym == SDLK_PAGEUP || sym == SDLK_LEFT) {
                        menu.selected -= MENU_VISIBLE_ROWS;
                        menu_adjust_scroll(&menu);
                        osd_dirty = true;
                    } else if (sym == SDLK_PAGEDOWN || sym == SDLK_RIGHT) {
                        menu.selected += MENU_VISIBLE_ROWS;
                        menu_adjust_scroll(&menu);
                        osd_dirty = true;
                    } else if (sym == SDLK_HOME) {
                        menu.selected = 0;
                        menu_adjust_scroll(&menu);
                        osd_dirty = true;
                    } else if (sym == SDLK_END) {
                        menu.selected = menu.count - 1;
                        menu_adjust_scroll(&menu);
                        osd_dirty = true;
                    } else if (sym == SDLK_BACKSPACE) {
                        char parent[MAX_PATH_BYTES];
                        if (resolve_dir_utf8(menu.current_dir, "..", parent, sizeof(parent)) &&
                            str_icmp(parent, menu.current_dir) != 0) {
                            menu_scan_directory(&menu, parent);
                            osd_dirty = true;
                        }
                    } else if ((sym == SDLK_RETURN || sym == SDLK_KP_ENTER) && ev.key.repeat == 0) {
                        if (menu.selected >= 0 && menu.selected < menu.count) {
                            menu_entry_t chosen = menu.items[menu.selected];
                            if (chosen.kind == ENTRY_DIR) {
                                menu_scan_directory(&menu, chosen.full_path);
                                osd_dirty = true;
                            } else {
                                if (zx_run_program(&zx, chosen.full_path)) {
                                    ui_mode = UI_NONE;
                                    zx_clear_keys(&zx);
                                    SDL_ClearQueuedAudio(audio_dev);
                                } else {
                                    snprintf(menu.status_msg, sizeof(menu.status_msg),
                                             "Error: Could not load '%s'", chosen.name);
                                    osd_dirty = true;
                                }
                            }
                        }
                    }
                    continue;
                }

                if (ui_mode == UI_KEYB_F8) {
                    if (sym == SDLK_ESCAPE) {
                        ui_mode = UI_NONE;
                        zx_clear_keys(&zx);
                    }
                    continue;
                }

                zx_update_key(&zx, sym, true);
            } else if (ev.type == SDL_KEYUP) {
                if (ui_mode == UI_NONE) {
                    zx_update_key(&zx, ev.key.keysym.sym, false);
                }
            }
        }
        if (!running) break;

        if (ui_mode == UI_NONE) {
            z80_set_int(&zx.cpu, true, 0xFF);

            uint32_t frame_cycles = 0;
            uint32_t next_sample_cycle = zx.tstates_per_frame / SAMPLES_PER_FRAME;
            zx.audio_pos = 0;
            int16_t ay_sample = 0;

            while (frame_cycles < zx.tstates_per_frame) {
                bool basic_rom_active = (zx.model == MODEL_48K) || (zx.rom_bank == 1);
                if (basic_rom_active && zx.tap_data != NULL && zx.tap_pos < zx.tap_size) {
                    if (zx.cpu.pc == 0x0556) {
                        zx_trap_tape_load(&zx, false);
                    } else if (zx.cpu.pc == 0x0562) {
                        zx_trap_tape_load(&zx, true);
                    }
                }

                uint32_t step = z80_step(&zx.cpu);
                frame_cycles += step;
                if (zx.model == MODEL_128K) {
                    ay_sample = ay_step(&zx.ay, step);
                }

                if (frame_cycles >= 32 && zx.cpu.int_line) {
                    z80_set_int(&zx.cpu, false, 0xFF);
                }

                while (frame_cycles >= next_sample_cycle && zx.audio_pos < SAMPLES_PER_FRAME) {
                    int32_t beeper = zx.speaker_level ? 4000 : 0;
                    int32_t mixed = beeper + ay_sample;
                    if (mixed > 32767) mixed = 32767;
                    if (mixed < -32768) mixed = -32768;
                    zx.audio_buf[zx.audio_pos++] = (int16_t)mixed;
                    next_sample_cycle += (zx.tstates_per_frame / SAMPLES_PER_FRAME);
                }
            }

            if (SDL_GetQueuedAudioSize(audio_dev) > sizeof(zx.audio_buf) * 2) {
                SDL_ClearQueuedAudio(audio_dev);
            }
            if (SDL_QueueAudio(audio_dev, zx.audio_buf,
                               zx.audio_pos * (uint32_t)sizeof(int16_t)) != 0) {
                fprintf(stderr, "Could not queue SDL audio: %s\n", SDL_GetError());
                running = false;
            }
            zx.frame_counter++;
        } else if (osd_dirty) {
            if (ui_mode == UI_MENU_F5) {
                zx_render_menu_osd(&zx, &menu, osd_pixels);
                SDL_UpdateTexture(osd_tex, NULL, osd_pixels, OSD_W * (int)sizeof(uint32_t));
            } else if (ui_mode == UI_KEYB_F8 && !kb_tex) {
                zx_render_keyb_fallback_osd(&zx, osd_pixels);
                SDL_UpdateTexture(osd_tex, NULL, osd_pixels, OSD_W * (int)sizeof(uint32_t));
            }
            osd_dirty = false;
        }

        zx_render_screen(&zx, pixels);
        SDL_UpdateTexture(tex, NULL, pixels, TOTAL_W * (int)sizeof(uint32_t));
        SDL_GetRendererOutputSize(ren, &output_w, &output_h);
        zx_render_tv(ren, tex, osd_tex, kb_tex, kb_w, kb_h, ui_mode, output_w, output_h);

        uint64_t frame_elapsed = SDL_GetPerformanceCounter() - frame_start;
        if (frame_elapsed < frame_duration) {
            uint32_t delay_ms = (uint32_t)((frame_duration - frame_elapsed) * 1000 /
                                           performance_frequency);
            if (delay_ms > 0) SDL_Delay(delay_ms);
        }
    }

    free(zx.tap_data);
    SDL_CloseAudioDevice(audio_dev);
    if (kb_tex) SDL_DestroyTexture(kb_tex);
    SDL_DestroyTexture(osd_tex);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
