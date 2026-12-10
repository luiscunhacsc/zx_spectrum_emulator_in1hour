#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>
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

typedef enum {
    MODEL_48K  = 0,
    MODEL_128K = 1
} zx_model_t;

typedef struct {
    z80_t      cpu;
    ay8912_t   ay;
    zx_model_t model;
    uint32_t   tstates_per_frame;

    /* Memory: 2 x 16KB ROMs + 8 x 16KB RAM Banks */
    uint8_t    rom[2][16384];
    uint8_t    ram[8][16384];

    /* 0x7FFD Paging State */
    uint8_t    ram_bank;
    bool       shadow_screen;
    uint8_t    rom_bank;
    bool       paging_locked;

    /* ULA State */
    uint8_t    border_color;
    uint8_t    speaker_level;
    uint8_t    key_rows[8];
    uint32_t   frame_counter;

    /* Audio Buffer */
    int16_t    audio_buf[SAMPLES_PER_FRAME];
    uint32_t   audio_pos;

    /* .TAP Tape State */
    uint8_t   *tap_data;
    size_t     tap_size;
    size_t     tap_pos;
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

/* --- ULA Screen Renderer --- */

static void zx_render_screen(zx_t *zx, uint32_t *pixels) {
    uint32_t border_rgb = zx_palette[zx->border_color];
    bool flash_invert = (zx->frame_counter & 16) != 0;
    const uint8_t *vram = zx->shadow_screen ? zx->ram[7] : zx->ram[5];

    for (int i = 0; i < TOTAL_W * TOTAL_H; i++) pixels[i] = border_rgb;

    for (int y = 0; y < SCREEN_H; y++) {
        uint16_t line_addr = ((y & 0xC0) << 5) | ((y & 0x07) << 8) | ((y & 0x38) << 2);
        uint16_t attr_row_addr = 0x1800 + ((y >> 3) * 32);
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
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_RenderPresent(ren);
}

/* --- Keyboard Matrix --- */

static void zx_update_key(zx_t *zx, SDL_Keycode key, bool pressed) {
    int row = -1, bit = -1;

    switch (key) {
        case SDLK_LSHIFT: case SDLK_RSHIFT: row = 0; bit = 0; break;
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

        case SDLK_RETURN: row = 6; bit = 0; break;
        case SDLK_l: row = 6; bit = 1; break;
        case SDLK_k: row = 6; bit = 2; break;
        case SDLK_j: row = 6; bit = 3; break;
        case SDLK_h: row = 6; bit = 4; break;

        case SDLK_SPACE: row = 7; bit = 0; break;
        case SDLK_LCTRL: case SDLK_RCTRL: row = 7; bit = 1; break;
        case SDLK_m: row = 7; bit = 2; break;
        case SDLK_n: row = 7; bit = 3; break;
        case SDLK_b: row = 7; bit = 4; break;

        /* Convenience Shortcuts: Backspace & Arrow Keys */
        case SDLK_BACKSPACE:
            if (pressed) { zx->key_rows[0] &= ~1; zx->key_rows[4] &= ~1; }
            else         { zx->key_rows[0] |=  1; zx->key_rows[4] |=  1; }
            return;
        case SDLK_LEFT:
            if (pressed) { zx->key_rows[0] &= ~1; zx->key_rows[3] &= ~(1 << 4); }
            else         { zx->key_rows[0] |=  1; zx->key_rows[3] |=  (1 << 4); }
            return;
        case SDLK_DOWN:
            if (pressed) { zx->key_rows[0] &= ~1; zx->key_rows[4] &= ~(1 << 4); }
            else         { zx->key_rows[0] |=  1; zx->key_rows[4] |=  (1 << 4); }
            return;
        case SDLK_UP:
            if (pressed) { zx->key_rows[0] &= ~1; zx->key_rows[4] &= ~(1 << 3); }
            else         { zx->key_rows[0] |=  1; zx->key_rows[4] |=  (1 << 3); }
            return;
        case SDLK_RIGHT:
            if (pressed) { zx->key_rows[0] &= ~1; zx->key_rows[4] &= ~(1 << 2); }
            else         { zx->key_rows[0] |=  1; zx->key_rows[4] |=  (1 << 2); }
            return;

        default: return;
    }

    if (pressed) zx->key_rows[row] &= ~(1 << bit);
    else         zx->key_rows[row] |=  (1 << bit);
}

/* --- ROM Trap at 0x0556 (LD-BYTES) --- */

static void zx_trap_tape_load(zx_t *zx) {
    z80_t *c = &zx->cpu;

    #define ROM_RET() do { \
        uint16_t lo = zx_mem_read(zx, c->sp); \
        uint16_t hi = zx_mem_read(zx, c->sp + 1); \
        c->sp += 2; \
        c->pc = (hi << 8) | lo; \
    } while (0)

    while (zx->tap_pos + 2 <= zx->tap_size) {
        uint16_t block_len = zx->tap_data[zx->tap_pos] | (zx->tap_data[zx->tap_pos + 1] << 8);
        zx->tap_pos += 2;

        if (block_len < 2 || zx->tap_pos + block_len > zx->tap_size) {
            zx->tap_pos = zx->tap_size;
            c->f &= ~Z80_FLAG_C;
            ROM_RET();
            return;
        }

        uint8_t flag = zx->tap_data[zx->tap_pos];
        uint8_t *payload = &zx->tap_data[zx->tap_pos + 1];
        uint16_t payload_len = block_len - 2;
        zx->tap_pos += block_len;

        if (flag != c->a_) continue;

        bool is_load = (c->f_ & Z80_FLAG_C) != 0;
        uint8_t checksum = flag;
        uint16_t bytes_to_copy = (c->de < payload_len) ? c->de : payload_len;

        for (uint16_t i = 0; i < bytes_to_copy; i++) {
            uint8_t byte = payload[i];
            checksum ^= byte;
            if (is_load) {
                zx_mem_write(zx, c->ix, byte);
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
        ROM_RET();
        return;
    }

    c->f &= ~Z80_FLAG_C;
    ROM_RET();
    #undef ROM_RET
}

/* --- File Loaders (.TAP & .SNA) --- */

static bool zx_load_tap(zx_t *zx, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return false; }
    free(zx->tap_data);
    zx->tap_data = (uint8_t *)malloc((size_t)sz);
    if (!zx->tap_data) { fclose(f); return false; }
    zx->tap_size = fread(zx->tap_data, 1, (size_t)sz, f);
    zx->tap_pos = 0;
    fclose(f);
    return true;
}

static bool zx_load_sna(zx_t *zx, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    uint8_t header[27];
    if (fread(header, 1, 27, f) != 27) { fclose(f); return false; }

    fread(zx->ram[5], 1, 16384, f);
    fread(zx->ram[2], 1, 16384, f);
    fread(zx->ram[0], 1, 16384, f);

    zx->cpu.i   = header[0];
    zx->cpu.hl_ = header[1] | (header[2] << 8);
    zx->cpu.de_ = header[3] | (header[4] << 8);
    zx->cpu.bc_ = header[5] | (header[6] << 8);
    zx->cpu.af_ = header[7] | (header[8] << 8);
    zx->cpu.hl  = header[9] | (header[10] << 8);
    zx->cpu.de  = header[11] | (header[12] << 8);
    zx->cpu.bc  = header[13] | (header[14] << 8);
    zx->cpu.iy  = header[15] | (header[16] << 8);
    zx->cpu.ix  = header[17] | (header[18] << 8);
    zx->cpu.iff1 = zx->cpu.iff2 = (header[19] & 0x04) != 0;
    zx->cpu.r   = header[20];
    zx->cpu.af  = header[21] | (header[22] << 8);
    zx->cpu.sp  = header[23] | (header[24] << 8);
    zx->cpu.im  = header[25] & 0x03;
    zx->border_color = header[26] & 0x07;

    if (size >= 131103 && zx->model == MODEL_128K) {
        uint8_t ext[4];
        fread(ext, 1, 4, f);
        zx->cpu.pc = ext[0] | (ext[1] << 8);
        uint8_t port_7ffd = ext[2];

        uint8_t active_bank = port_7ffd & 0x07;
        if (active_bank != 0) {
            memcpy(zx->ram[active_bank], zx->ram[0], 16384);
        }

        for (int b = 0; b < 8; b++) {
            if (b == 2 || b == 5 || b == active_bank) continue;
            fread(zx->ram[b], 1, 16384, f);
        }

        zx->paging_locked = false;
        zx_io_write(zx, 0x7FFD, port_7ffd);
    } else {
        if (zx->model == MODEL_128K) {
            zx_io_write(zx, 0x7FFD, 0x30);
        }
        zx->cpu.pc = zx_mem_read(zx, zx->cpu.sp) | (zx_mem_read(zx, zx->cpu.sp + 1) << 8);
        zx->cpu.sp += 2;
    }

    fclose(f);
    return true;
}

static void zx_reset_machine(zx_t *zx) {
    z80_reset(&zx->cpu);
    ay_init(&zx->ay);
    zx->border_color = 0;
    zx->speaker_level = 0;
    zx->ram_bank = 0;
    zx->shadow_screen = false;
    zx->rom_bank = 0;
    zx->paging_locked = (zx->model == MODEL_48K);
}

static bool load_rom_file(const char *path, uint8_t *dst, size_t size) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(dst, 1, size, f);
    fclose(f);
    return n == size;
}

int main(int argc, char **argv) {
    zx_t zx = {0};
    memset(zx.key_rows, 0xFF, sizeof(zx.key_rows));
    zx.model = MODEL_128K; /* Default to 128K; pass -48k to boot in 48K mode */

    const char *media_file = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-48k") == 0) zx.model = MODEL_48K;
        else if (strcmp(argv[i], "-128k") == 0) zx.model = MODEL_128K;
        else media_file = argv[i];
    }

    if (zx.model == MODEL_128K) {
        uint8_t rom128[32768];
        bool combined_rom_loaded =
            load_rom_file("roms/128.rom", rom128, sizeof(rom128)) ||
            load_rom_file("128.rom", rom128, sizeof(rom128));

        if (combined_rom_loaded) {
            memcpy(zx.rom[0], rom128, 16384);
            memcpy(zx.rom[1], rom128 + 16384, 16384);
        } else {
            bool rom0_loaded =
                load_rom_file("roms/128-0.rom", zx.rom[0], 16384) ||
                load_rom_file("128-0.rom", zx.rom[0], 16384);
            bool rom1_loaded =
                load_rom_file("roms/128-1.rom", zx.rom[1], 16384) ||
                load_rom_file("128-1.rom", zx.rom[1], 16384);

            if (!rom0_loaded || !rom1_loaded) {
                fprintf(stderr, "Error: Could not load the 128K ROMs.\n");
                fprintf(stderr, "Expected roms/128.rom (32,768 bytes), or both\n");
                fprintf(stderr, "roms/128-0.rom and roms/128-1.rom (16,384 bytes each).\n");
                return 1;
            }
        }
        zx.tstates_per_frame = 70908;
    } else {
        if (!load_rom_file("roms/48.rom", zx.rom[0], 16384) &&
            !load_rom_file("48.rom", zx.rom[0], 16384)) {
            fprintf(stderr, "Error: Could not open 'roms/48.rom' (16,384 bytes).\n");
            fprintf(stderr, "Place official Amstrad/Sinclair ROM dumps in the 'roms/' folder.\n");
            return 1;
        }
        zx.tstates_per_frame = 69888;
    }

    z80_init(&zx.cpu);
    zx.cpu.userdata  = &zx;
    zx.cpu.mem_read  = zx_mem_read;
    zx.cpu.mem_write = zx_mem_write;
    zx.cpu.io_read   = zx_io_read;
    zx.cpu.io_write  = zx_io_write;
    zx_reset_machine(&zx);

    if (media_file) {
        const char *ext = strrchr(media_file, '.');
        if (ext && str_icmp(ext, ".tap") == 0) {
            if (zx_load_tap(&zx, media_file)) {
                printf("Inserted tape: %s\n", media_file);
            }
        } else {
            if (zx_load_sna(&zx, media_file)) {
                printf("Loaded snapshot: %s\n", media_file);
            }
        }
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
        fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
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
        free(zx.tap_data);
        return 1;
    }
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) {
        fprintf(stderr, "Could not create SDL renderer: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        free(zx.tap_data);
        return 1;
    }
    int output_w, output_h;
    if (SDL_GetRendererOutputSize(ren, &output_w, &output_h) != 0) {
        fprintf(stderr, "Could not get SDL renderer size: %s\n", SDL_GetError());
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        free(zx.tap_data);
        return 1;
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
        SDL_TEXTUREACCESS_STREAMING, TOTAL_W, TOTAL_H);
    if (!tex) {
        fprintf(stderr, "Could not create SDL texture: %s\n", SDL_GetError());
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        free(zx.tap_data);
        return 1;
    }

    SDL_AudioSpec want = {
        .freq = SAMPLE_RATE,
        .format = AUDIO_S16SYS,
        .channels = 1,
        .samples = 512
    };
    SDL_AudioDeviceID audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    if (audio_dev == 0) {
        fprintf(stderr, "Could not open SDL audio device: %s\n", SDL_GetError());
        SDL_DestroyTexture(tex);
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        free(zx.tap_data);
        return 1;
    }
    SDL_PauseAudioDevice(audio_dev, 0);

    uint32_t pixels[TOTAL_W * TOTAL_H];
    bool running = true;
    uint64_t performance_frequency = SDL_GetPerformanceFrequency();
    uint64_t frame_duration = performance_frequency / 50;

    while (running) {
        uint64_t frame_start = SDL_GetPerformanceCounter();
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
            else if (ev.type == SDL_KEYDOWN) {
                if (ev.key.keysym.sym == SDLK_F11 && ev.key.repeat == 0) {
                    zx_reset_machine(&zx);
                    SDL_ClearQueuedAudio(audio_dev);
                } else if (ev.key.keysym.sym == SDLK_F12 && ev.key.repeat == 0) {
                    running = false;
                } else if (ev.key.keysym.sym == SDLK_F5 && zx.tap_data) {
                    zx.tap_pos = 0;
                    printf("Tape rewound.\n");
                } else if (ev.key.keysym.sym != SDLK_F11 &&
                           ev.key.keysym.sym != SDLK_F12) {
                    zx_update_key(&zx, ev.key.keysym.sym, true);
                }
            } else if (ev.type == SDL_KEYUP) {
                zx_update_key(&zx, ev.key.keysym.sym, false);
            }
        }
        if (!running) break;

        z80_set_int(&zx.cpu, true, 0xFF);

        uint32_t frame_cycles = 0;
        uint32_t next_sample_cycle = zx.tstates_per_frame / SAMPLES_PER_FRAME;
        zx.audio_pos = 0;
        int16_t ay_sample = 0;

        while (frame_cycles < zx.tstates_per_frame) {
            bool basic_rom_active = (zx.model == MODEL_48K) || (zx.rom_bank == 1);
            if (zx.cpu.pc == 0x0556 && basic_rom_active && zx.tap_data != NULL) {
                zx_trap_tape_load(&zx);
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
                           zx.audio_pos * sizeof(int16_t)) != 0) {
            fprintf(stderr, "Could not queue SDL audio: %s\n", SDL_GetError());
            running = false;
        }
        zx_render_screen(&zx, pixels);
        SDL_UpdateTexture(tex, NULL, pixels, TOTAL_W * sizeof(uint32_t));
        zx_render_tv(ren, tex, output_w, output_h);

        uint64_t frame_elapsed = SDL_GetPerformanceCounter() - frame_start;
        if (frame_elapsed < frame_duration) {
            uint32_t delay_ms = (uint32_t)((frame_duration - frame_elapsed) * 1000 /
                                           performance_frequency);
            if (delay_ms > 0) SDL_Delay(delay_ms);
        }

        zx.frame_counter++;
    }

    free(zx.tap_data);
    SDL_CloseAudioDevice(audio_dev);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
