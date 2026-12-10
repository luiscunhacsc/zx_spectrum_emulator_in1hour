#ifndef WIN32_MINIMAL_SDL2_H
#define WIN32_MINIMAL_SDL2_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
#define SDLCALL __cdecl
#else
#define SDLCALL
#endif

typedef int SDL_bool;
#define SDL_FALSE 0
#define SDL_TRUE  1

#define SDL_INIT_VIDEO 0x00000020u
#define SDL_INIT_AUDIO 0x00000010u

#define SDL_WINDOWPOS_CENTERED 0x2FFF0000
#define SDL_WINDOW_SHOWN              0x00000004u
#define SDL_WINDOW_FULLSCREEN_DESKTOP 0x00001001u

#define SDL_RENDERER_ACCELERATED 0x00000002u

#define SDL_PIXELFORMAT_ARGB8888 0x16362004u
#define SDL_TEXTUREACCESS_STREAMING 1

#define SDL_BLENDMODE_NONE  0x00000000
#define SDL_BLENDMODE_BLEND 0x00000001

#define SDL_HINT_RENDER_SCALE_QUALITY "SDL_RENDER_SCALE_QUALITY"

#define AUDIO_S16LSB 0x8010
#define AUDIO_S16SYS AUDIO_S16LSB

typedef struct SDL_Window   SDL_Window;
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_Texture  SDL_Texture;
typedef struct SDL_Surface  SDL_Surface;
typedef struct SDL_RWops    SDL_RWops;

typedef struct SDL_Rect {
    int x, y;
    int w, h;
} SDL_Rect;

typedef uint16_t SDL_AudioFormat;
typedef uint32_t SDL_AudioDeviceID;
typedef void (SDLCALL *SDL_AudioCallback)(void *userdata, uint8_t *stream, int len);

typedef struct SDL_AudioSpec {
    int freq;
    SDL_AudioFormat format;
    uint8_t channels;
    uint8_t silence;
    uint16_t samples;
    uint16_t padding;
    uint32_t size;
    SDL_AudioCallback callback;
    void *userdata;
} SDL_AudioSpec;

typedef int SDL_Scancode;
typedef int32_t SDL_Keycode;

#define SDLK_SCANCODE_MASK (1 << 30)
#define SDL_SCANCODE_TO_KEYCODE(X) ((X) | SDLK_SCANCODE_MASK)

enum {
    SDLK_BACKSPACE = '\b',
    SDLK_TAB       = '\t',
    SDLK_RETURN    = '\r',
    SDLK_ESCAPE    = '\033',
    SDLK_SPACE     = ' ',
    SDLK_COMMA     = ',',
    SDLK_PERIOD    = '.',
    SDLK_0         = '0',
    SDLK_1         = '1',
    SDLK_2         = '2',
    SDLK_3         = '3',
    SDLK_4         = '4',
    SDLK_5         = '5',
    SDLK_6         = '6',
    SDLK_7         = '7',
    SDLK_8         = '8',
    SDLK_9         = '9',
    SDLK_SEMICOLON = ';',
    SDLK_a         = 'a',
    SDLK_b         = 'b',
    SDLK_c         = 'c',
    SDLK_d         = 'd',
    SDLK_e         = 'e',
    SDLK_f         = 'f',
    SDLK_g         = 'g',
    SDLK_h         = 'h',
    SDLK_i         = 'i',
    SDLK_j         = 'j',
    SDLK_k         = 'k',
    SDLK_l         = 'l',
    SDLK_m         = 'm',
    SDLK_n         = 'n',
    SDLK_o         = 'o',
    SDLK_p         = 'p',
    SDLK_q         = 'q',
    SDLK_r         = 'r',
    SDLK_s         = 's',
    SDLK_t         = 't',
    SDLK_u         = 'u',
    SDLK_v         = 'v',
    SDLK_w         = 'w',
    SDLK_x         = 'x',
    SDLK_y         = 'y',
    SDLK_z         = 'z',

    SDLK_F5        = SDL_SCANCODE_TO_KEYCODE(62),
    SDLK_F8        = SDL_SCANCODE_TO_KEYCODE(65),
    SDLK_F11       = SDL_SCANCODE_TO_KEYCODE(68),
    SDLK_F12       = SDL_SCANCODE_TO_KEYCODE(69),
    SDLK_HOME      = SDL_SCANCODE_TO_KEYCODE(74),
    SDLK_PAGEUP    = SDL_SCANCODE_TO_KEYCODE(75),
    SDLK_END       = SDL_SCANCODE_TO_KEYCODE(77),
    SDLK_PAGEDOWN  = SDL_SCANCODE_TO_KEYCODE(78),
    SDLK_RIGHT     = SDL_SCANCODE_TO_KEYCODE(79),
    SDLK_LEFT      = SDL_SCANCODE_TO_KEYCODE(80),
    SDLK_DOWN      = SDL_SCANCODE_TO_KEYCODE(81),
    SDLK_UP        = SDL_SCANCODE_TO_KEYCODE(82),
    SDLK_KP_ENTER  = SDL_SCANCODE_TO_KEYCODE(88),
    SDLK_LCTRL     = SDL_SCANCODE_TO_KEYCODE(224),
    SDLK_LSHIFT    = SDL_SCANCODE_TO_KEYCODE(225),
    SDLK_RCTRL     = SDL_SCANCODE_TO_KEYCODE(228),
    SDLK_RSHIFT    = SDL_SCANCODE_TO_KEYCODE(229)
};

#define SDL_QUIT    0x100u
#define SDL_KEYDOWN 0x300u
#define SDL_KEYUP   0x301u

typedef struct SDL_Keysym {
    SDL_Scancode scancode;
    SDL_Keycode sym;
    uint16_t mod;
    uint32_t unused;
} SDL_Keysym;

typedef struct SDL_KeyboardEvent {
    uint32_t type;
    uint32_t timestamp;
    uint32_t windowID;
    uint8_t state;
    uint8_t repeat;
    uint8_t padding2;
    uint8_t padding3;
    SDL_Keysym keysym;
} SDL_KeyboardEvent;

typedef union SDL_Event {
    uint32_t type;
    SDL_KeyboardEvent key;
    uint8_t padding[56];
} SDL_Event;

void SDLCALL SDL_SetMainReady(void);
int SDLCALL SDL_Init(uint32_t flags);
void SDLCALL SDL_Quit(void);
const char * SDLCALL SDL_GetError(void);
SDL_bool SDLCALL SDL_SetHint(const char *name, const char *value);
char * SDLCALL SDL_GetBasePath(void);
void SDLCALL SDL_free(void *mem);

SDL_Window * SDLCALL SDL_CreateWindow(const char *title, int x, int y, int w, int h, uint32_t flags);
void SDLCALL SDL_DestroyWindow(SDL_Window *window);

SDL_Renderer * SDLCALL SDL_CreateRenderer(SDL_Window *window, int index, uint32_t flags);
void SDLCALL SDL_DestroyRenderer(SDL_Renderer *renderer);
int SDLCALL SDL_GetRendererOutputSize(SDL_Renderer *renderer, int *w, int *h);

SDL_Texture * SDLCALL SDL_CreateTexture(SDL_Renderer *renderer, uint32_t format, int access, int w, int h);
SDL_Texture * SDLCALL SDL_CreateTextureFromSurface(SDL_Renderer *renderer, SDL_Surface *surface);
int SDLCALL SDL_QueryTexture(SDL_Texture *texture, uint32_t *format, int *access, int *w, int *h);
void SDLCALL SDL_DestroyTexture(SDL_Texture *texture);
int SDLCALL SDL_UpdateTexture(SDL_Texture *texture, const SDL_Rect *rect, const void *pixels, int pitch);

int SDLCALL SDL_SetRenderDrawBlendMode(SDL_Renderer *renderer, int blendMode);
int SDLCALL SDL_SetRenderDrawColor(SDL_Renderer *renderer, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
int SDLCALL SDL_RenderClear(SDL_Renderer *renderer);
int SDLCALL SDL_RenderFillRect(SDL_Renderer *renderer, const SDL_Rect *rect);
int SDLCALL SDL_RenderDrawRect(SDL_Renderer *renderer, const SDL_Rect *rect);
int SDLCALL SDL_RenderDrawLine(SDL_Renderer *renderer, int x1, int y1, int x2, int y2);
int SDLCALL SDL_RenderCopy(SDL_Renderer *renderer, SDL_Texture *texture, const SDL_Rect *srcrect, const SDL_Rect *dstrect);
void SDLCALL SDL_RenderPresent(SDL_Renderer *renderer);

SDL_RWops * SDLCALL SDL_RWFromFile(const char *file, const char *mode);
SDL_Surface * SDLCALL SDL_LoadBMP_RW(SDL_RWops *src, int freesrc);
void SDLCALL SDL_FreeSurface(SDL_Surface *surface);
#define SDL_LoadBMP(file) SDL_LoadBMP_RW(SDL_RWFromFile((file), "rb"), 1)

SDL_AudioDeviceID SDLCALL SDL_OpenAudioDevice(const char *device, int iscapture, const SDL_AudioSpec *desired, SDL_AudioSpec *obtained, int allowed_changes);
void SDLCALL SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause_on);
void SDLCALL SDL_ClearQueuedAudio(SDL_AudioDeviceID dev);
uint32_t SDLCALL SDL_GetQueuedAudioSize(SDL_AudioDeviceID dev);
int SDLCALL SDL_QueueAudio(SDL_AudioDeviceID dev, const void *data, uint32_t len);
void SDLCALL SDL_CloseAudioDevice(SDL_AudioDeviceID dev);

int SDLCALL SDL_PollEvent(SDL_Event *event);
uint64_t SDLCALL SDL_GetPerformanceCounter(void);
uint64_t SDLCALL SDL_GetPerformanceFrequency(void);
void SDLCALL SDL_Delay(uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* WIN32_MINIMAL_SDL2_H */
