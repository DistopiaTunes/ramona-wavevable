// =======================================================
// RAMONA WAVETABLE - sintetizador wavetable para PSP
// Mesma base do Ramona Granular (SDL2 + PSPSDK), interface
// inspirada no Serum. L / R trocam de tela.
//
// Tabelas: pasta "wavetables" ao lado do EBOOT, formato
// Serum (.wav, frames de 2048 amostras, float32/16/24 bits).
// =======================================================
#include <pspkernel.h>
#include <pspctrl.h>
#include <psppower.h>
#include <psprtc.h>
#include <pspiofilemgr.h>
#include <SDL2/SDL.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#define SCREEN_WIDTH  480
#define SCREEN_HEIGHT 272
#define M_PI_F        3.14159265358979323846f
#define FS            44100.0f

#define WT_N          2048     // amostras por frame (padrao Serum)
#define WT_MIPS       8        // niveis 2048..16 (anti-aliasing)
#define WT_MAX_FRAMES 256
#define MAX_VOICES    6
#define MAX_UNI       4
#define BLOCK         32       // sub-bloco de controle no callback

int exit_request = 0;

// =======================================================
// PARAMETROS
// =======================================================
enum {
    K_PCT = 0, K_BIP, K_INT, K_UINT, K_CENTS, K_TIME, K_GLIDE, K_CUT,
    K_RATE, K_CRATE, K_MS, K_PAN, K_BOOL, K_CHOICE, K_BPM, K_NOTE
};

enum {
    // OSC A (9) e OSC B (9) na mesma ordem
    P_A_ON, P_A_POS, P_A_OCT, P_A_SEMI, P_A_FINE, P_A_UNI, P_A_DET, P_A_LVL, P_A_PAN,
    P_B_ON, P_B_POS, P_B_OCT, P_B_SEMI, P_B_FINE, P_B_UNI, P_B_DET, P_B_LVL, P_B_PAN,
    P_SUB_SHAPE, P_SUB_LVL, P_NOISE_LVL, P_GLIDE, P_MASTER,
    P_FLT_ON, P_FLT_TYPE, P_FLT_CUT, P_FLT_RES, P_FLT_DRIVE, P_FLT_MIX, P_FLT_KEY,
    P_E1_A, P_E1_D, P_E1_S, P_E1_R,
    P_E2_A, P_E2_D, P_E2_S, P_E2_R, P_E2_DEST, P_E2_AMT,
    P_L1_SHAPE, P_L1_RATE, P_L1_AMT, P_L1_DEST,
    P_L2_SHAPE, P_L2_RATE, P_L2_AMT, P_L2_DEST,
    P_DIST_ON, P_DIST_DRIVE, P_DIST_TONE, P_DIST_MIX,
    P_CHO_ON, P_CHO_RATE, P_CHO_DEPTH, P_CHO_MIX,
    P_DLY_ON, P_DLY_TIME, P_DLY_FB, P_DLY_MIX,
    P_REV_ON, P_REV_SIZE, P_REV_DAMP, P_REV_MIX,
    P_SEQ_BPM, P_SEQ_ROOT, P_SEQ_GATE, P_SEQ_RES, P_SEQ_PLAY, P_SEQ_HOLD, P_SEQ_TRANSP,
    P_COUNT
};
#define OSCP(o, k) ((o) * 9 + (k))   // k: 0 ON,1 POS,2 OCT,3 SEMI,4 FINE,5 UNI,6 DET,7 LVL,8 PAN

typedef struct {
    const char *name;
    float val, def, min, max, speed;
    int kind;
    const char *const *labels;
    int nlabels;
} Param;

static Param P[P_COUNT];

static const char *const LBL_ONOFF[] = {"DESL", "LIG"};
static const char *const LBL_SUB[]   = {"SENO", "TRI", "QUAD"};
static const char *const LBL_FLT[]   = {"LP 12", "LP 24", "HP 12", "BP 12"};
static const char *const LBL_LFO[]   = {"SENO", "TRI", "SERRA", "QUAD", "S+H"};
static const char *const LBL_DEST[]  = {"NENHUM", "POS A", "POS B", "POS A+B", "CORTE", "TOM", "VOLUME", "PAN"};
static const char *const LBL_RES[]   = {"1/4", "1/8", "1/16", "1/32"};
static const float RES_BEATS[4]      = {1.0f, 0.5f, 0.25f, 0.125f};

enum { D_NONE = 0, D_POSA, D_POSB, D_POSAB, D_CUT, D_PITCH, D_AMP, D_PAN };

static void DefP(int id, const char *name, float def, float mn, float mx, float speed, int kind) {
    P[id].name = name;
    P[id].val = def;
    P[id].def = def;
    P[id].min = mn;
    P[id].max = mx;
    P[id].kind = kind;
    P[id].labels = NULL;
    P[id].nlabels = 0;
    // speed: unidades por quadro com o analogico no maximo
    P[id].speed = (speed > 0.0f) ? speed : (mx - mn) * 0.02f;
}

static void DefChoice(int id, const char *name, int def, const char *const *labels, int n) {
    DefP(id, name, (float)def, 0.0f, (float)(n - 1), 0.12f, K_CHOICE);
    P[id].labels = labels;
    P[id].nlabels = n;
}

static void DefBool(int id, const char *name, int def) {
    DefChoice(id, name, def, LBL_ONOFF, 2);
    P[id].kind = K_BOOL;
}

static inline int PInt(int id) { return (int)floorf(P[id].val + 0.5f); }
#define PV(id) (P[id].val)

static float EnvTime(float p)  { return 0.001f + 8.0f * p * p * p; }
static float GlideTime(float p) { return 1.2f * p * p; }
static float CutHz(float p)    { return 20.0f * powf(1000.0f, p); }
static float LfoHz(float p)    { return 0.05f * powf(400.0f, p); }
static float ChoHz(float p)    { return 0.1f * powf(50.0f, p); }

static void InitParams(void) {
    for (int o = 0; o < 2; o++) {
        DefBool(OSCP(o, 0), o ? "OSC B" : "OSC A", o ? 0 : 1);
        DefP(OSCP(o, 1), "POS",   o ? 0.5f : 0.0f, 0.0f, 1.0f, 0.012f, K_PCT);
        DefP(OSCP(o, 2), "OCT",   0.0f, -3.0f, 3.0f, 0.12f, K_INT);
        DefP(OSCP(o, 3), "SEMI",  o ? 7.0f : 0.0f, -12.0f, 12.0f, 0.25f, K_INT);
        DefP(OSCP(o, 4), "FINO",  0.0f, -100.0f, 100.0f, 3.0f, K_CENTS);
        DefP(OSCP(o, 5), "UNIS",  o ? 1.0f : 3.0f, 1.0f, (float)MAX_UNI, 0.10f, K_UINT);
        DefP(OSCP(o, 6), "DETUN", 0.22f, 0.0f, 1.0f, 0, K_PCT);
        DefP(OSCP(o, 7), "NIVEL", o ? 0.55f : 0.75f, 0.0f, 1.0f, 0, K_PCT);
        DefP(OSCP(o, 8), "PAN",   0.5f, 0.0f, 1.0f, 0, K_PAN);
    }
    DefChoice(P_SUB_SHAPE, "SUB", 0, LBL_SUB, 3);
    DefP(P_SUB_LVL,   "SUB",    0.0f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_NOISE_LVL, "RUIDO",  0.0f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_GLIDE,     "GLIDE",  0.0f, 0.0f, 1.0f, 0, K_GLIDE);
    DefP(P_MASTER,    "MASTER", 0.70f, 0.0f, 1.0f, 0, K_PCT);

    DefBool(P_FLT_ON, "FILTRO", 1);
    DefChoice(P_FLT_TYPE, "TIPO", 1, LBL_FLT, 4);
    DefP(P_FLT_CUT,   "CORTE", 0.62f, 0.0f, 1.0f, 0.012f, K_CUT);
    DefP(P_FLT_RES,   "RES",   0.30f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_FLT_DRIVE, "DRIVE", 0.10f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_FLT_MIX,   "MIX",   1.00f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_FLT_KEY,   "KEY",   0.30f, 0.0f, 1.0f, 0, K_PCT);

    DefP(P_E1_A, "ATQ", 0.05f, 0.0f, 1.0f, 0.012f, K_TIME);
    DefP(P_E1_D, "DEC", 0.45f, 0.0f, 1.0f, 0.012f, K_TIME);
    DefP(P_E1_S, "SUS", 0.60f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_E1_R, "REL", 0.35f, 0.0f, 1.0f, 0.012f, K_TIME);

    DefP(P_E2_A, "ATQ", 0.05f, 0.0f, 1.0f, 0.012f, K_TIME);
    DefP(P_E2_D, "DEC", 0.40f, 0.0f, 1.0f, 0.012f, K_TIME);
    DefP(P_E2_S, "SUS", 0.20f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_E2_R, "REL", 0.35f, 0.0f, 1.0f, 0.012f, K_TIME);
    DefChoice(P_E2_DEST, "DESTINO", D_CUT, LBL_DEST, 8);
    DefP(P_E2_AMT, "QTD", 0.35f, -1.0f, 1.0f, 0, K_BIP);

    DefChoice(P_L1_SHAPE, "FORMA", 0, LBL_LFO, 5);
    DefP(P_L1_RATE, "VEL", 0.35f, 0.0f, 1.0f, 0.010f, K_RATE);
    DefP(P_L1_AMT,  "QTD", 0.50f, 0.0f, 1.0f, 0, K_PCT);
    DefChoice(P_L1_DEST, "DESTINO", D_POSA, LBL_DEST, 8);
    DefChoice(P_L2_SHAPE, "FORMA", 1, LBL_LFO, 5);
    DefP(P_L2_RATE, "VEL", 0.55f, 0.0f, 1.0f, 0.010f, K_RATE);
    DefP(P_L2_AMT,  "QTD", 0.00f, 0.0f, 1.0f, 0, K_PCT);
    DefChoice(P_L2_DEST, "DESTINO", D_NONE, LBL_DEST, 8);

    DefBool(P_DIST_ON, "DIST", 0);
    DefP(P_DIST_DRIVE, "DRIVE", 0.30f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_DIST_TONE,  "TOM",   0.70f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_DIST_MIX,   "MIX",   0.50f, 0.0f, 1.0f, 0, K_PCT);
    DefBool(P_CHO_ON, "CHORUS", 1);
    DefP(P_CHO_RATE,  "VEL",  0.30f, 0.0f, 1.0f, 0, K_CRATE);
    DefP(P_CHO_DEPTH, "PROF", 0.50f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_CHO_MIX,   "MIX",  0.35f, 0.0f, 1.0f, 0, K_PCT);
    DefBool(P_DLY_ON, "DELAY", 1);
    DefP(P_DLY_TIME, "TEMPO", 375.0f, 60.0f, 1500.0f, 14.0f, K_MS);
    DefP(P_DLY_FB,   "ECO",   0.35f, 0.0f, 0.95f, 0, K_PCT);
    DefP(P_DLY_MIX,  "MIX",   0.25f, 0.0f, 1.0f, 0, K_PCT);
    DefBool(P_REV_ON, "REVERB", 1);
    DefP(P_REV_SIZE, "TAM", 0.60f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_REV_DAMP, "AMORT", 0.40f, 0.0f, 1.0f, 0, K_PCT);
    DefP(P_REV_MIX,  "MIX", 0.25f, 0.0f, 1.0f, 0, K_PCT);

    DefP(P_SEQ_BPM,  "BPM",  100.0f, 40.0f, 240.0f, 1.0f, K_BPM);
    DefP(P_SEQ_ROOT, "RAIZ", 48.0f, 24.0f, 84.0f, 0.25f, K_NOTE);
    DefP(P_SEQ_GATE, "GATE", 0.60f, 0.05f, 1.0f, 0, K_PCT);
    DefChoice(P_SEQ_RES, "DURACAO", 2, LBL_RES, 4);
    DefBool(P_SEQ_PLAY, "TOCAR", 1);
    DefBool(P_SEQ_HOLD, "SEGURAR", 0);
    DefP(P_SEQ_TRANSP, "OITAVA", 0.0f, -2.0f, 2.0f, 0.10f, K_INT);
}

static const char *NOTE_NAMES[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

static void FormatParam(int id, char *b, int n) {
    Param *p = &P[id];
    float v = p->val;
    switch (p->kind) {
        case K_PCT:   snprintf(b, n, "%d%%", (int)(v * 100.0f + 0.5f)); break;
        case K_BIP:   snprintf(b, n, "%+d%%", (int)floorf(v * 100.0f + 0.5f)); break;
        case K_INT:   snprintf(b, n, "%+d", PInt(id)); break;
        case K_UINT:  snprintf(b, n, "%d", PInt(id)); break;
        case K_CENTS: snprintf(b, n, "%+dC", (int)floorf(v + 0.5f)); break;
        case K_TIME: {
            float t = EnvTime(v);
            if (t < 1.0f) snprintf(b, n, "%dMS", (int)(t * 1000.0f + 0.5f));
            else snprintf(b, n, "%.2fS", t);
        } break;
        case K_GLIDE: {
            float t = GlideTime(v);
            if (t < 0.001f) snprintf(b, n, "DESL");
            else snprintf(b, n, "%dMS", (int)(t * 1000.0f + 0.5f));
        } break;
        case K_CUT: {
            float hz = CutHz(v);
            if (hz < 1000.0f) snprintf(b, n, "%dHZ", (int)(hz + 0.5f));
            else snprintf(b, n, "%.1fK", hz / 1000.0f);
        } break;
        case K_RATE: {
            float hz = LfoHz(v);
            if (hz < 10.0f) snprintf(b, n, "%.2fHZ", hz);
            else snprintf(b, n, "%.1fHZ", hz);
        } break;
        case K_CRATE: snprintf(b, n, "%.2fHZ", ChoHz(v)); break;
        case K_MS:    snprintf(b, n, "%dMS", (int)(v + 0.5f)); break;
        case K_PAN: {
            int q = (int)floorf((v - 0.5f) * 200.0f + 0.5f);
            if (q == 0) snprintf(b, n, "C");
            else if (q < 0) snprintf(b, n, "E%d", -q);
            else snprintf(b, n, "D%d", q);
        } break;
        case K_BOOL:
        case K_CHOICE: {
            int i = PInt(id);
            if (i < 0) i = 0;
            if (i >= p->nlabels) i = p->nlabels - 1;
            snprintf(b, n, "%s", p->labels[i]);
        } break;
        case K_BPM:  snprintf(b, n, "%d", PInt(id)); break;
        case K_NOTE: {
            int note = PInt(id);
            snprintf(b, n, "%s%d", NOTE_NAMES[note % 12], note / 12 - 1);
        } break;
        default: snprintf(b, n, "%.2f", v); break;
    }
}

static void AjustarParam(int id, float delta) {
    Param *p = &P[id];
    p->val += delta;
    if (p->val < p->min) p->val = p->min;
    if (p->val > p->max) p->val = p->max;
}

static void CiclarParam(int id) {
    Param *p = &P[id];
    int i = PInt(id) + 1;
    if (i > (int)(p->max + 0.5f)) i = (int)(p->min + 0.5f);
    p->val = (float)i;
}

// =======================================================
// SEQUENCIADOR (dados)
// =======================================================
int   seq_on[16]    = {1,0,1,1, 0,1,1,0, 1,0,1,1, 0,1,1,1};
float seq_pitch[16] = {0,0,12,0, 0,7,10,0, 0,0,12,3, 0,7,5,3};
volatile int current_seq_step = -1;
volatile int audition_down = 0;

// =======================================================
// FONTE 8x8
// =======================================================
const unsigned char font8x8_basic[128][8] = {
    [' '] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    ['+'] = {0x00, 0x18, 0x18, 0x7E, 0x18, 0x18, 0x00, 0x00},
    ['-'] = {0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00},
    ['.'] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00},
    [','] = {0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30, 0x00},
    [':'] = {0x00, 0x18, 0x18, 0x00, 0x00, 0x18, 0x18, 0x00},
    ['%'] = {0x00, 0x63, 0x66, 0x0C, 0x18, 0x33, 0x63, 0x00},
    ['['] = {0x1C, 0x10, 0x10, 0x10, 0x10, 0x1C, 0x00, 0x00},
    [']'] = {0x38, 0x08, 0x08, 0x08, 0x08, 0x38, 0x00, 0x00},
    ['('] = {0x0C, 0x18, 0x18, 0x18, 0x18, 0x0C, 0x00, 0x00},
    [')'] = {0x30, 0x18, 0x18, 0x18, 0x18, 0x30, 0x00, 0x00},
    ['<'] = {0x0C, 0x18, 0x30, 0x30, 0x18, 0x0C, 0x00, 0x00},
    ['>'] = {0x30, 0x18, 0x0C, 0x0C, 0x18, 0x30, 0x00, 0x00},
    ['='] = {0x00, 0x7E, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00},
    ['!'] = {0x18, 0x18, 0x18, 0x18, 0x00, 0x18, 0x00, 0x00},
    ['?'] = {0x3C, 0x66, 0x0C, 0x18, 0x00, 0x18, 0x00, 0x00},
    ['#'] = {0x24, 0x7E, 0x24, 0x24, 0x7E, 0x24, 0x00, 0x00},
    ['*'] = {0x00, 0x66, 0x3C, 0x7E, 0x3C, 0x66, 0x00, 0x00},
    ['|'] = {0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x00},
    ['_'] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x7E, 0x00, 0x00},
    ['/'] = {0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x00, 0x00},
    ['0'] = {0x3C, 0x66, 0x6E, 0x76, 0x66, 0x3C, 0x00, 0x00},
    ['1'] = {0x18, 0x38, 0x18, 0x18, 0x18, 0x7E, 0x00, 0x00},
    ['2'] = {0x3C, 0x66, 0x0C, 0x18, 0x30, 0x7E, 0x00, 0x00},
    ['3'] = {0x3C, 0x66, 0x1C, 0x06, 0x66, 0x3C, 0x00, 0x00},
    ['4'] = {0x0C, 0x1C, 0x3C, 0x6C, 0x7E, 0x0C, 0x00, 0x00},
    ['5'] = {0x7E, 0x60, 0x7C, 0x06, 0x66, 0x3C, 0x00, 0x00},
    ['6'] = {0x3C, 0x66, 0x7C, 0x66, 0x66, 0x3C, 0x00, 0x00},
    ['7'] = {0x7E, 0x06, 0x0C, 0x18, 0x30, 0x30, 0x00, 0x00},
    ['8'] = {0x3C, 0x66, 0x3C, 0x66, 0x66, 0x3C, 0x00, 0x00},
    ['9'] = {0x3C, 0x66, 0x3E, 0x06, 0x66, 0x3C, 0x00, 0x00},
    ['A'] = {0x18, 0x3C, 0x66, 0x7E, 0x66, 0x66, 0x00, 0x00},
    ['B'] = {0x7C, 0x66, 0x7C, 0x66, 0x66, 0x7C, 0x00, 0x00},
    ['C'] = {0x3C, 0x66, 0x60, 0x60, 0x66, 0x3C, 0x00, 0x00},
    ['D'] = {0x78, 0x6C, 0x66, 0x66, 0x6C, 0x78, 0x00, 0x00},
    ['E'] = {0x7E, 0x60, 0x7C, 0x60, 0x60, 0x7E, 0x00, 0x00},
    ['F'] = {0x7E, 0x60, 0x7C, 0x60, 0x60, 0x60, 0x00, 0x00},
    ['G'] = {0x3C, 0x66, 0x60, 0x6E, 0x66, 0x3C, 0x00, 0x00},
    ['H'] = {0x66, 0x66, 0x7E, 0x66, 0x66, 0x66, 0x00, 0x00},
    ['I'] = {0x3E, 0x1C, 0x1C, 0x1C, 0x1C, 0x3E, 0x00, 0x00},
    ['J'] = {0x1E, 0x0C, 0x0C, 0x0C, 0x6C, 0x38, 0x00, 0x00},
    ['K'] = {0x66, 0x6C, 0x78, 0x78, 0x6C, 0x66, 0x00, 0x00},
    ['L'] = {0x60, 0x60, 0x60, 0x60, 0x60, 0x7E, 0x00, 0x00},
    ['M'] = {0x63, 0x77, 0x7F, 0x6B, 0x63, 0x63, 0x00, 0x00},
    ['N'] = {0x66, 0x76, 0x7E, 0x6E, 0x66, 0x66, 0x00, 0x00},
    ['O'] = {0x3C, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00, 0x00},
    ['P'] = {0x7C, 0x66, 0x7C, 0x60, 0x60, 0x60, 0x00, 0x00},
    ['Q'] = {0x3C, 0x66, 0x66, 0x66, 0x6A, 0x3C, 0x0E, 0x00},
    ['R'] = {0x7C, 0x66, 0x7C, 0x6C, 0x66, 0x63, 0x00, 0x00},
    ['S'] = {0x3C, 0x66, 0x30, 0x0E, 0x66, 0x3C, 0x00, 0x00},
    ['T'] = {0x7E, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x00},
    ['U'] = {0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00, 0x00},
    ['V'] = {0x66, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00, 0x00},
    ['W'] = {0x63, 0x63, 0x6B, 0x7F, 0x77, 0x63, 0x00, 0x00},
    ['X'] = {0x66, 0x3C, 0x18, 0x18, 0x3C, 0x66, 0x00, 0x00},
    ['Y'] = {0x66, 0x66, 0x3C, 0x18, 0x18, 0x18, 0x00, 0x00},
    ['Z'] = {0x7E, 0x0C, 0x18, 0x30, 0x60, 0x7E, 0x00, 0x00}
};

// Desenha por "corridas" horizontais (bem menos chamadas que ponto a ponto).
void DrawTextCustom(SDL_Renderer *r, int x, int y, const char *str, Uint8 red, Uint8 grn, Uint8 blu, int scale) {
    SDL_SetRenderDrawColor(r, red, grn, blu, 255);
    for (int i = 0; str[i]; i++) {
        int c = (unsigned char)str[i];
        if (c >= 'a' && c <= 'z') c = c - 'a' + 'A';
        if (c >= 128) continue;
        int gx = x + i * 7 * scale;
        for (int row = 0; row < 8; row++) {
            unsigned char b = font8x8_basic[c][row];
            if (!b) continue;
            int col = 0;
            while (col < 8) {
                if (b & (0x80 >> col)) {
                    int start = col;
                    while (col < 8 && (b & (0x80 >> col))) col++;
                    if (scale == 1) {
                        if (col - start == 1) SDL_RenderDrawPoint(r, gx + start, y + row);
                        else SDL_RenderDrawLine(r, gx + start, y + row, gx + col - 1, y + row);
                    } else {
                        SDL_Rect px = { gx + start * scale, y + row * scale, (col - start) * scale, scale };
                        SDL_RenderFillRect(r, &px);
                    }
                } else col++;
            }
        }
    }
}

static int TextW(const char *s) { return (int)strlen(s) * 7; }

static void DrawCentered(SDL_Renderer *r, int cx, int y, const char *str, Uint8 red, Uint8 grn, Uint8 blu) {
    DrawTextCustom(r, cx - TextW(str) / 2, y, str, red, grn, blu, 1);
}

void DrawTriangle(SDL_Renderer *r, int cx, int cy, int size, int dir) {
    for (int w = 0; w <= size; w++) {
        int px = cx + (dir * (w - size / 2));
        int h = size - w;
        if (h < 0) h = 0;
        SDL_RenderDrawLine(r, px, cy - h, px, cy + h);
    }
}

// =======================================================
// CALLBACKS PSP
// =======================================================
int exit_callback(int arg1, int arg2, void *common) { exit_request = 1; return 0; }
int CallbackThread(SceSize args, void *argp) {
    int cbid = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}
void SetupCallbacks(void) {
    int thid = sceKernelCreateThread("update_thread", CallbackThread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);
}

// =======================================================
// ARQUIVOS / PASTA DE WAVETABLES
// =======================================================
#define WT_LIST_MAX 256
#define WT_NAME_MAX 64
static char base_dir[256] = ".";
static char wt_dir[300] = "wavetables";
static char wt_files[WT_LIST_MAX][WT_NAME_MAX];
static int  wt_file_count = 0;
static int  wt_prefix_len = 0;   // prefixo comum removido na exibicao (ex. "DA_FM_")

static int ExtensaoWav(const char *name) {
    int n = (int)strlen(name);
    if (n < 5) return 0;
    const char *e = name + n - 4;
    char c1 = e[1], c2 = e[2], c3 = e[3];
    if (c1 >= 'A' && c1 <= 'Z') c1 = (char)(c1 - 'A' + 'a');
    if (c2 >= 'A' && c2 <= 'Z') c2 = (char)(c2 - 'A' + 'a');
    if (c3 >= 'A' && c3 <= 'Z') c3 = (char)(c3 - 'A' + 'a');
    return e[0] == '.' && c1 == 'w' && c2 == 'a' && c3 == 'v';
}

static int NomeIgual(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int NomeAntes(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return ca < cb;
        a++;
        b++;
    }
    return *a == 0 && *b != 0;
}

static void DefinirPastas(const char *argv0) {
    base_dir[0] = '.';
    base_dir[1] = 0;
    if (argv0 && argv0[0]) {
        strncpy(base_dir, argv0, sizeof(base_dir) - 1);
        base_dir[sizeof(base_dir) - 1] = 0;
        char *slash = NULL;
        for (char *p = base_dir; *p; p++) {
            if (*p == '/' || *p == '\\') slash = p;
        }
        if (slash == NULL || slash == base_dir) {
            base_dir[0] = '.';
            base_dir[1] = 0;
        } else {
            *slash = 0;
        }
    }
    snprintf(wt_dir, sizeof(wt_dir), "%s/wavetables", base_dir);
}

static void ListarWavetables(void) {
    wt_file_count = 0;
    int fd = sceIoDopen(wt_dir);
    if (fd < 0) {
        snprintf(wt_dir, sizeof(wt_dir), "wavetables");
        fd = sceIoDopen(wt_dir);
    }
    if (fd < 0) return;

    SceIoDirent ent;
    while (wt_file_count < WT_LIST_MAX) {
        memset(&ent, 0, sizeof(ent));
        if (sceIoDread(fd, &ent) <= 0) break;
        if (ent.d_name[0] == 0 || ent.d_name[0] == '.') continue;
        if ((ent.d_stat.st_mode & FIO_S_IFMT) == FIO_S_IFDIR) continue;
        if (!ExtensaoWav(ent.d_name)) continue;
        strncpy(wt_files[wt_file_count], ent.d_name, WT_NAME_MAX - 1);
        wt_files[wt_file_count][WT_NAME_MAX - 1] = 0;
        wt_file_count++;
    }
    sceIoDclose(fd);

    for (int i = 1; i < wt_file_count; i++) {
        char tmp[WT_NAME_MAX];
        memcpy(tmp, wt_files[i], WT_NAME_MAX);
        int j = i;
        while (j > 0 && NomeAntes(tmp, wt_files[j - 1])) {
            memcpy(wt_files[j], wt_files[j - 1], WT_NAME_MAX);
            j--;
        }
        memcpy(wt_files[j], tmp, WT_NAME_MAX);
    }

    // Prefixo comum (corta no ultimo '_' / '-' / ' ') para caber no visor.
    wt_prefix_len = 0;
    if (wt_file_count > 1) {
        int n = 0;
        while (wt_files[0][n]) {
            char c = wt_files[0][n];
            int all = 1;
            for (int i = 1; i < wt_file_count; i++) {
                if (wt_files[i][n] != c) { all = 0; break; }
            }
            if (!all) break;
            n++;
        }
        int cut = 0;
        for (int i = 0; i < n; i++) {
            char c = wt_files[0][i];
            if (c == '_' || c == '-' || c == ' ') cut = i + 1;
        }
        wt_prefix_len = cut;
    }
}

static int ProcurarWavetable(const char *name) {
    for (int i = 0; i < wt_file_count; i++) {
        if (NomeIgual(wt_files[i], name)) return i;
    }
    return -1;
}

// Nome visivel: sem prefixo comum, sem extensao, maiusculo, '_' -> ' '.
static void NomeVisivel(char *dst, int dst_n, const char *src, int max_chars, int strip_prefix) {
    int len = (int)strlen(src);
    if (len > 4 && ExtensaoWav(src)) len -= 4;
    int start = strip_prefix ? wt_prefix_len : 0;
    if (start >= len) start = 0;
    int n = 0;
    int limit = dst_n - 1;
    if (max_chars < limit) limit = max_chars;
    for (int i = start; i < len && n < limit; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
        if (c == '_') c = ' ';
        int ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '.' || c == '+' || c == '#';
        dst[n++] = ok ? (char)c : ' ';
    }
    dst[n] = 0;
}

static void *LerArquivoInteiro(const char *path, int *out_len) {
    int fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (fd < 0) return NULL;
    SceOff size = sceIoLseek(fd, 0, PSP_SEEK_END);
    sceIoLseek(fd, 0, PSP_SEEK_SET);
    if (size < 44 || size > 32 * 1024 * 1024) {
        sceIoClose(fd);
        return NULL;
    }
    unsigned char *buf = (unsigned char *)malloc((size_t)size);
    if (!buf) {
        sceIoClose(fd);
        return NULL;
    }
    int got = 0;
    while (got < (int)size) {
        int n = sceIoRead(fd, buf + got, (SceSize)((int)size - got));
        if (n <= 0) break;
        got += n;
    }
    sceIoClose(fd);
    if (got < 44) {
        free(buf);
        return NULL;
    }
    *out_len = got;
    return buf;
}

static int LerU16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static Uint32 LerU32(const unsigned char *p) {
    return (Uint32)p[0] | ((Uint32)p[1] << 8) | ((Uint32)p[2] << 16) | ((Uint32)p[3] << 24);
}

static float AmostraWavF(const unsigned char *p, int bits, int format) {
    if (format == 3) {
        float f;
        memcpy(&f, p, 4);
        if (!(f > -8.0f && f < 8.0f)) f = 0.0f;   // NaN / lixo
        return f;
    }
    if (bits == 8) return (float)((int)p[0] - 128) * (1.0f / 128.0f);
    if (bits == 16) return (float)(short)(p[0] | (p[1] << 8)) * (1.0f / 32768.0f);
    if (bits == 24) {
        int s = p[0] | (p[1] << 8) | (p[2] << 16);
        if (s & 0x800000) s |= ~0xFFFFFF;
        return (float)s * (1.0f / 8388608.0f);
    }
    int s = (int)LerU32(p);
    return (float)s * (1.0f / 2147483648.0f);
}

// =======================================================
// WAVETABLE: mipmaps limitados em banda via FFT
// Layout: para cada nivel L (N = 2048 >> L), frames * (N + 1)
// amostras int16 (a ultima de cada frame repete a primeira).
// =======================================================
typedef struct {
    short *data;
    int frames;
    int off[WT_MIPS];
    int file_idx;
    char name[WT_NAME_MAX];
} Wavetable;

static Wavetable wt[2];

static inline const short *WTFrame(const Wavetable *t, int lvl, int f) {
    int n = WT_N >> lvl;
    return t->data + t->off[lvl] + f * (n + 1);
}

static float fft_cos[WT_N / 2], fft_sin[WT_N / 2];
static float fft_re[WT_N], fft_im[WT_N];
static float spec_ar[WT_N / 2], spec_ai[WT_N / 2], spec_br[WT_N / 2], spec_bi[WT_N / 2];

static void InitFFT(void) {
    for (int k = 0; k < WT_N / 2; k++) {
        float a = 2.0f * M_PI_F * (float)k / (float)WT_N;
        fft_cos[k] = cosf(a);
        fft_sin[k] = sinf(a);
    }
}

static void FFT(float *re, float *im, int n, int inv) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len >> 1;
        int ts = WT_N / len;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < half; k++) {
                float wr = fft_cos[k * ts];
                float wi = inv ? fft_sin[k * ts] : -fft_sin[k * ts];
                int a = i + k, b = a + half;
                float xr = re[b] * wr - im[b] * wi;
                float xi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - xr;
                im[b] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
            }
        }
    }
}

static inline short ParaS16(float v) {
    if (v > 32767.0f) v = 32767.0f;
    if (v < -32768.0f) v = -32768.0f;
    return (short)v;
}

// Processa dois frames reais de uma vez (truque do FFT complexo).
static void ConstruirPar(Wavetable *t, const float *fa, const float *fb, int ia, int ib, float gain) {
    for (int n = 0; n < WT_N; n++) {
        fft_re[n] = fa[n];
        fft_im[n] = fb ? fb[n] : 0.0f;
    }
    FFT(fft_re, fft_im, WT_N, 0);
    for (int k = 1; k < WT_N / 2; k++) {
        float zr = fft_re[k], zi = fft_im[k];
        float yr = fft_re[WT_N - k], yi = fft_im[WT_N - k];
        spec_ar[k] = 0.5f * (zr + yr);
        spec_ai[k] = 0.5f * (zi - yi);
        spec_br[k] = 0.5f * (zi + yi);
        spec_bi[k] = -0.5f * (zr - yr);
    }
    float g = gain * (32767.0f / (float)WT_N);
    for (int L = 0; L < WT_MIPS; L++) {
        int M = WT_N >> L;
        int H = M / 2 - 1;
        memset(fft_re, 0, sizeof(float) * (size_t)M);
        memset(fft_im, 0, sizeof(float) * (size_t)M);
        for (int k = 1; k <= H; k++) {
            float ar = spec_ar[k], ai = spec_ai[k], br = spec_br[k], bi = spec_bi[k];
            fft_re[k] = ar - bi;
            fft_im[k] = ai + br;
            fft_re[M - k] = ar + bi;
            fft_im[M - k] = -ai + br;
        }
        FFT(fft_re, fft_im, M, 1);
        short *qa = t->data + t->off[L] + ia * (M + 1);
        for (int m = 0; m < M; m++) qa[m] = ParaS16(fft_re[m] * g);
        qa[M] = qa[0];
        if (ib >= 0) {
            short *qb = t->data + t->off[L] + ib * (M + 1);
            for (int m = 0; m < M; m++) qb[m] = ParaS16(fft_im[m] * g);
            qb[M] = qb[0];
        }
    }
}

// frames_f: frames * 2048 floats.
static int ConstruirTabela(Wavetable *t, const float *frames_f, int frames) {
    int per_frame = 0;
    for (int L = 0; L < WT_MIPS; L++) {
        t->off[L] = frames * per_frame;
        per_frame += (WT_N >> L) + 1;
    }
    t->data = (short *)malloc(sizeof(short) * (size_t)frames * (size_t)per_frame);
    if (!t->data) return 0;
    t->frames = frames;

    float peak = 0.0f;
    for (int i = 0; i < frames * WT_N; i++) {
        float a = fabsf(frames_f[i]);
        if (a > peak) peak = a;
    }
    float gain = (peak > 1.0e-6f) ? (0.92f / peak) : 1.0f;

    for (int f = 0; f < frames; f += 2) {
        const float *fa = frames_f + (size_t)f * WT_N;
        const float *fb = (f + 1 < frames) ? frames_f + (size_t)(f + 1) * WT_N : NULL;
        ConstruirPar(t, fa, fb, f, fb ? f + 1 : -1, gain);
    }
    return 1;
}

// Le WAV no formato Serum. Retorna frames*2048 floats (malloc) em *out.
static int DecodificarWavetable(const unsigned char *b, int len, float **out, int *out_frames) {
    if (len < 44 || memcmp(b, "RIFF", 4) != 0 || memcmp(b + 8, "WAVE", 4) != 0) return 0;
    int channels = 0, bits = 0, format = 0, frame_size = WT_N;
    const unsigned char *data = NULL;
    int data_len = 0;
    int pos = 12;
    while (pos + 8 <= len) {
        Uint32 csz = LerU32(b + pos + 4);
        int payload = pos + 8;
        if (csz > (Uint32)(len - payload)) csz = (Uint32)(len - payload);
        if (memcmp(b + pos, "fmt ", 4) == 0 && csz >= 16) {
            format = LerU16(b + payload);
            channels = LerU16(b + payload + 2);
            bits = LerU16(b + payload + 14);
            if (format == 0xFFFE && csz >= 40) format = LerU16(b + payload + 24);
        } else if (memcmp(b + pos, "clm ", 4) == 0 && csz >= 4) {
            // "<!>2048 ..." -> tamanho do frame
            const unsigned char *c = b + payload;
            if (c[0] == '<' && c[1] == '!' && c[2] == '>') {
                int v = 0, i = 3;
                while (i < (int)csz && c[i] >= '0' && c[i] <= '9') v = v * 10 + (c[i++] - '0');
                if (v >= 16 && v <= 65536) frame_size = v;
            }
        } else if (memcmp(b + pos, "data", 4) == 0) {
            data = b + payload;
            data_len = (int)csz;
        }
        pos = payload + (int)csz;
        if (csz & 1) pos++;
    }
    if (!data || channels < 1) return 0;
    if (format != 1 && format != 3) return 0;
    if (format == 3 && bits != 32) return 0;
    if (format == 1 && bits != 8 && bits != 16 && bits != 24 && bits != 32) return 0;

    int bpf = channels * (bits / 8);
    int total = data_len / bpf;
    if (total < 16) return 0;

    int frames = total / frame_size;
    if (frames < 1) { frames = 1; frame_size = total; }
    if (frames > WT_MAX_FRAMES) frames = WT_MAX_FRAMES;

    float *dst = (float *)malloc(sizeof(float) * (size_t)frames * WT_N);
    if (!dst) return 0;
    for (int f = 0; f < frames; f++) {
        float *q = dst + (size_t)f * WT_N;
        int base = f * frame_size;
        if (frame_size == WT_N) {
            for (int i = 0; i < WT_N; i++) q[i] = AmostraWavF(data + (size_t)(base + i) * bpf, bits, format);
        } else {
            // reamostra o ciclo para 2048 (linear, circular)
            float step = (float)frame_size / (float)WT_N;
            for (int i = 0; i < WT_N; i++) {
                float sp = (float)i * step;
                int i0 = (int)sp;
                float fr = sp - (float)i0;
                int i1 = (i0 + 1) % frame_size;
                if (i0 >= frame_size) i0 = frame_size - 1;
                float a = AmostraWavF(data + (size_t)(base + i0) * bpf, bits, format);
                float c = AmostraWavF(data + (size_t)(base + i1) * bpf, bits, format);
                q[i] = a + (c - a) * fr;
            }
        }
    }
    *out = dst;
    *out_frames = frames;
    return 1;
}

static void InstalarTabela(int o, Wavetable *nova) {
    SDL_LockAudio();
    Wavetable velha = wt[o];
    wt[o] = *nova;
    SDL_UnlockAudio();
    if (velha.data) free(velha.data);
}

// Tabela embutida (seno -> triangulo -> serra -> quadrada), usada se nao houver arquivos.
static int TabelaBasica(int o) {
    const int frames = 16;
    float *ff = (float *)malloc(sizeof(float) * frames * WT_N);
    if (!ff) return 0;
    for (int f = 0; f < frames; f++) {
        float m = (float)f / (float)(frames - 1) * 3.0f;
        int seg = (int)m;
        if (seg > 2) seg = 2;
        float t = m - (float)seg;
        for (int i = 0; i < WT_N; i++) {
            float ph = (float)i / (float)WT_N;
            float w[4];
            w[0] = sinf(2.0f * M_PI_F * ph);
            w[1] = (ph < 0.25f) ? ph * 4.0f : (ph < 0.75f) ? 2.0f - ph * 4.0f : ph * 4.0f - 4.0f;
            w[2] = (ph < 0.5f) ? ph * 2.0f : ph * 2.0f - 2.0f;
            w[3] = (ph < 0.5f) ? 1.0f : -1.0f;
            ff[f * WT_N + i] = w[seg] + (w[seg + 1] - w[seg]) * t;
        }
    }
    Wavetable nova;
    memset(&nova, 0, sizeof(nova));
    int ok = ConstruirTabela(&nova, ff, frames);
    free(ff);
    if (!ok) return 0;
    nova.file_idx = -1;
    snprintf(nova.name, sizeof(nova.name), "BASICO");
    InstalarTabela(o, &nova);
    return 1;
}

static int CarregarWavetable(int o, int idx) {
    if (idx < 0 || idx >= wt_file_count) return 0;
    char path[400];
    snprintf(path, sizeof(path), "%s/%s", wt_dir, wt_files[idx]);
    int len = 0;
    unsigned char *mem = (unsigned char *)LerArquivoInteiro(path, &len);
    if (!mem) return 0;
    float *ff = NULL;
    int frames = 0;
    int ok = DecodificarWavetable(mem, len, &ff, &frames);
    free(mem);
    if (!ok) return 0;
    Wavetable nova;
    memset(&nova, 0, sizeof(nova));
    ok = ConstruirTabela(&nova, ff, frames);
    free(ff);
    if (!ok) return 0;
    nova.file_idx = idx;
    NomeVisivel(nova.name, sizeof(nova.name), wt_files[idx], 40, 1);
    InstalarTabela(o, &nova);
    return 1;
}

// =======================================================
// MOTOR DE AUDIO
// =======================================================
#define SIN_N 1024
static float sin_tab[SIN_N + 1];

static inline float SinLU(float ph) {
    float idx = ph * (float)SIN_N;
    int i = (int)idx;
    float fr = idx - (float)i;
    i &= SIN_N - 1;
    return sin_tab[i] + (sin_tab[i + 1] - sin_tab[i]) * fr;
}

static unsigned int rng_audio = 22222u;
static inline float RandA(void) {
    rng_audio = rng_audio * 1664525u + 1013904223u;
    return (float)(rng_audio >> 8) * (1.0f / 16777216.0f);
}

static inline float Undenorm(float x) {
    return (x > -1.0e-15f && x < 1.0e-15f) ? 0.0f : x;
}

// Saturacao suave (aprox. tanh)
static inline float Sat(float x) {
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

static inline float Exp2(float x) { return expf(x * 0.69314718f); }
static inline float NoteHz(float n) { return 440.0f * Exp2((n - 69.0f) * (1.0f / 12.0f)); }

enum { ST_IDLE = 0, ST_A, ST_D, ST_S, ST_R };
enum { OWN_NONE = 0, OWN_SEQ, OWN_HOLD, OWN_AUD };

typedef struct { float a_inc, d_k, s, r_k; } EnvC;

typedef struct {
    int active, gate, owner;
    int e1_stage, e2_stage;
    float e1, e2;
    float note, target, vel;
    float ph[2][MAX_UNI];
    float sub_ph;
    float ic1[2][2], ic2[2][2];   // [canal][estagio]
    unsigned int age;
    float pos_disp[2], cut_disp;
} Voice;

static Voice voices[MAX_VOICES];
static unsigned int age_counter = 0;
static float last_note = -1.0f;

typedef struct {
    int osc_on[2], osc_uni[2];
    float osc_pos[2], osc_tune[2], osc_det[2], osc_lvl[2], osc_pan[2];
    int sub_shape;
    float sub_lvl, noise_lvl, glide_k;
    int flt_on, flt_type;
    float flt_cut, flt_res, flt_drive, flt_mix, flt_key;
    EnvC e1, e2;
    int e2_dest;
    float e2_amt;
    int l_dest[2];
    float l_amt[2], l_val[2];
} Ctx;

typedef struct { float pos[2], cut, pitch, amp, pan; } Mods;

static void AddMod(Mods *m, int dest, float amt, float v, int is_env) {
    switch (dest) {
        case D_POSA:  m->pos[0] += amt * v * (is_env ? 1.0f : 0.5f); break;
        case D_POSB:  m->pos[1] += amt * v * (is_env ? 1.0f : 0.5f); break;
        case D_POSAB: {
            float d = amt * v * (is_env ? 1.0f : 0.5f);
            m->pos[0] += d;
            m->pos[1] += d;
        } break;
        case D_CUT:   m->cut += amt * v * 0.6f; break;
        case D_PITCH: m->pitch += amt * v * 12.0f; break;
        case D_AMP:
            if (is_env) m->amp *= 1.0f - fabsf(amt) * (1.0f - v);
            else m->amp *= 1.0f - amt * 0.5f * (1.0f - v);
            break;
        case D_PAN:   m->pan += amt * v; break;
        default: break;
    }
}

static void EnvCoefs(EnvC *c, float a, float d, float s, float r) {
    float ta = EnvTime(a), td = EnvTime(d), tr = EnvTime(r);
    c->a_inc = 1.0f / (ta * FS);
    c->d_k = 1.0f - expf(-1.0f / (td * 0.25f * FS));
    c->s = s;
    c->r_k = 1.0f - expf(-1.0f / (tr * 0.2f * FS));
}

static inline void EnvTick(int *stage, float *e, const EnvC *c) {
    switch (*stage) {
        case ST_A:
            *e += c->a_inc;
            if (*e >= 1.0f) { *e = 1.0f; *stage = ST_D; }
            break;
        case ST_D:
            *e += (c->s - *e) * c->d_k;
            if (fabsf(*e - c->s) < 0.0005f) *stage = ST_S;
            break;
        case ST_S:
            *e += (c->s - *e) * 0.002f;
            break;
        case ST_R:
            *e -= *e * c->r_k;
            if (*e < 0.0003f) { *e = 0.0f; *stage = ST_IDLE; }
            break;
        default: break;
    }
}

static int VoiceNoteOn(float note, float vel, int owner) {
    int best = -1;
    for (int i = 0; i < MAX_VOICES; i++) {
        if (!voices[i].active) { best = i; break; }
    }
    if (best < 0) {
        float lo = 10.0f;
        for (int i = 0; i < MAX_VOICES; i++) {
            if (!voices[i].gate && voices[i].e1 < lo) { lo = voices[i].e1; best = i; }
        }
    }
    if (best < 0) {
        unsigned int oldest = 0xFFFFFFFFu;
        for (int i = 0; i < MAX_VOICES; i++) {
            if (voices[i].owner == OWN_HOLD) continue;
            if (voices[i].age < oldest) { oldest = voices[i].age; best = i; }
        }
        if (best < 0) best = 0;
    }
    Voice *v = &voices[best];
    float glide = GlideTime(PV(P_GLIDE));
    if (!v->active) {
        for (int o = 0; o < 2; o++)
            for (int u = 0; u < MAX_UNI; u++) v->ph[o][u] = RandA();
        v->sub_ph = 0.0f;
        memset(v->ic1, 0, sizeof(v->ic1));
        memset(v->ic2, 0, sizeof(v->ic2));
        v->e1 = 0.0f;
        v->e2 = 0.0f;
        v->note = (glide > 0.001f && last_note >= 0.0f) ? last_note : note;
    } else if (glide <= 0.001f) {
        v->note = note;
    }
    v->target = note;
    v->vel = vel;
    v->active = 1;
    v->gate = 1;
    v->owner = owner;
    v->e1_stage = ST_A;
    v->e2_stage = ST_A;
    v->age = ++age_counter;
    last_note = note;
    return best;
}

static void VoiceNoteOff(int i) {
    if (i < 0) return;
    Voice *v = &voices[i];
    v->gate = 0;
    v->owner = OWN_NONE;
    if (v->e1_stage != ST_IDLE) v->e1_stage = ST_R;
    if (v->e2_stage != ST_IDLE) v->e2_stage = ST_R;
}

static int VoiceValid(int i, int owner) {
    return i >= 0 && voices[i].active && voices[i].gate && voices[i].owner == owner;
}

static void VoiceLegato(int i, float note) {
    voices[i].target = note;
    if (GlideTime(PV(P_GLIDE)) <= 0.001f) voices[i].note = note;
    last_note = note;
}

// ---- Render de uma voz em um sub-bloco ----
static void RenderVoice(Voice *v, int n, float *busL, float *busR, const Ctx *c) {
    float vL[BLOCK], vR[BLOCK];
    memset(vL, 0, sizeof(float) * (size_t)n);
    memset(vR, 0, sizeof(float) * (size_t)n);

    v->note += (v->target - v->note) * c->glide_k;

    Mods m;
    m.pos[0] = m.pos[1] = m.cut = m.pitch = m.pan = 0.0f;
    m.amp = 1.0f;
    for (int l = 0; l < 2; l++) AddMod(&m, c->l_dest[l], c->l_amt[l], c->l_val[l], 0);
    AddMod(&m, c->e2_dest, c->e2_amt, v->e2, 1);

    for (int o = 0; o < 2; o++) {
        const Wavetable *t = &wt[o];
        if (!c->osc_on[o] || !t->data || c->osc_lvl[o] <= 0.0001f) continue;
        float pos = c->osc_pos[o] + m.pos[o];
        if (pos < 0.0f) pos = 0.0f;
        if (pos > 1.0f) pos = 1.0f;
        v->pos_disp[o] = pos;
        float fp = pos * (float)(t->frames - 1);
        int f0 = (int)fp;
        float ff = fp - (float)f0;
        int f1 = (f0 + 1 < t->frames) ? f0 + 1 : f0;
        int two = (f1 != f0 && ff > 0.0005f);

        float base_note = v->note + c->osc_tune[o] + m.pitch;
        int U = c->osc_uni[o];
        float pan_c = (c->osc_pan[o] - 0.5f) * 2.0f + m.pan;
        float gnorm = c->osc_lvl[o] / sqrtf((float)U) * (1.0f / 32768.0f);

        for (int u = 0; u < U; u++) {
            float off = (U > 1) ? (-1.0f + 2.0f * (float)u / (float)(U - 1)) : 0.0f;
            float hz = NoteHz(base_note + off * c->osc_det[o] * 0.5f);
            float inc = hz / FS;
            if (inc >= 0.49f) continue;
            int L = 0;
            float h = 1024.0f * hz;
            while (L < WT_MIPS - 1 && h > 24000.0f) { h *= 0.5f; L++; }
            const float Nf = (float)(WT_N >> L);
            const short *p0 = WTFrame(t, L, f0);
            const short *p1 = WTFrame(t, L, f1);

            float pn = pan_c + off * 0.8f;
            if (pn < -1.0f) pn = -1.0f;
            if (pn > 1.0f) pn = 1.0f;
            float gL = gnorm * sqrtf(1.0f - pn);
            float gR = gnorm * sqrtf(1.0f + pn);

            float ph = v->ph[o][u];
            if (!two) {
                for (int s = 0; s < n; s++) {
                    float idx = ph * Nf;
                    int i = (int)idx;
                    float fr = idx - (float)i;
                    float a = (float)p0[i] + (float)(p0[i + 1] - p0[i]) * fr;
                    vL[s] += a * gL;
                    vR[s] += a * gR;
                    ph += inc;
                    if (ph >= 1.0f) ph -= 1.0f;
                }
            } else {
                for (int s = 0; s < n; s++) {
                    float idx = ph * Nf;
                    int i = (int)idx;
                    float fr = idx - (float)i;
                    float a = (float)p0[i] + (float)(p0[i + 1] - p0[i]) * fr;
                    float b = (float)p1[i] + (float)(p1[i + 1] - p1[i]) * fr;
                    a += (b - a) * ff;
                    vL[s] += a * gL;
                    vR[s] += a * gR;
                    ph += inc;
                    if (ph >= 1.0f) ph -= 1.0f;
                }
            }
            v->ph[o][u] = ph;
        }
    }

    if (c->sub_lvl > 0.0001f) {
        float inc = NoteHz(v->note - 12.0f + m.pitch) / FS;
        float g = c->sub_lvl * 0.8f;
        float ph = v->sub_ph;
        for (int s = 0; s < n; s++) {
            float x;
            if (c->sub_shape == 0) x = SinLU(ph);
            else if (c->sub_shape == 1) x = 4.0f * fabsf(ph - 0.5f) - 1.0f;
            else x = (ph < 0.5f) ? 0.7f : -0.7f;
            vL[s] += x * g;
            vR[s] += x * g;
            ph += inc;
            if (ph >= 1.0f) ph -= 1.0f;
        }
        v->sub_ph = ph;
    }

    if (c->noise_lvl > 0.0001f) {
        float g = c->noise_lvl * 0.5f;
        for (int s = 0; s < n; s++) {
            float x = (RandA() * 2.0f - 1.0f) * g;
            vL[s] += x;
            vR[s] += x;
        }
    }

    // ---- filtro SVF (TPT) ----
    float a1 = 0, a2 = 0, a3 = 0, k = 2.0f, b1 = 0, b2 = 0, b3 = 0;
    const float k2 = 1.414f;
    float dg = 1.0f, dnorm = 1.0f;
    int use_drive = c->flt_drive > 0.001f;
    if (c->flt_on) {
        float cn = c->flt_cut + m.cut + c->flt_key * (v->note - 60.0f) * (1.0f / 12.0f) * (1.0f / 9.9658f);
        if (cn < 0.0f) cn = 0.0f;
        if (cn > 1.0f) cn = 1.0f;
        v->cut_disp = cn;
        float hz = CutHz(cn);
        if (hz > 18000.0f) hz = 18000.0f;
        float g = tanf(M_PI_F * hz / FS);
        k = 2.0f - 1.96f * c->flt_res;
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
        b1 = 1.0f / (1.0f + g * (g + k2));
        b2 = g * b1;
        b3 = g * b2;
        dg = 1.0f + c->flt_drive * 8.0f;
        dnorm = 1.0f / (1.0f + c->flt_drive * 1.5f);
    }

    float amp_mod = m.amp;
    for (int s = 0; s < n; s++) {
        float x[2] = { vL[s], vR[s] };
        if (c->flt_on) {
            for (int ch = 0; ch < 2; ch++) {
                float dry = x[ch];
                float in = use_drive ? Sat(dry * dg) * dnorm : dry;
                float v3 = in - v->ic2[ch][0];
                float v1 = a1 * v->ic1[ch][0] + a2 * v3;
                float v2 = v->ic2[ch][0] + a2 * v->ic1[ch][0] + a3 * v3;
                v->ic1[ch][0] = 2.0f * v1 - v->ic1[ch][0];
                v->ic2[ch][0] = 2.0f * v2 - v->ic2[ch][0];
                float y;
                if (c->flt_type == 0) y = v2;
                else if (c->flt_type == 1) {
                    float w3 = v2 - v->ic2[ch][1];
                    float w1 = b1 * v->ic1[ch][1] + b2 * w3;
                    float w2 = v->ic2[ch][1] + b2 * v->ic1[ch][1] + b3 * w3;
                    v->ic1[ch][1] = 2.0f * w1 - v->ic1[ch][1];
                    v->ic2[ch][1] = 2.0f * w2 - v->ic2[ch][1];
                    y = w2;
                } else if (c->flt_type == 2) y = in - k * v1 - v2;
                else y = v1 * k;
                x[ch] = dry + (y - dry) * c->flt_mix;
            }
        }
        EnvTick(&v->e1_stage, &v->e1, &c->e1);
        EnvTick(&v->e2_stage, &v->e2, &c->e2);
        float amp = v->e1 * v->vel * amp_mod;
        busL[s] += x[0] * amp;
        busR[s] += x[1] * amp;
    }
    for (int ch = 0; ch < 2; ch++)
        for (int st = 0; st < 2; st++) {
            v->ic1[ch][st] = Undenorm(v->ic1[ch][st]);
            v->ic2[ch][st] = Undenorm(v->ic2[ch][st]);
        }
    if (v->e1_stage == ST_IDLE) {
        v->active = 0;
        v->gate = 0;
        v->owner = OWN_NONE;
    }
}

// ---- Efeitos globais ----
#define MAX_DELAY_BUFFER 66200
static float delay_buf_L[MAX_DELAY_BUFFER], delay_buf_R[MAX_DELAY_BUFFER];
static int delay_wp = 0;
static float delay_tone_L = 0.0f, delay_tone_R = 0.0f;
static float delay_from = 16537.0f, delay_to = 16537.0f, delay_fade = 1.0f;

#define CHO_BUF 2048
static float cho_buf_L[CHO_BUF], cho_buf_R[CHO_BUF];
static int cho_wp = 0;
static float cho_ph = 0.0f;

static const int COMB_LEN[4] = {1116, 1188, 1277, 1356};
static const int AP_LEN[2] = {556, 441};
#define REV_SPREAD 23
static float comb_buf[2][4][1400];
static int comb_pos[2][4];
static float comb_lp[2][4];
static float ap_buf[2][2][600];
static int ap_pos[2][2];

static float dist_lp_L = 0.0f, dist_lp_R = 0.0f;

static float sm_dist_amt = 0, sm_cho_amt = 0, sm_dly_amt = 0, sm_rev_amt = 0;
static float sm_dist_drive = 0.3f, sm_dist_mix = 0.5f, sm_cho_mix = 0.35f, sm_cho_depth = 0.5f;
static float sm_dly_fb = 0.35f, sm_dly_mix = 0.25f, sm_rev_mix = 0.25f, sm_rev_fb = 0.85f;
static float sm_master = 0.7f;
static int dsp_ready = 0;

static inline float Slew(float s, float t) { return s + (t - s) * 0.0025f; }

static inline void ReadDelay(float back, float *l, float *r) {
    float rp = (float)delay_wp - back;
    while (rp < 0.0f) rp += (float)MAX_DELAY_BUFFER;
    int i0 = (int)rp;
    if (i0 >= MAX_DELAY_BUFFER) i0 -= MAX_DELAY_BUFFER;
    int i1 = i0 + 1;
    if (i1 >= MAX_DELAY_BUFFER) i1 = 0;
    float f = rp - (float)(int)rp;
    *l = delay_buf_L[i0] + (delay_buf_L[i1] - delay_buf_L[i0]) * f;
    *r = delay_buf_R[i0] + (delay_buf_R[i1] - delay_buf_R[i0]) * f;
}

static inline float ChoRead(const float *buf, float back) {
    float rp = (float)cho_wp - back;
    if (rp < 0.0f) rp += (float)CHO_BUF;
    int i0 = (int)rp;
    float f = rp - (float)i0;
    i0 &= CHO_BUF - 1;
    int i1 = (i0 + 1) & (CHO_BUF - 1);
    return buf[i0] + (buf[i1] - buf[i0]) * f;
}

// ---- Estado do sequenciador / LFO (thread de audio) ----
static int seq_running = 0, seq_step = -1, seq_voice = -1;
static float seq_next = 0.0f, seq_gate_left = 0.0f;
static int hold_voice = -1, aud_voice = -1;
static float lfo_ph[2] = {0.0f, 0.25f}, lfo_sh[2] = {0.0f, 0.0f};

volatile float disp_pos[2] = {0.0f, 0.5f};
volatile float disp_cut = 0.62f;
volatile float disp_lfo_ph[2] = {0.0f, 0.0f};
volatile float disp_env1 = 0.0f;
float audio_cpu = 0.0f;

static float LfoValor(int shape, float ph, float sh) {
    switch (shape) {
        case 0: return SinLU(ph);
        case 1: return 1.0f - 4.0f * fabsf(ph - 0.5f);
        case 2: return 2.0f * ph - 1.0f;
        case 3: return (ph < 0.5f) ? 1.0f : -1.0f;
        default: return sh;
    }
}

static float NotaBase(void) {
    return (float)(PInt(P_SEQ_ROOT) + PInt(P_SEQ_TRANSP) * 12);
}

static void SeqProcess(int n) {
    int play = PInt(P_SEQ_PLAY);
    if (play && !seq_running) {
        seq_running = 1;
        seq_step = -1;
        seq_next = 0.0f;
    } else if (!play && seq_running) {
        seq_running = 0;
        if (VoiceValid(seq_voice, OWN_SEQ)) VoiceNoteOff(seq_voice);
        seq_voice = -1;
        current_seq_step = -1;
    }
    if (!seq_running) return;

    int bpm = PInt(P_SEQ_BPM);
    if (bpm < 20) bpm = 20;
    int res = PInt(P_SEQ_RES);
    if (res < 0) res = 0;
    if (res > 3) res = 3;
    float step_len = FS * 60.0f / (float)bpm * RES_BEATS[res];

    seq_next -= (float)n;
    if (seq_gate_left > 0.0f) {
        seq_gate_left -= (float)n;
        if (seq_gate_left <= 0.0f) {
            if (VoiceValid(seq_voice, OWN_SEQ)) VoiceNoteOff(seq_voice);
            seq_voice = -1;
        }
    }
    if (seq_next <= 0.0f) {
        seq_step = (seq_step + 1) & 15;
        seq_next += step_len;
        if (seq_next <= 0.0f) seq_next = step_len;
        if (VoiceValid(seq_voice, OWN_SEQ)) VoiceNoteOff(seq_voice);
        seq_voice = -1;
        if (seq_on[seq_step]) {
            float note = NotaBase() + floorf(seq_pitch[seq_step] + 0.5f);
            seq_voice = VoiceNoteOn(note, 0.9f, OWN_SEQ);
            seq_gate_left = step_len * PV(P_SEQ_GATE);
        }
        current_seq_step = seq_step;
    }
}

static void ReconciliarNotasFixas(void) {
    float note = NotaBase();
    if (PInt(P_SEQ_HOLD)) {
        if (!VoiceValid(hold_voice, OWN_HOLD)) hold_voice = VoiceNoteOn(note, 0.9f, OWN_HOLD);
        else if (voices[hold_voice].target != note) VoiceLegato(hold_voice, note);
    } else if (hold_voice >= 0) {
        if (VoiceValid(hold_voice, OWN_HOLD)) VoiceNoteOff(hold_voice);
        hold_voice = -1;
    }
    if (audition_down) {
        if (!VoiceValid(aud_voice, OWN_AUD)) aud_voice = VoiceNoteOn(note, 1.0f, OWN_AUD);
        else if (voices[aud_voice].target != note) VoiceLegato(aud_voice, note);
    } else if (aud_voice >= 0) {
        if (VoiceValid(aud_voice, OWN_AUD)) VoiceNoteOff(aud_voice);
        aud_voice = -1;
    }
}

static void PublicarCpu(u64 t0, int nframes) {
    if (nframes <= 0) return;
    u64 us = sceKernelGetSystemTimeWide() - t0;
    float budget = (float)nframes * (1000000.0f / FS);
    float load = (budget > 0.0f) ? ((float)us / budget) : 0.0f;
    if (load < 0.0f) load = 0.0f;
    if (load > 1.5f) load = 1.5f;
    audio_cpu += (load - audio_cpu) * 0.2f;
}

void WavetableAudioCallback(void *userdata, Uint8 *stream, int len) {
    u64 cpu_t0 = sceKernelGetSystemTimeWide();
    Sint16 *out = (Sint16 *)stream;
    int nframes = len / (int)(sizeof(Sint16) * 2);
    (void)userdata;
    if (nframes <= 0) return;

    // ---- snapshot dos parametros ----
    Ctx c;
    for (int o = 0; o < 2; o++) {
        c.osc_on[o] = PInt(OSCP(o, 0));
        c.osc_pos[o] = PV(OSCP(o, 1));
        c.osc_tune[o] = (float)(PInt(OSCP(o, 2)) * 12 + PInt(OSCP(o, 3))) + PV(OSCP(o, 4)) * 0.01f;
        c.osc_uni[o] = PInt(OSCP(o, 5));
        if (c.osc_uni[o] < 1) c.osc_uni[o] = 1;
        if (c.osc_uni[o] > MAX_UNI) c.osc_uni[o] = MAX_UNI;
        c.osc_det[o] = PV(OSCP(o, 6));
        c.osc_lvl[o] = PV(OSCP(o, 7));
        c.osc_pan[o] = PV(OSCP(o, 8));
    }
    c.sub_shape = PInt(P_SUB_SHAPE);
    c.sub_lvl = PV(P_SUB_LVL);
    c.noise_lvl = PV(P_NOISE_LVL);
    {
        float gt = GlideTime(PV(P_GLIDE));
        c.glide_k = (gt > 0.001f) ? 1.0f - expf(-(float)BLOCK / (gt * 0.3f * FS)) : 1.0f;
    }
    c.flt_on = PInt(P_FLT_ON);
    c.flt_type = PInt(P_FLT_TYPE);
    c.flt_cut = PV(P_FLT_CUT);
    c.flt_res = PV(P_FLT_RES);
    c.flt_drive = PV(P_FLT_DRIVE);
    c.flt_mix = PV(P_FLT_MIX);
    c.flt_key = PV(P_FLT_KEY);
    EnvCoefs(&c.e1, PV(P_E1_A), PV(P_E1_D), PV(P_E1_S), PV(P_E1_R));
    EnvCoefs(&c.e2, PV(P_E2_A), PV(P_E2_D), PV(P_E2_S), PV(P_E2_R));
    c.e2_dest = PInt(P_E2_DEST);
    c.e2_amt = PV(P_E2_AMT);
    c.l_dest[0] = PInt(P_L1_DEST);
    c.l_dest[1] = PInt(P_L2_DEST);
    c.l_amt[0] = PV(P_L1_AMT);
    c.l_amt[1] = PV(P_L2_AMT);
    int l_shape[2] = { PInt(P_L1_SHAPE), PInt(P_L2_SHAPE) };
    float l_hz[2] = { LfoHz(PV(P_L1_RATE)), LfoHz(PV(P_L2_RATE)) };

    float t_dist_amt = PInt(P_DIST_ON) ? 1.0f : 0.0f;
    float t_cho_amt = PInt(P_CHO_ON) ? 1.0f : 0.0f;
    float t_dly_amt = PInt(P_DLY_ON) ? 1.0f : 0.0f;
    float t_rev_amt = PInt(P_REV_ON) ? 1.0f : 0.0f;
    float t_dist_drive = PV(P_DIST_DRIVE);
    float t_dist_mix = PV(P_DIST_MIX);
    float dist_tone_c = 0.05f + PV(P_DIST_TONE) * 0.95f;
    float t_cho_mix = PV(P_CHO_MIX);
    float t_cho_depth = PV(P_CHO_DEPTH);
    float cho_inc = ChoHz(PV(P_CHO_RATE)) / FS;
    float t_dly_fb = PInt(P_DLY_ON) ? PV(P_DLY_FB) : 0.0f;
    float t_dly_mix = PV(P_DLY_MIX);
    float t_rev_mix = PV(P_REV_MIX);
    float t_rev_fb = PInt(P_REV_ON) ? (0.70f + PV(P_REV_SIZE) * 0.27f) : 0.0f;
    float rev_damp = 0.05f + PV(P_REV_DAMP) * 0.6f;
    float t_master = PV(P_MASTER);

    float tgt_delay = PV(P_DLY_TIME) * 0.001f * FS;
    if (tgt_delay < 1.0f) tgt_delay = 1.0f;
    if (tgt_delay > (float)(MAX_DELAY_BUFFER - 4)) tgt_delay = (float)(MAX_DELAY_BUFFER - 4);

    if (!dsp_ready) {
        sm_dist_amt = t_dist_amt; sm_cho_amt = t_cho_amt; sm_dly_amt = t_dly_amt; sm_rev_amt = t_rev_amt;
        sm_dist_drive = t_dist_drive; sm_dist_mix = t_dist_mix; sm_cho_mix = t_cho_mix; sm_cho_depth = t_cho_depth;
        sm_dly_fb = t_dly_fb; sm_dly_mix = t_dly_mix; sm_rev_mix = t_rev_mix; sm_rev_fb = t_rev_fb;
        sm_master = t_master;
        delay_from = delay_to = tgt_delay;
        delay_fade = 1.0f;
        dsp_ready = 1;
    } else if (delay_fade >= 1.0f && fabsf(tgt_delay - delay_from) > 2.0f) {
        delay_to = tgt_delay;
        delay_fade = 0.0f;
    }

    ReconciliarNotasFixas();

    for (int off = 0; off < nframes; off += BLOCK) {
        int n = nframes - off;
        if (n > BLOCK) n = BLOCK;

        SeqProcess(n);

        for (int l = 0; l < 2; l++) {
            c.l_val[l] = LfoValor(l_shape[l], lfo_ph[l], lfo_sh[l]);
            lfo_ph[l] += l_hz[l] * (float)n / FS;
            if (lfo_ph[l] >= 1.0f) {
                lfo_ph[l] -= 1.0f;
                lfo_sh[l] = RandA() * 2.0f - 1.0f;
            }
        }

        float busL[BLOCK], busR[BLOCK];
        memset(busL, 0, sizeof(float) * (size_t)n);
        memset(busR, 0, sizeof(float) * (size_t)n);
        for (int i = 0; i < MAX_VOICES; i++) {
            if (voices[i].active) RenderVoice(&voices[i], n, busL, busR, &c);
        }

        for (int s = 0; s < n; s++) {
            sm_dist_amt = Slew(sm_dist_amt, t_dist_amt);
            sm_cho_amt = Slew(sm_cho_amt, t_cho_amt);
            sm_dly_amt = Slew(sm_dly_amt, t_dly_amt);
            sm_rev_amt = Slew(sm_rev_amt, t_rev_amt);
            sm_dist_drive = Slew(sm_dist_drive, t_dist_drive);
            sm_dist_mix = Slew(sm_dist_mix, t_dist_mix);
            sm_cho_mix = Slew(sm_cho_mix, t_cho_mix);
            sm_cho_depth = Slew(sm_cho_depth, t_cho_depth);
            sm_dly_fb = Slew(sm_dly_fb, t_dly_fb);
            sm_dly_mix = Slew(sm_dly_mix, t_dly_mix);
            sm_rev_mix = Slew(sm_rev_mix, t_rev_mix);
            sm_rev_fb = Slew(sm_rev_fb, t_rev_fb);
            sm_master = Slew(sm_master, t_master);

            float L = busL[s] * 0.6f;
            float R = busR[s] * 0.6f;

            // DISTORCAO
            if (sm_dist_amt > 0.0005f) {
                float g = 1.0f + sm_dist_drive * 24.0f;
                float mk = 1.0f / (1.0f + sm_dist_drive * 2.0f);
                float dL = Sat(L * g) * mk;
                float dR = Sat(R * g) * mk;
                dist_lp_L = Undenorm(dist_lp_L + dist_tone_c * (dL - dist_lp_L));
                dist_lp_R = Undenorm(dist_lp_R + dist_tone_c * (dR - dist_lp_R));
                float yL = L + (dist_lp_L - L) * sm_dist_mix;
                float yR = R + (dist_lp_R - R) * sm_dist_mix;
                L += (yL - L) * sm_dist_amt;
                R += (yR - R) * sm_dist_amt;
            }

            // CHORUS
            {
                cho_buf_L[cho_wp] = L;
                cho_buf_R[cho_wp] = R;
                if (sm_cho_amt > 0.0005f) {
                    float depth = 30.0f + sm_cho_depth * 220.0f;
                    float ph2 = cho_ph + 0.25f;
                    if (ph2 >= 1.0f) ph2 -= 1.0f;
                    float wL = ChoRead(cho_buf_L, 530.0f + SinLU(cho_ph) * depth);
                    float wR = ChoRead(cho_buf_R, 530.0f + SinLU(ph2) * depth);
                    float mx = sm_cho_mix * sm_cho_amt * 0.7f;
                    L += (wL - L) * mx;
                    R += (wR - R) * mx;
                }
                cho_wp = (cho_wp + 1) & (CHO_BUF - 1);
                cho_ph += cho_inc;
                if (cho_ph >= 1.0f) cho_ph -= 1.0f;
            }

            // DELAY (troca de tempo com crossfade)
            {
                float dL, dR;
                ReadDelay(delay_from, &dL, &dR);
                if (delay_fade < 1.0f) {
                    float dL2, dR2;
                    ReadDelay(delay_to, &dL2, &dR2);
                    dL += (dL2 - dL) * delay_fade;
                    dR += (dR2 - dR) * delay_fade;
                    delay_fade += 1.0f / 2048.0f;
                    if (delay_fade >= 1.0f) {
                        delay_fade = 1.0f;
                        delay_from = delay_to;
                    }
                }
                delay_tone_L = Undenorm(delay_tone_L + 0.35f * (dL - delay_tone_L));
                delay_tone_R = Undenorm(delay_tone_R + 0.35f * (dR - delay_tone_R));
                float wL = L * sm_dly_amt + delay_tone_L * sm_dly_fb;
                float wR = R * sm_dly_amt + delay_tone_R * sm_dly_fb;
                if (!(wL < 4.0f && wL > -4.0f)) wL = 0.0f;
                if (!(wR < 4.0f && wR > -4.0f)) wR = 0.0f;
                delay_buf_L[delay_wp] = Undenorm(wL);
                delay_buf_R[delay_wp] = Undenorm(wR);
                delay_wp++;
                if (delay_wp >= MAX_DELAY_BUFFER) delay_wp = 0;
                L += delay_tone_L * sm_dly_mix * sm_dly_amt;
                R += delay_tone_R * sm_dly_mix * sm_dly_amt;
            }

            // REVERB (combs + allpass)
            if (sm_rev_amt > 0.0005f || sm_rev_fb > 0.001f) {
                float in = (L + R) * 0.5f * sm_rev_amt * 0.12f;
                float outc[2];
                for (int ch = 0; ch < 2; ch++) {
                    float acc = 0.0f;
                    for (int k = 0; k < 4; k++) {
                        int len = COMB_LEN[k] + ch * REV_SPREAD;
                        int p = comb_pos[ch][k];
                        float o = comb_buf[ch][k][p];
                        comb_lp[ch][k] = Undenorm(o + (comb_lp[ch][k] - o) * rev_damp);
                        comb_buf[ch][k][p] = Undenorm(in + comb_lp[ch][k] * sm_rev_fb);
                        if (++p >= len) p = 0;
                        comb_pos[ch][k] = p;
                        acc += o;
                    }
                    for (int k = 0; k < 2; k++) {
                        int len = AP_LEN[k] + ch * REV_SPREAD;
                        int p = ap_pos[ch][k];
                        float bo = ap_buf[ch][k][p];
                        float o = -acc + bo;
                        ap_buf[ch][k][p] = Undenorm(acc + bo * 0.5f);
                        if (++p >= len) p = 0;
                        ap_pos[ch][k] = p;
                        acc = o;
                    }
                    outc[ch] = acc;
                }
                L += outc[0] * sm_rev_mix * 1.6f;
                R += outc[1] * sm_rev_mix * 1.6f;
            }

            float fl = Sat(L * sm_master * 1.4f) * 32000.0f;
            float fr = Sat(R * sm_master * 1.4f) * 32000.0f;
            out[(off + s) * 2] = (Sint16)fl;
            out[(off + s) * 2 + 1] = (Sint16)fr;
        }
    }

    // ---- dados para a interface ----
    {
        int newest = -1;
        unsigned int best_age = 0;
        for (int i = 0; i < MAX_VOICES; i++) {
            if (voices[i].active && voices[i].age >= best_age) { best_age = voices[i].age; newest = i; }
        }
        if (newest >= 0) {
            disp_pos[0] = voices[newest].pos_disp[0];
            disp_pos[1] = voices[newest].pos_disp[1];
            disp_cut = voices[newest].cut_disp;
            disp_env1 = voices[newest].e1;
        } else {
            Mods m;
            m.pos[0] = m.pos[1] = m.cut = m.pitch = m.pan = 0.0f;
            m.amp = 1.0f;
            for (int l = 0; l < 2; l++) AddMod(&m, c.l_dest[l], c.l_amt[l], c.l_val[l], 0);
            for (int o = 0; o < 2; o++) {
                float p = c.osc_pos[o] + m.pos[o];
                disp_pos[o] = p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p);
            }
            float cc = c.flt_cut + m.cut;
            disp_cut = cc < 0.0f ? 0.0f : (cc > 1.0f ? 1.0f : cc);
            disp_env1 = 0.0f;
        }
        disp_lfo_ph[0] = lfo_ph[0];
        disp_lfo_ph[1] = lfo_ph[1];
    }
    PublicarCpu(cpu_t0, nframes);
}

// =======================================================
// UI: PALETA INSPIRADA NO SERUM
// =======================================================
#define C_BG        16, 19, 24
#define C_ACCENT    92, 184, 255
#define C_AMBER     242, 176, 60
#define C_TEXT      226, 232, 240
#define C_LABEL     150, 170, 196
#define C_DIMTXT    104, 116, 134

enum { BTN_SLATE = 0, BTN_BLUE, BTN_AMBER, BTN_DIM, BTN_DIM_FOCUS, BTN_ORANGE };

static int CornerInset(int dy, int h) {
    int e = (dy < h - 1 - dy) ? dy : (h - 1 - dy);
    if (e == 0) return 2;
    if (e == 1) return 1;
    return 0;
}

static void SoftFill(SDL_Renderer *r, int x, int y, int w, int h,
                     int tr, int tg, int tb, int br, int bg, int bb) {
    if (h < 1 || w < 1) return;
    for (int dy = 0; dy < h; dy++) {
        int d = (h > 1) ? (dy * 256) / (h - 1) : 0;
        int cr = tr + ((br - tr) * d) / 256;
        int cg = tg + ((bg - tg) * d) / 256;
        int cb = tb + ((bb - tb) * d) / 256;
        int ins = (h >= 8 && w >= 8) ? CornerInset(dy, h) : 0;
        SDL_SetRenderDrawColor(r, (Uint8)cr, (Uint8)cg, (Uint8)cb, 255);
        SDL_RenderDrawLine(r, x + ins, y + dy, x + w - 1 - ins, y + dy);
    }
}

static void SoftOutline(SDL_Renderer *r, int x, int y, int w, int h, int cr, int cg, int cb) {
    if (h < 8 || w < 8) return;
    SDL_SetRenderDrawColor(r, (Uint8)cr, (Uint8)cg, (Uint8)cb, 255);
    for (int dy = 0; dy < h; dy++) {
        int ins = CornerInset(dy, h);
        if (dy == 0 || dy == h - 1) {
            SDL_RenderDrawLine(r, x + ins, y + dy, x + w - 1 - ins, y + dy);
        } else {
            SDL_RenderDrawPoint(r, x + ins, y + dy);
            SDL_RenderDrawPoint(r, x + w - 1 - ins, y + dy);
        }
    }
}

static void SoftButton(SDL_Renderer *r, int x, int y, int w, int h, int style) {
    int tr, tg, tb, br, bg, bb, or_, og, ob, hl = 1;
    switch (style) {
        case BTN_AMBER:
            tr = 246; tg = 192; tb = 72;  br = 212; bg = 146; bb = 30;
            or_ = 255; og = 236; ob = 186; break;
        case BTN_ORANGE:
            tr = 238; tg = 112; tb = 48;  br = 196; bg = 72;  bb = 20;
            or_ = 255; og = 176; ob = 120; break;
        case BTN_BLUE:
            tr = 64;  tg = 126; tb = 196; br = 38;  bg = 82;  bb = 142;
            or_ = 116; og = 176; ob = 240; break;
        case BTN_DIM:
            tr = 34;  tg = 38;  tb = 46;  br = 27;  bg = 30;  bb = 37;
            or_ = 54; og = 60;  ob = 72; hl = 0; break;
        case BTN_DIM_FOCUS:
            tr = 44;  tg = 46;  tb = 52;  br = 32;  bg = 34;  bb = 40;
            or_ = 242; og = 150; ob = 40; hl = 0; break;
        default: // BTN_SLATE
            tr = 54;  tg = 61;  tb = 74;  br = 39;  bg = 44;  bb = 54;
            or_ = 74; og = 84;  ob = 102; break;
    }
    SoftFill(r, x, y, w, h, tr, tg, tb, br, bg, bb);
    if (hl && h >= 10 && w >= 12) {
        int lr = tr + 36; if (lr > 255) lr = 255;
        int lg = tg + 36; if (lg > 255) lg = 255;
        int lb = tb + 36; if (lb > 255) lb = 255;
        SDL_SetRenderDrawColor(r, (Uint8)lr, (Uint8)lg, (Uint8)lb, 255);
        SDL_RenderDrawLine(r, x + 3, y + 1, x + w - 4, y + 1);
    }
    SoftOutline(r, x, y, w, h, or_, og, ob);
}

static void Painel(SDL_Renderer *r, int x, int y, int w, int h, const char *title) {
    SoftFill(r, x, y, w, h, 34, 39, 48, 26, 30, 37);
    SoftOutline(r, x, y, w, h, 58, 66, 80);
    if (title) DrawTextCustom(r, x + 6, y + 5, title, C_ACCENT, 1);
}

static void Visor(SDL_Renderer *r, int x, int y, int w, int h) {
    SoftFill(r, x, y, w, h, 12, 15, 20, 8, 10, 14);
    SoftOutline(r, x, y, w, h, 44, 52, 64);
}

static float Clamp01(float n) {
    if (n < 0.0f) return 0.0f;
    if (n > 1.0f) return 1.0f;
    return n;
}

static void DrawScreenArc(SDL_Renderer *r, int cx, int cy, int rad, float a0, float sweep, int segs) {
    if (segs < 1 || rad < 1) return;
    float step = sweep / (float)segs;
    int px = cx + (int)(cosf(a0) * (float)rad);
    int py = cy - (int)(sinf(a0) * (float)rad);
    for (int i = 1; i <= segs; i++) {
        float a = a0 + step * (float)i;
        int x = cx + (int)(cosf(a) * (float)rad);
        int y = cy - (int)(sinf(a) * (float)rad);
        SDL_RenderDrawLine(r, px, py, x, y);
        px = x;
        py = y;
    }
}

static void FillDisc(SDL_Renderer *r, int cx, int cy, int rad) {
    if (rad < 1) return;
    for (int dy = -rad; dy <= rad; dy++) {
        int half = (int)(sqrtf((float)(rad * rad - dy * dy)) + 0.5f);
        SDL_RenderDrawLine(r, cx - half, cy + dy, cx + half, cy + dy);
    }
}

static void RenderKnob(SDL_Renderer *r, int cx, int cy, const char *name, const char *val,
                       float norm, int bipolar, int focused, int enabled) {
    norm = Clamp01(norm);
    const float a0 = 225.0f * M_PI_F / 180.0f;
    const float sweep = -270.0f * M_PI_F / 180.0f;
    const int rad = 10;
    const int segs = 18;

    // corpo do knob
    SDL_SetRenderDrawColor(r, enabled ? 40 : 30, enabled ? 45 : 33, enabled ? 56 : 40, 255);
    FillDisc(r, cx, cy, rad - 3);

    if (focused) {
        SDL_SetRenderDrawColor(r, C_AMBER, 255);
        DrawScreenArc(r, cx, cy, rad + 3, 0.0f, 2.0f * M_PI_F, 24);
    }

    SDL_SetRenderDrawColor(r, enabled ? 62 : 44, enabled ? 70 : 48, enabled ? 86 : 58, 255);
    DrawScreenArc(r, cx, cy, rad, a0, sweep, segs);
    DrawScreenArc(r, cx, cy, rad - 1, a0, sweep, segs);

    float from = bipolar ? 0.5f : 0.0f;
    float lo = (norm < from) ? norm : from;
    float hi = (norm < from) ? from : norm;
    int vs = (int)((hi - lo) * (float)segs + 0.5f);
    if (vs > 0) {
        if (!enabled) SDL_SetRenderDrawColor(r, 70, 92, 114, 255);
        else if (focused) SDL_SetRenderDrawColor(r, C_AMBER, 255);
        else SDL_SetRenderDrawColor(r, C_ACCENT, 255);
        DrawScreenArc(r, cx, cy, rad, a0 + sweep * lo, sweep * (hi - lo), vs);
        DrawScreenArc(r, cx, cy, rad - 1, a0 + sweep * lo, sweep * (hi - lo), vs);
    }

    float ang = a0 + sweep * norm;
    int nx = cx + (int)(cosf(ang) * (float)(rad - 3));
    int ny = cy - (int)(sinf(ang) * (float)(rad - 3));
    if (enabled) SDL_SetRenderDrawColor(r, 255, 255, 255, 255);
    else SDL_SetRenderDrawColor(r, 120, 128, 140, 255);
    SDL_RenderDrawLine(r, cx, cy, nx, ny);

    if (enabled) {
        DrawCentered(r, cx, cy - rad - 12, name, C_LABEL);
        DrawCentered(r, cx, cy + rad + 5, val, C_TEXT);
    } else {
        DrawCentered(r, cx, cy - rad - 12, name, C_DIMTXT);
        DrawCentered(r, cx, cy + rad + 5, val, C_DIMTXT);
    }
}

static void RenderCard(SDL_Renderer *r, int x, int y, int w, int h, const char *title,
                       const char *val, int focused, int active, int enabled) {
    int style;
    if (!enabled) style = focused ? BTN_DIM_FOCUS : BTN_DIM;
    else if (focused) style = BTN_AMBER;
    else style = active ? BTN_BLUE : BTN_SLATE;
    SoftButton(r, x, y, w, h, style);

    Uint8 tr, tg, tb, vr, vg, vb;
    if (!enabled) { tr = 100; tg = 108; tb = 122; vr = 130; vg = 138; vb = 150; }
    else if (focused) { tr = 120; tg = 70; tb = 14; vr = 52; vg = 26; vb = 6; }
    else { tr = 160; tg = 184; tb = 210; vr = 255; vg = 255; vb = 255; }

    if (h < 24) {
        int ty = y + (h - 7) / 2;
        DrawTextCustom(r, x + 7, ty, title, tr, tg, tb, 1);
        DrawTextCustom(r, x + w - 7 - TextW(val), ty, val, vr, vg, vb, 1);
    } else {
        DrawTextCustom(r, x + 8, y + 5, title, tr, tg, tb, 1);
        DrawTextCustom(r, x + 8, y + h - 12, val, vr, vg, vb, 1);
    }
}

static void ToggleDisc(SDL_Renderer *r, int cx, int cy, int rad) { FillDisc(r, cx, cy, rad); }

static void DrawToggle(SDL_Renderer *r, int x, int y, int w, int rr, int on, int focused) {
    int cy = y + rr + 1;
    int lx = x + rr + 1;
    int rx = x + w - 1 - rr - 1;
    if (on) { if (focused) SDL_SetRenderDrawColor(r, 150, 100, 20, 255); else SDL_SetRenderDrawColor(r, 40, 90, 150, 255); }
    else SDL_SetRenderDrawColor(r, 70, 78, 92, 255);
    ToggleDisc(r, lx, cy, rr + 1);
    ToggleDisc(r, rx, cy, rr + 1);
    SDL_Rect ob = { lx, y, rx - lx + 1, 2 * rr + 3 };
    SDL_RenderFillRect(r, &ob);
    if (on) SDL_SetRenderDrawColor(r, focused ? 255 : 150, focused ? 236 : 210, focused ? 180 : 255, 255);
    else SDL_SetRenderDrawColor(r, 20, 23, 29, 255);
    ToggleDisc(r, lx, cy, rr);
    ToggleDisc(r, rx, cy, rr);
    SDL_Rect ib = { lx, y + 1, rx - lx + 1, 2 * rr + 1 };
    SDL_RenderFillRect(r, &ib);
    int tr = rr - 2;
    int tcx = on ? rx : lx;
    if (on) { if (focused) SDL_SetRenderDrawColor(r, 150, 90, 14, 255); else SDL_SetRenderDrawColor(r, 30, 80, 140, 255); }
    else SDL_SetRenderDrawColor(r, 120, 128, 142, 255);
    ToggleDisc(r, tcx, cy, tr);
}

static void RenderToggleCompact(SDL_Renderer *r, int x, int y, int w, int h, const char *name, int on, int focused) {
    int style;
    if (on) style = focused ? BTN_AMBER : BTN_SLATE;
    else style = focused ? BTN_DIM_FOCUS : BTN_DIM;
    SoftButton(r, x, y, w, h, style);
    Uint8 sr = on ? 235 : 130, sg = on ? 240 : 138, sb = on ? 248 : 150;
    if (focused && on) { sr = 60; sg = 30; sb = 10; }
    DrawTextCustom(r, x + 7, y + (h - 7) / 2, name, sr, sg, sb, 1);
    DrawToggle(r, x + w - 30 - 6, y + (h - 11) / 2, 30, 4, on, focused);
}

static void RenderFxSwitch(SDL_Renderer *r, int x, int y, int w, int h, const char *name, const char *info, int on, int focused) {
    int style;
    if (on) style = focused ? BTN_AMBER : BTN_BLUE;
    else style = focused ? BTN_DIM_FOCUS : BTN_DIM;
    SoftButton(r, x, y, w, h, style);
    Uint8 sr = on ? 255 : 140, sg = on ? 255 : 148, sb = on ? 255 : 160;
    if (focused && on) { sr = 60; sg = 30; sb = 10; }
    DrawTextCustom(r, x + 8, y + 5, "FX", sr, sg, sb, 1);
    DrawTextCustom(r, x + 8, y + 18, name, sr, sg, sb, 1);
    DrawTextCustom(r, x + 8, y + 32, info, sr, sg, sb, 1);
    DrawToggle(r, x + w - 34 - 6, y + (h - 15) / 2, 34, 6, on, focused);
}

// ---- Visor 3D da wavetable (estilo Serum) ----
static void RenderWTDisplay(SDL_Renderer *r, int o, int x, int y, int w, int h, int on, int pending) {
    Visor(r, x, y, w, h);
    const Wavetable *t = &wt[o];
    if (!t->data) {
        DrawCentered(r, x + w / 2, y + h / 2 - 4, "SEM TABELA", C_DIMTXT);
        return;
    }
    const int L = 5;              // 64 pontos por frame
    const int NP = WT_N >> L;
    int F = t->frames;
    int K = (F < 18) ? F : 18;
    float dxp = (F > 1) ? 34.0f : 0.0f;
    float dyp = (F > 1) ? 18.0f : 0.0f;
    float ww = (float)(w - 12) - dxp;
    float amp = ((float)h - 10.0f - dyp) * 0.5f;
    SDL_Point pts[64];

    SDL_SetRenderDrawColor(r, 26, 32, 42, 255);
    SDL_RenderDrawLine(r, x + 6, y + h - 5 - (int)amp, x + 6 + (int)ww, y + h - 5 - (int)amp);

    for (int kk = K - 1; kk >= 0; kk--) {
        int fi = (K > 1) ? (kk * (F - 1)) / (K - 1) : 0;
        float d = (K > 1) ? (float)kk / (float)(K - 1) : 0.0f;
        float ox = (float)(x + 6) + d * dxp;
        float base = (float)(y + h - 5) - amp - d * dyp;
        const short *p = WTFrame(t, L, fi);
        for (int i = 0; i < NP; i++) {
            pts[i].x = (int)(ox + (float)i * ww / (float)(NP - 1));
            pts[i].y = (int)(base - (float)p[i] * (1.0f / 32768.0f) * amp);
        }
        int c = 46 + (int)((1.0f - d) * 40.0f);
        if (on && !pending) SDL_SetRenderDrawColor(r, (Uint8)(c * 4 / 10), (Uint8)(c * 9 / 10), (Uint8)(c * 3 / 2), 255);
        else SDL_SetRenderDrawColor(r, (Uint8)c, (Uint8)c, (Uint8)(c + 6), 255);
        SDL_RenderDrawLines(r, pts, NP);
    }

    // frame atual (com modulacao) em destaque
    float pos = disp_pos[o];
    if (!PInt(OSCP(o, 0))) pos = PV(OSCP(o, 1));
    float fp = Clamp01(pos) * (float)(F - 1);
    int f0 = (int)fp;
    int f1 = (f0 + 1 < F) ? f0 + 1 : f0;
    float ff = fp - (float)f0;
    float d = (F > 1) ? Clamp01(pos) : 0.0f;
    float ox = (float)(x + 6) + d * dxp;
    float base = (float)(y + h - 5) - amp - d * dyp;
    const short *p0 = WTFrame(t, L, f0);
    const short *p1 = WTFrame(t, L, f1);
    for (int i = 0; i < NP; i++) {
        float s = (float)p0[i] + (float)(p1[i] - p0[i]) * ff;
        pts[i].x = (int)(ox + (float)i * ww / (float)(NP - 1));
        pts[i].y = (int)(base - s * (1.0f / 32768.0f) * amp);
    }
    if (on && !pending) SDL_SetRenderDrawColor(r, 150, 215, 255, 255);
    else SDL_SetRenderDrawColor(r, 170, 176, 186, 255);
    SDL_RenderDrawLines(r, pts, NP);
    for (int i = 0; i < NP; i++) pts[i].y += 1;
    SDL_RenderDrawLines(r, pts, NP);

    char buf[24];
    snprintf(buf, sizeof(buf), "%d/%d", f0 + 1, F);
    DrawTextCustom(r, x + w - 6 - TextW(buf), y + h - 11, buf, C_DIMTXT, 1);
}

// ---- Curva do filtro ----
static void RenderFilterCurve(SDL_Renderer *r, int x, int y, int w, int h) {
    Visor(r, x, y, w, h);
    int on = PInt(P_FLT_ON);
    int type = PInt(P_FLT_TYPE);
    float res = PV(P_FLT_RES);
    float fc = CutHz(disp_cut);
    float k = 2.0f - 1.96f * res;

    SDL_SetRenderDrawColor(r, 26, 32, 42, 255);
    const float marks[3] = {100.0f, 1000.0f, 10000.0f};
    for (int i = 0; i < 3; i++) {
        int gx = x + 2 + (int)(log10f(marks[i] / 20.0f) / 3.0f * (float)(w - 4));
        SDL_RenderDrawLine(r, gx, y + 2, gx, y + h - 3);
    }
    float top_db = 24.0f, range_db = 60.0f;
    int zero_y = y + 3 + (int)(top_db / range_db * (float)(h - 6));
    SDL_RenderDrawLine(r, x + 2, zero_y, x + w - 3, zero_y);

    SDL_Point pts[480];
    int np = 0;
    for (int i = 0; i < w - 4 && np < 480; i++) {
        float f = 20.0f * powf(1000.0f, (float)i / (float)(w - 5));
        float rr = f / fc;
        float a = 1.0f - rr * rr;
        float den = sqrtf(a * a + (k * rr) * (k * rr));
        float mag;
        if (!on) mag = 1.0f;
        else if (type == 0) mag = 1.0f / den;
        else if (type == 1) mag = (1.0f / den) / sqrtf(a * a + (1.414f * rr) * (1.414f * rr));
        else if (type == 2) mag = (rr * rr) / den;
        else mag = (k * rr) / den;
        float db = 20.0f * log10f(mag + 1.0e-6f);
        if (db > top_db) db = top_db;
        if (db < top_db - range_db) db = top_db - range_db;
        int py = y + 3 + (int)((top_db - db) / range_db * (float)(h - 6));
        int px = x + 2 + i;
        if (on) SDL_SetRenderDrawColor(r, 24, 52, 82, 255);
        else SDL_SetRenderDrawColor(r, 30, 34, 40, 255);
        SDL_RenderDrawLine(r, px, py, px, y + h - 3);
        pts[np].x = px;
        pts[np].y = py;
        np++;
    }
    if (on) SDL_SetRenderDrawColor(r, 150, 215, 255, 255);
    else SDL_SetRenderDrawColor(r, 110, 118, 130, 255);
    SDL_RenderDrawLines(r, pts, np);

    DrawTextCustom(r, x + 6, y + 5, "100", C_DIMTXT, 1);
    DrawTextCustom(r, x + 2 + (int)(log10f(1000.0f / 20.0f) / 3.0f * (float)(w - 4)) + 4, y + 5, "1K", C_DIMTXT, 1);
    DrawTextCustom(r, x + 2 + (int)(log10f(10000.0f / 20.0f) / 3.0f * (float)(w - 4)) + 4, y + 5, "10K", C_DIMTXT, 1);
}

// ---- Grafico de envelope ADSR ----
static void RenderEnvGraph(SDL_Renderer *r, int x, int y, int w, int h, int pa, int pd, int ps, int pr, float live) {
    Visor(r, x, y, w, h);
    float wa = sqrtf(EnvTime(PV(pa)));
    float wd = sqrtf(EnvTime(PV(pd)));
    float wr = sqrtf(EnvTime(PV(pr)));
    float ws = 0.30f * (wa + wd + wr) + 0.15f;
    float tot = wa + wd + ws + wr;
    float sc = (float)(w - 12) / tot;
    float s = PV(ps);
    int x0 = x + 6, yb = y + h - 5, yt = y + 6;
    float hh = (float)(yb - yt);
    SDL_Point pts[40];
    int np = 0;
    pts[np].x = x0; pts[np].y = yb; np++;
    float xa = (float)x0 + wa * sc;
    pts[np].x = (int)xa; pts[np].y = yt; np++;
    for (int i = 1; i <= 12; i++) {
        float t = (float)i / 12.0f;
        float e = s + (1.0f - s) * expf(-4.0f * t);
        if (i == 12) e = s;
        pts[np].x = (int)(xa + wd * sc * t);
        pts[np].y = (int)((float)yb - e * hh);
        np++;
    }
    float xs = xa + wd * sc + ws * sc;
    pts[np].x = (int)xs; pts[np].y = (int)((float)yb - s * hh); np++;
    for (int i = 1; i <= 12; i++) {
        float t = (float)i / 12.0f;
        float e = s * expf(-5.0f * t);
        if (i == 12) e = 0.0f;
        pts[np].x = (int)(xs + wr * sc * t);
        pts[np].y = (int)((float)yb - e * hh);
        np++;
    }
    SDL_SetRenderDrawColor(r, 24, 52, 82, 255);
    for (int i = 1; i < np; i++) {
        for (int px = pts[i - 1].x; px < pts[i].x; px++) {
            float t = (float)(px - pts[i - 1].x) / (float)(pts[i].x - pts[i - 1].x);
            int py = pts[i - 1].y + (int)((float)(pts[i].y - pts[i - 1].y) * t);
            SDL_RenderDrawLine(r, px, py, px, yb);
        }
    }
    SDL_SetRenderDrawColor(r, 150, 215, 255, 255);
    SDL_RenderDrawLines(r, pts, np);
    SDL_SetRenderDrawColor(r, C_AMBER, 255);
    int nodes[4] = {1, 13, 14, np - 1};
    for (int i = 0; i < 4; i++) {
        SDL_Rect q = { pts[nodes[i]].x - 1, pts[nodes[i]].y - 1, 3, 3 };
        SDL_RenderFillRect(r, &q);
    }
    if (live > 0.001f) {
        int ly = (int)((float)yb - live * hh);
        SDL_SetRenderDrawColor(r, C_AMBER, 255);
        SDL_RenderDrawLine(r, x + w - 8, ly, x + w - 4, ly);
    }
}

// ---- Grafico do LFO ----
static void RenderLfoGraph(SDL_Renderer *r, int x, int y, int w, int h, int shape, float ph, float amt) {
    Visor(r, x, y, w, h);
    int yc = y + h / 2;
    float amp = (float)(h - 10) * 0.5f;
    SDL_SetRenderDrawColor(r, 26, 32, 42, 255);
    SDL_RenderDrawLine(r, x + 3, yc, x + w - 4, yc);
    SDL_Point pts[160];
    int np = 0;
    int ww = w - 10;
    if (ww > 159) ww = 159;
    for (int i = 0; i <= ww; i++) {
        float p = (float)i / (float)ww;
        float sh = 0.0f;
        if (shape == 4) {
            unsigned int hsh = (unsigned int)(p * 8.0f) * 2654435761u;
            sh = (float)((hsh >> 16) & 255) / 127.5f - 1.0f;
        }
        float v = LfoValor(shape, p >= 1.0f ? 0.9999f : p, sh);
        pts[np].x = x + 5 + i;
        pts[np].y = yc - (int)(v * amp);
        np++;
    }
    if (amt > 0.001f) SDL_SetRenderDrawColor(r, 150, 215, 255, 255);
    else SDL_SetRenderDrawColor(r, 90, 100, 114, 255);
    SDL_RenderDrawLines(r, pts, np);
    int pi = (int)(ph * (float)ww);
    if (pi < 0) pi = 0;
    if (pi > ww) pi = ww;
    SDL_SetRenderDrawColor(r, C_AMBER, 255);
    SDL_RenderDrawLine(r, x + 5 + pi, y + 3, x + 5 + pi, y + h - 4);
    FillDisc(r, pts[pi].x, pts[pi].y, 2);
}

static void RenderSeqStep(SDL_Renderer *r, int x, int y, int w, int h, int pitch, int is_active, int is_focused, int is_current) {
    int style;
    if (is_active) style = is_focused ? BTN_AMBER : BTN_BLUE;
    else style = is_focused ? BTN_DIM_FOCUS : BTN_DIM;
    SoftButton(r, x, y, w, h, style);
    if (is_current) {
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, 255, 255, 255, 60);
        SDL_Rect box = {x + 1, y + 1, w - 2, h - 2};
        SDL_RenderFillRect(r, &box);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(r, C_AMBER, 255);
        SDL_RenderDrawLine(r, x + 4, y + h - 2, x + w - 5, y + h - 2);
    }
    char buf[8];
    snprintf(buf, sizeof(buf), "%+d", pitch);
    if (pitch == 0) snprintf(buf, sizeof(buf), "0");
    if (!is_active) DrawCentered(r, x + w / 2, y + (h - 7) / 2, buf, 90, 98, 112);
    else if (is_focused) DrawCentered(r, x + w / 2, y + (h - 7) / 2, buf, 52, 24, 6);
    else DrawCentered(r, x + w / 2, y + (h - 7) / 2, buf, 255, 255, 255);
}

// =======================================================
// ITENS DE INTERFACE (layout + navegacao espacial)
// =======================================================
enum { IT_KNOB = 0, IT_CARD, IT_TOGGLE, IT_FXBIG, IT_TABLE, IT_STEP, IT_ACTION };
enum { ACT_RANDOM = 0 };

typedef struct {
    int type, param, xparam, enparam, info;
    int x, y, w, h;
    const char *label;
} Item;

#define MAX_ITEMS 64
#define NUM_TABS 5
static Item items[MAX_ITEMS];
static int item_count = 0;
int active_tab = 0;
static int sel_tab[NUM_TABS] = {0, 0, 0, 0, 0};

static const char *TAB_NAMES[NUM_TABS] = {"OSCILADORES", "FILTRO", "MODULACAO", "EFEITOS", "SEQUENCIADOR"};

static Item *AddItem(int type, int param, int x, int y, int w, int h, const char *label) {
    if (item_count >= MAX_ITEMS) return &items[MAX_ITEMS - 1];
    Item *it = &items[item_count++];
    it->type = type;
    it->param = param;
    it->xparam = -1;
    it->enparam = -1;
    it->info = -1;
    it->x = x;
    it->y = y;
    it->w = w;
    it->h = h;
    it->label = label;
    return it;
}

static Item *AddKnob(int param, int cx, int cy, int enparam) {
    Item *it = AddItem(IT_KNOB, param, cx - 22, cy - 22, 44, 44, NULL);
    it->enparam = enparam;
    it->xparam = enparam;
    return it;
}

static const int FX_ON[4] = {P_DIST_ON, P_CHO_ON, P_DLY_ON, P_REV_ON};

static void AddFxStrip(int y) {
    for (int e = 0; e < 4; e++) AddItem(IT_TOGGLE, FX_ON[e], 4 + e * 119, y, 115, 20, P[FX_ON[e]].name);
}

static void BuildItems(int tab) {
    item_count = 0;
    if (tab == 0) {
        for (int o = 0; o < 2; o++) {
            int px = o ? 242 : 4, py = 32;
            AddItem(IT_TOGGLE, OSCP(o, 0), px + 4, py + 4, 80, 18, P[OSCP(o, 0)].name);
            Item *t = AddItem(IT_TABLE, -1, px + 88, py + 4, 142, 18, NULL);
            t->info = o;
            int en = OSCP(o, 0);
            for (int k = 0; k < 4; k++) AddKnob(OSCP(o, 1 + k), px + 30 + k * 56, py + 110, en);
            for (int k = 0; k < 4; k++) AddKnob(OSCP(o, 5 + k), px + 30 + k * 56, py + 156, en);
        }
        Item *sub = AddItem(IT_CARD, P_SUB_LVL, 4, 214, 115, 28, NULL);
        sub->xparam = P_SUB_SHAPE;
        AddItem(IT_CARD, P_NOISE_LVL, 123, 214, 115, 28, NULL);
        AddItem(IT_CARD, P_GLIDE, 242, 214, 115, 28, NULL);
        AddItem(IT_CARD, P_MASTER, 361, 214, 115, 28, NULL);
        AddFxStrip(248);
    } else if (tab == 1) {
        AddItem(IT_TOGGLE, P_FLT_ON, 8, 36, 92, 18, "FILTRO");
        Item *ty = AddItem(IT_CARD, P_FLT_TYPE, 104, 36, 116, 18, NULL);
        ty->xparam = P_FLT_TYPE;
        const int fk[5] = {P_FLT_CUT, P_FLT_RES, P_FLT_DRIVE, P_FLT_MIX, P_FLT_KEY};
        for (int k = 0; k < 5; k++) AddKnob(fk[k], 36 + k * 58, 210, P_FLT_ON);
        const int ek[4] = {P_E1_A, P_E1_D, P_E1_S, P_E1_R};
        for (int k = 0; k < 4; k++) AddKnob(ek[k], 330 + k * 40, 210, -1);
        AddFxStrip(248);
    } else if (tab == 2) {
        for (int col = 0; col < 3; col++) {
            int x = 4 + col * 159;
            if (col == 0) {
                Item *d = AddItem(IT_CARD, P_E2_DEST, x + 4, 112, 146, 22, NULL);
                d->xparam = P_E2_DEST;
                AddKnob(P_E2_A, x + 27, 166, -1);
                AddKnob(P_E2_D, x + 77, 166, -1);
                AddKnob(P_E2_S, x + 127, 166, -1);
                AddKnob(P_E2_R, x + 52, 212, -1);
                AddKnob(P_E2_AMT, x + 102, 212, -1);
            } else {
                int l = col - 1;
                int pd = l ? P_L2_DEST : P_L1_DEST;
                int ps = l ? P_L2_SHAPE : P_L1_SHAPE;
                Item *d = AddItem(IT_CARD, pd, x + 4, 112, 146, 22, NULL);
                d->xparam = pd;
                AddKnob(l ? P_L2_RATE : P_L1_RATE, x + 52, 166, -1);
                AddKnob(l ? P_L2_AMT : P_L1_AMT, x + 102, 166, -1);
                Item *s = AddItem(IT_CARD, ps, x + 4, 202, 146, 22, NULL);
                s->xparam = ps;
            }
        }
        AddFxStrip(248);
    } else if (tab == 3) {
        const int fxk[4][3] = {
            {P_DIST_DRIVE, P_DIST_TONE, P_DIST_MIX},
            {P_CHO_RATE, P_CHO_DEPTH, P_CHO_MIX},
            {P_DLY_TIME, P_DLY_FB, P_DLY_MIX},
            {P_REV_SIZE, P_REV_DAMP, P_REV_MIX}
        };
        for (int e = 0; e < 4; e++) {
            int bx = (e % 2) ? 242 : 4;
            int by = 34 + (e / 2) * 86;
            for (int k = 0; k < 3; k++) AddKnob(fxk[e][k], bx + 92 + k * 52, by + 46, FX_ON[e]);
        }
        const int info[4] = {P_DIST_DRIVE, P_CHO_DEPTH, P_DLY_TIME, P_REV_SIZE};
        for (int e = 0; e < 4; e++) {
            Item *it = AddItem(IT_FXBIG, FX_ON[e], 4 + e * 119, 212, 115, 52, P[FX_ON[e]].name);
            it->info = info[e];
        }
    } else {
        AddItem(IT_CARD, P_SEQ_BPM, 4, 34, 115, 28, NULL);
        AddItem(IT_CARD, P_SEQ_ROOT, 123, 34, 115, 28, NULL);
        AddItem(IT_CARD, P_SEQ_GATE, 242, 34, 115, 28, NULL);
        Item *rs = AddItem(IT_CARD, P_SEQ_RES, 361, 34, 115, 28, NULL);
        rs->xparam = P_SEQ_RES;
        for (int i = 0; i < 16; i++) {
            int row = i / 8, col = i % 8;
            Item *st = AddItem(IT_STEP, -1, 11 + col * 58, 70 + row * 30, 52, 26, NULL);
            st->info = i;
        }
        Item *pl = AddItem(IT_CARD, P_SEQ_PLAY, 4, 212, 115, 30, "TOCAR (START)");
        pl->xparam = P_SEQ_PLAY;
        Item *hd = AddItem(IT_CARD, P_SEQ_HOLD, 123, 212, 115, 30, "SEGURAR");
        hd->xparam = P_SEQ_HOLD;
        AddItem(IT_CARD, P_SEQ_TRANSP, 242, 212, 115, 30, NULL);
        Item *ac = AddItem(IT_ACTION, -1, 361, 212, 115, 30, "ALEATORIO");
        ac->info = ACT_RANDOM;
        AddFxStrip(248);
    }
}

static void Navegar(int dx, int dy) {
    int cur = sel_tab[active_tab];
    if (cur < 0 || cur >= item_count) { sel_tab[active_tab] = 0; return; }
    Item *a = &items[cur];
    float acx = (float)a->x + (float)a->w * 0.5f, acy = (float)a->y + (float)a->h * 0.5f;
    int best = -1;
    float best_score = 1.0e9f;
    for (int j = 0; j < item_count; j++) {
        if (j == cur) continue;
        Item *b = &items[j];
        float bcx = (float)b->x + (float)b->w * 0.5f, bcy = (float)b->y + (float)b->h * 0.5f;
        float primary, gap, ctr;
        if (dx != 0) {
            primary = (bcx - acx) * (float)dx;
            if (primary < 4.0f) continue;
            float lo = (float)((a->y > b->y) ? a->y : b->y);
            float hi = (float)((a->y + a->h < b->y + b->h) ? a->y + a->h : b->y + b->h);
            gap = (lo < hi) ? 0.0f : lo - hi;
            if (gap > 24.0f) continue;   // nao pula para outra linha
            ctr = fabsf(bcy - acy);
        } else {
            primary = (bcy - acy) * (float)dy;
            if (primary < 4.0f) continue;
            float lo = (float)((a->x > b->x) ? a->x : b->x);
            float hi = (float)((a->x + a->w < b->x + b->w) ? a->x + a->w : b->x + b->w);
            gap = (lo < hi) ? 0.0f : lo - hi;
            if (gap > 60.0f) continue;
            ctr = fabsf(bcx - acx);
        }
        float score = primary + gap * 4.0f + ctr * 0.3f;
        if (score < best_score) { best_score = score; best = j; }
    }
    if (best >= 0) sel_tab[active_tab] = best;
}

// =======================================================
// ESTADO DA INTERFACE
// =======================================================
static int browser_open = 0, browser_osc = 0, browser_index = 0;
static float wt_browse[2] = {0.0f, 0.0f};
static int wt_browse_pending[2] = {0, 0};
static Uint32 wt_browse_tick = 0;
static char status_msg[48] = "";
static Uint32 status_until = 0;
static const char *loading_msg = NULL;

static void Status(const char *msg) {
    strncpy(status_msg, msg, sizeof(status_msg) - 1);
    status_msg[sizeof(status_msg) - 1] = 0;
    status_until = SDL_GetTicks() + 2200;
}

static void RenderHeader(SDL_Renderer *r) {
    for (int hy = 0; hy < 28; hy++) {
        SDL_SetRenderDrawColor(r, (Uint8)(42 - hy / 2), (Uint8)(48 - hy / 2), (Uint8)(58 - hy / 2), 255);
        SDL_RenderDrawLine(r, 0, hy, SCREEN_WIDTH - 1, hy);
    }
    SDL_SetRenderDrawColor(r, 60, 110, 170, 255);
    SDL_RenderDrawLine(r, 0, 28, SCREEN_WIDTH - 1, 28);

    DrawTextCustom(r, 10, 6, TAB_NAMES[active_tab], C_ACCENT, 1);
    // indicador de abas (L / R)
    for (int i = 0; i < NUM_TABS; i++) {
        int cx = 12 + i * 9;
        if (i == active_tab) { SDL_SetRenderDrawColor(r, C_ACCENT, 255); FillDisc(r, cx, 20, 2); }
        else { SDL_SetRenderDrawColor(r, 70, 80, 96, 255); SDL_Rect q = {cx - 1, 19, 3, 3}; SDL_RenderFillRect(r, &q); }
    }

    if (status_msg[0] && SDL_GetTicks() < status_until) {
        DrawTextCustom(r, 110, 10, status_msg, C_AMBER, 1);
    } else {
        DrawTextCustom(r, 110, 10, "RAMONA WT", 200, 208, 220, 1);
        // transporte
        int tx = 196;
        if (PInt(P_SEQ_PLAY)) { SDL_SetRenderDrawColor(r, 110, 220, 140, 255); DrawTriangle(r, tx + 4, 13, 5, 1); }
        else { SDL_SetRenderDrawColor(r, 110, 118, 130, 255); SDL_Rect q = {tx, 9, 8, 8}; SDL_RenderFillRect(r, &q); }
        if (PInt(P_SEQ_HOLD)) DrawTextCustom(r, tx + 14, 10, "HOLD", C_AMBER, 1);
    }

    int cpu_pct = (int)(audio_cpu * 100.0f + 0.5f);
    if (cpu_pct < 0) cpu_pct = 0;
    if (cpu_pct > 150) cpu_pct = 150;
    char cpu_buf[12];
    snprintf(cpu_buf, sizeof(cpu_buf), "CPU %d%%", cpu_pct);
    Uint8 cr = 92, cg = 184, cb = 255;
    if (cpu_pct >= 80) { cr = 230; cg = 80; cb = 40; }
    else if (cpu_pct >= 50) { cr = 242; cg = 176; cb = 60; }
    const char *ver = "VER 1.0";
    int bar_slot = 40;
    int bar_x = SCREEN_WIDTH - 10 - bar_slot;
    int cpu_x = bar_x - 6 - TextW(cpu_buf);
    int ver_x = cpu_x - 14 - TextW(ver);
    DrawTextCustom(r, ver_x, 10, ver, C_DIMTXT, 1);
    DrawTextCustom(r, cpu_x, 10, cpu_buf, cr, cg, cb, 1);
    int bar_w = (cpu_pct > 100) ? bar_slot : (cpu_pct * bar_slot) / 100;
    SDL_Rect cpu_bg = { bar_x, 11, bar_slot, 6 };
    SDL_SetRenderDrawColor(r, 20, 24, 30, 255);
    SDL_RenderFillRect(r, &cpu_bg);
    if (bar_w > 0) {
        SDL_Rect cpu_fg = { bar_x, 11, bar_w, 6 };
        SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
        SDL_RenderFillRect(r, &cpu_fg);
    }
}

static void RenderDecoracao(SDL_Renderer *r) {
    if (active_tab == 0) {
        for (int o = 0; o < 2; o++) {
            int px = o ? 242 : 4;
            Painel(r, px, 32, 234, 178, NULL);
            int on = PInt(OSCP(o, 0));
            int pend = wt_browse_pending[o];
            RenderWTDisplay(r, o, px + 4, 58, 226, 56, on, pend);
        }
    } else if (active_tab == 1) {
        Painel(r, 4, 32, 300, 212, NULL);
        RenderFilterCurve(r, 8, 58, 292, 118);
        Painel(r, 308, 32, 168, 212, "ENV 1  AMP");
        RenderEnvGraph(r, 312, 50, 160, 126, P_E1_A, P_E1_D, P_E1_S, P_E1_R, disp_env1);
    } else if (active_tab == 2) {
        const char *titles[3] = {"ENV 2", "LFO 1", "LFO 2"};
        for (int col = 0; col < 3; col++) {
            int x = 4 + col * 159;
            Painel(r, x, 32, 154, 212, titles[col]);
            if (col == 0) {
                RenderEnvGraph(r, x + 4, 48, 146, 58, P_E2_A, P_E2_D, P_E2_S, P_E2_R, 0.0f);
            } else {
                int l = col - 1;
                RenderLfoGraph(r, x + 4, 48, 146, 58, PInt(l ? P_L2_SHAPE : P_L1_SHAPE), disp_lfo_ph[l],
                               PV(l ? P_L2_AMT : P_L1_AMT) * (PInt(l ? P_L2_DEST : P_L1_DEST) != D_NONE));
            }
        }
    } else if (active_tab == 3) {
        for (int e = 0; e < 4; e++) {
            int bx = (e % 2) ? 242 : 4;
            int by = 34 + (e / 2) * 86;
            Painel(r, bx, by, 234, 80, NULL);
            int on = PInt(FX_ON[e]);
            if (on) DrawTextCustom(r, bx + 10, by + 36, P[FX_ON[e]].name, C_ACCENT, 1);
            else DrawTextCustom(r, bx + 10, by + 36, P[FX_ON[e]].name, C_DIMTXT, 1);
        }
    } else if (active_tab == 4) {
        // mini piano-roll dos passos
        int x = 8, y = 132, w = 464, h = 62;
        Visor(r, x, y, w, h);
        int cw = w / 16;
        int cur = current_seq_step;
        SDL_SetRenderDrawColor(r, 26, 32, 42, 255);
        int mid = y + h / 2;
        SDL_RenderDrawLine(r, x + 2, mid, x + w - 3, mid);
        for (int i = 0; i < 16; i++) {
            int bx = x + 2 + i * cw;
            if (i == cur) {
                SDL_SetRenderDrawColor(r, 40, 46, 58, 255);
                SDL_Rect q = { bx, y + 2, cw - 1, h - 4 };
                SDL_RenderFillRect(r, &q);
            }
            if (!seq_on[i]) continue;
            int p = (int)floorf(seq_pitch[i] + 0.5f);
            int py = mid - (p * (h / 2 - 6)) / 24;
            if (i == cur) SDL_SetRenderDrawColor(r, C_AMBER, 255);
            else SDL_SetRenderDrawColor(r, C_ACCENT, 255);
            SDL_Rect nb = { bx + 3, py - 2, cw - 7, 5 };
            SDL_RenderFillRect(r, &nb);
        }
        char buf[64];
        char nb[8];
        FormatParam(P_SEQ_ROOT, nb, sizeof(nb));
        snprintf(buf, sizeof(buf), "SELECT DURACAO  TRIANG SEGURA  QUADR TESTA %s", nb);
        DrawCentered(r, SCREEN_WIDTH / 2, 200, buf, C_DIMTXT);
    }
}

static void RenderItem(SDL_Renderer *r, Item *it, int focused) {
    char val[32];
    switch (it->type) {
        case IT_KNOB: {
            Param *p = &P[it->param];
            FormatParam(it->param, val, sizeof(val));
            float norm = (p->val - p->min) / (p->max - p->min);
            int bip = (p->kind == K_BIP || p->kind == K_INT || p->kind == K_CENTS || p->kind == K_PAN);
            int en = (it->enparam < 0) || PInt(it->enparam);
            RenderKnob(r, it->x + it->w / 2, it->y + it->h / 2, it->label ? it->label : p->name, val, norm, bip, focused, en);
        } break;
        case IT_CARD: {
            Param *p = &P[it->param];
            char title[32];
            FormatParam(it->param, val, sizeof(val));
            const char *name = it->label ? it->label : p->name;
            if (it->xparam >= 0 && it->xparam != it->param && P[it->xparam].kind == K_CHOICE) {
                char ch[16];
                FormatParam(it->xparam, ch, sizeof(ch));
                snprintf(title, sizeof(title), "%s %s", name, ch);
            } else {
                snprintf(title, sizeof(title), "%s", name);
            }
            int active = (p->kind == K_BOOL) ? PInt(it->param) : 0;
            int en = (it->enparam < 0) || PInt(it->enparam);
            if (p->kind == K_BOOL && !PInt(it->param)) en = 0;
            RenderCard(r, it->x, it->y, it->w, it->h, title, val, focused, active, en);
        } break;
        case IT_TOGGLE:
            RenderToggleCompact(r, it->x, it->y, it->w, it->h, it->label, PInt(it->param), focused);
            break;
        case IT_FXBIG: {
            FormatParam(it->info, val, sizeof(val));
            RenderFxSwitch(r, it->x, it->y, it->w, it->h, it->label, val, PInt(it->param), focused);
        } break;
        case IT_TABLE: {
            int o = it->info;
            char shown[40];
            if (wt_browse_pending[o] && wt_file_count > 0) {
                int idx = (int)floorf(wt_browse[o] + 0.5f);
                char nm[32];
                NomeVisivel(nm, sizeof(nm), wt_files[idx], 16, 1);
                snprintf(shown, sizeof(shown), "*%s", nm);
            } else {
                snprintf(shown, sizeof(shown), "%.17s", wt[o].data ? wt[o].name : "---");
            }
            int style = focused ? BTN_AMBER : BTN_SLATE;
            SoftButton(r, it->x, it->y, it->w, it->h, style);
            if (focused) {
                DrawTextCustom(r, it->x + 6, it->y + 6, shown, 52, 26, 6, 1);
                DrawTextCustom(r, it->x + it->w - 12, it->y + 6, ">", 52, 26, 6, 1);
            } else {
                DrawTextCustom(r, it->x + 6, it->y + 6, shown, 255, 255, 255, 1);
                DrawTextCustom(r, it->x + it->w - 12, it->y + 6, ">", C_LABEL, 1);
            }
        } break;
        case IT_STEP: {
            int i = it->info;
            RenderSeqStep(r, it->x, it->y, it->w, it->h, (int)floorf(seq_pitch[i] + 0.5f), seq_on[i], focused, current_seq_step == i);
        } break;
        case IT_ACTION:
            RenderCard(r, it->x, it->y, it->w, it->h, it->label, "X GERA", focused, 0, 1);
            break;
    }
}

static void RenderBrowser(SDL_Renderer *r) {
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 6, 8, 12, 180);
    SDL_Rect shade = { 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT };
    SDL_RenderFillRect(r, &shade);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);

    int bx = 40, by = 34, bw = 400, bh = 212;
    SoftFill(r, bx, by, bw, bh, 40, 46, 58, 26, 30, 38);
    SoftOutline(r, bx, by, bw, bh, C_ACCENT);

    char title[48];
    snprintf(title, sizeof(title), "WAVETABLES - OSC %c", browser_osc ? 'B' : 'A');
    DrawTextCustom(r, bx + 14, by + 9, title, C_ACCENT, 1);
    char cnt[16];
    snprintf(cnt, sizeof(cnt), "%d/%d", wt_file_count ? browser_index + 1 : 0, wt_file_count);
    DrawTextCustom(r, bx + bw - 14 - TextW(cnt), by + 9, cnt, C_LABEL, 1);
    SDL_SetRenderDrawColor(r, 60, 70, 88, 255);
    SDL_RenderDrawLine(r, bx + 12, by + 22, bx + bw - 13, by + 22);
    SDL_RenderDrawLine(r, bx + 12, by + bh - 24, bx + bw - 13, by + bh - 24);

    if (wt_file_count <= 0) {
        DrawTextCustom(r, bx + 16, by + 34, "NENHUM WAV EM /WAVETABLES", 255, 255, 255, 1);
    } else {
        const int visible = 10;
        int start = browser_index - visible / 2;
        if (start + visible > wt_file_count) start = wt_file_count - visible;
        if (start < 0) start = 0;
        for (int i = 0; i < visible && start + i < wt_file_count; i++) {
            int idx = start + i;
            int y = by + 28 + i * 16;
            int focused = (idx == browser_index);
            int loaded = (wt[browser_osc].file_idx == idx);
            if (focused) SoftButton(r, bx + 12, y - 1, bw - 34, 15, BTN_AMBER);
            char line[48];
            NomeVisivel(line, sizeof(line), wt_files[idx], 44, 0);
            if (focused) DrawTextCustom(r, bx + 22, y + 3, line, 52, 26, 6, 1);
            else if (loaded) DrawTextCustom(r, bx + 22, y + 3, line, C_ACCENT, 1);
            else DrawTextCustom(r, bx + 22, y + 3, line, 220, 226, 234, 1);
        }
        // barra de rolagem
        int track_y = by + 28, track_h = visible * 16 - 2;
        SDL_SetRenderDrawColor(r, 30, 34, 42, 255);
        SDL_Rect tr = { bx + bw - 18, track_y, 4, track_h };
        SDL_RenderFillRect(r, &tr);
        int th = track_h * visible / (wt_file_count > visible ? wt_file_count : visible);
        if (th < 6) th = 6;
        int ty = track_y + (wt_file_count > 1 ? (track_h - th) * browser_index / (wt_file_count - 1) : 0);
        SDL_SetRenderDrawColor(r, C_ACCENT, 255);
        SDL_Rect tq = { bx + bw - 18, ty, 4, th };
        SDL_RenderFillRect(r, &tq);
    }
    DrawTextCustom(r, bx + 14, by + bh - 16, "X CARREGA  O FECHA  ESQ/DIR PAGINA", C_LABEL, 1);
}

static void RenderLoading(SDL_Renderer *r) {
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 6, 8, 12, 170);
    SDL_Rect shade = { 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT };
    SDL_RenderFillRect(r, &shade);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    SoftFill(r, 120, 112, 240, 48, 44, 50, 62, 30, 34, 42);
    SoftOutline(r, 120, 112, 240, 48, C_AMBER);
    DrawCentered(r, SCREEN_WIDTH / 2, 122, "CARREGANDO", C_AMBER);
    DrawCentered(r, SCREEN_WIDTH / 2, 140, loading_msg, C_TEXT);
}

void RenderizarInterface(SDL_Renderer *r) {
    SDL_SetRenderDrawColor(r, C_BG, 255);
    SDL_RenderClear(r);
    RenderHeader(r);
    BuildItems(active_tab);
    if (sel_tab[active_tab] >= item_count) sel_tab[active_tab] = 0;
    RenderDecoracao(r);
    for (int i = 0; i < item_count; i++) RenderItem(r, &items[i], i == sel_tab[active_tab] && !browser_open);
    if (browser_open) RenderBrowser(r);
    if (loading_msg) RenderLoading(r);
    SDL_RenderPresent(r);
}

// =======================================================
// ACOES
// =======================================================
static SDL_Renderer *g_renderer = NULL;

static void CarregarComAviso(int o, int idx) {
    if (idx < 0 || idx >= wt_file_count) return;
    char nm[40];
    NomeVisivel(nm, sizeof(nm), wt_files[idx], 30, 0);
    loading_msg = nm;
    if (g_renderer) RenderizarInterface(g_renderer);
    int ok = CarregarWavetable(o, idx);
    loading_msg = NULL;
    if (!ok) Status("ERRO AO ABRIR TABELA");
    wt_browse[o] = (float)(wt[o].file_idx >= 0 ? wt[o].file_idx : 0);
    wt_browse_pending[o] = 0;
}

static void AleatorizarSequencia(void) {
    static const int escala[8] = {0, 3, 5, 7, 10, 12, -5, 15};
    for (int i = 0; i < 16; i++) {
        seq_on[i] = (rand() % 100) < 62;
        seq_pitch[i] = (float)escala[rand() % 8];
    }
    seq_on[0] = 1;
    seq_pitch[0] = 0.0f;
}

static void AcionarItem(Item *it) {
    switch (it->type) {
        case IT_KNOB:
            if (it->xparam >= 0) CiclarParam(it->xparam);
            break;
        case IT_CARD:
            if (it->xparam >= 0) CiclarParam(it->xparam);
            else P[it->param].val = P[it->param].def;
            break;
        case IT_TOGGLE:
        case IT_FXBIG:
            CiclarParam(it->param);
            break;
        case IT_TABLE:
            browser_osc = it->info;
            browser_index = (wt[it->info].file_idx >= 0) ? wt[it->info].file_idx : 0;
            browser_open = 1;
            break;
        case IT_STEP:
            seq_on[it->info] = !seq_on[it->info];
            break;
        case IT_ACTION:
            if (it->info == ACT_RANDOM) AleatorizarSequencia();
            break;
    }
}

static void ResetarItem(Item *it) {
    if ((it->type == IT_KNOB || it->type == IT_CARD) && it->param >= 0) {
        P[it->param].val = P[it->param].def;
    } else if (it->type == IT_STEP) {
        seq_pitch[it->info] = 0.0f;
    }
}

static void AjustarItem(Item *it, float stick, float frames) {
    // stick: -1..1 (ja com zona morta e curva)
    if (it->type == IT_KNOB || it->type == IT_CARD) {
        if (it->param < 0) return;
        AjustarParam(it->param, stick * P[it->param].speed * frames);
    } else if (it->type == IT_STEP) {
        int i = it->info;
        seq_pitch[i] += stick * 0.30f * frames;
        if (seq_pitch[i] > 24.0f) seq_pitch[i] = 24.0f;
        if (seq_pitch[i] < -24.0f) seq_pitch[i] = -24.0f;
    } else if (it->type == IT_TABLE && wt_file_count > 0) {
        int o = it->info;
        if (!wt_browse_pending[o]) wt_browse[o] = (float)(wt[o].file_idx >= 0 ? wt[o].file_idx : 0);
        wt_browse[o] += stick * 0.22f * frames;
        if (wt_browse[o] < 0.0f) wt_browse[o] = 0.0f;
        if (wt_browse[o] > (float)(wt_file_count - 1)) wt_browse[o] = (float)(wt_file_count - 1);
        wt_browse_pending[o] = ((int)floorf(wt_browse[o] + 0.5f) != wt[o].file_idx);
        wt_browse_tick = SDL_GetTicks();
    }
}

static void MudarAba(int dir) {
    active_tab += dir;
    if (active_tab < 0) active_tab = NUM_TABS - 1;
    if (active_tab >= NUM_TABS) active_tab = 0;
    browser_open = 0;
}

// =======================================================
// MAIN
// =======================================================
int main(int argc, char *argv[]) {
    SetupCallbacks();
    scePowerSetClockFrequency(333, 333, 166);
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    InitParams();
    InitFFT();
    for (int i = 0; i <= SIN_N; i++) sin_tab[i] = sinf(2.0f * M_PI_F * (float)i / (float)SIN_N);
    memset(voices, 0, sizeof(voices));
    memset(wt, 0, sizeof(wt));
    wt[0].file_idx = wt[1].file_idx = -1;
    srand(1234);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) sceKernelSleepThread();
    DefinirPastas(argc > 0 ? argv[0] : NULL);
    SDL_Window *window = SDL_CreateWindow("Ramona Wavetable", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, SCREEN_WIDTH, SCREEN_HEIGHT, 0);
    SDL_Renderer *renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    g_renderer = renderer;

    SDL_AudioSpec wanted_spec;
    SDL_zero(wanted_spec);
    wanted_spec.freq = 44100;
    wanted_spec.format = AUDIO_S16SYS;
    wanted_spec.channels = 2;
    wanted_spec.samples = 1024;
    wanted_spec.callback = WavetableAudioCallback;
    SDL_OpenAudio(&wanted_spec, NULL);

    // tabelas iniciais
    ListarWavetables();
    {
        const char *pref_a[3] = {"DA_FM_SYNBRASS1.wav", "DA_FM_SYNLEAD1_Mid.wav", NULL};
        const char *pref_b[3] = {"DA_FM_STRINGS1.wav", "DA_FM_EVOLUTION.wav", NULL};
        int ia = -1, ib = -1;
        for (int i = 0; pref_a[i] && ia < 0; i++) ia = ProcurarWavetable(pref_a[i]);
        for (int i = 0; pref_b[i] && ib < 0; i++) ib = ProcurarWavetable(pref_b[i]);
        if (ia < 0 && wt_file_count > 0) ia = 0;
        if (ib < 0 && wt_file_count > 1) ib = 1;
        if (ia >= 0) CarregarComAviso(0, ia);
        if (ib >= 0) CarregarComAviso(1, ib);
        if (!wt[0].data) TabelaBasica(0);
        if (!wt[1].data) TabelaBasica(1);
        if (wt_file_count == 0) Status("SEM PASTA WAVETABLES");
    }
    SDL_PauseAudio(0);

    SceCtrlData pad;
    unsigned int prev = 0;
    Uint32 last_tick = SDL_GetTicks();
    Uint32 repeat_tick = 0;

    while (!exit_request) {
        sceCtrlReadBufferPositive(&pad, 1);
        Uint32 now = SDL_GetTicks();
        float frames = (float)(now - last_tick) / 33.3f;
        if (frames > 3.0f) frames = 3.0f;
        last_tick = now;
        unsigned int btn = pad.Buttons;
        unsigned int pressed = btn & ~prev;

        // analogico vertical: zona morta + curva quadratica
        float stick = 0.0f;
        {
            float v = (128.0f - (float)pad.Ly) / 127.0f;
            float av = fabsf(v);
            if (av > 0.30f) {
                float m = (av - 0.30f) / 0.70f;
                if (m > 1.0f) m = 1.0f;
                stick = (v > 0.0f ? 1.0f : -1.0f) * m * m;
            }
        }

        if (browser_open) {
            audition_down = 0;
            int dir = 0;
            unsigned int held = btn & (PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT);
            if (pressed & held) { dir = 1; repeat_tick = now + 320; }
            else if (held && now >= repeat_tick) { dir = 1; repeat_tick = now + 55; }
            if (dir && wt_file_count > 0) {
                if (btn & PSP_CTRL_UP) browser_index--;
                if (btn & PSP_CTRL_DOWN) browser_index++;
                if (btn & PSP_CTRL_LEFT) browser_index -= 10;
                if (btn & PSP_CTRL_RIGHT) browser_index += 10;
                if (browser_index < 0) browser_index = 0;
                if (browser_index >= wt_file_count) browser_index = wt_file_count - 1;
            }
            if (stick != 0.0f && wt_file_count > 0) {
                static float acc = 0.0f;
                acc -= stick * 0.6f * frames;
                while (acc >= 1.0f && browser_index < wt_file_count - 1) { browser_index++; acc -= 1.0f; }
                while (acc <= -1.0f && browser_index > 0) { browser_index--; acc += 1.0f; }
                if (acc > 1.0f || acc < -1.0f) acc = 0.0f;
            }
            if (pressed & PSP_CTRL_CROSS) {
                browser_open = 0;
                if (wt_file_count > 0) CarregarComAviso(browser_osc, browser_index);
            }
            if (pressed & PSP_CTRL_CIRCLE) browser_open = 0;
        } else {
            BuildItems(active_tab);
            if (sel_tab[active_tab] >= item_count) sel_tab[active_tab] = 0;
            Item *cur = &items[sel_tab[active_tab]];

            if (pressed & PSP_CTRL_START) CiclarParam(P_SEQ_PLAY);
            if (pressed & PSP_CTRL_TRIANGLE) CiclarParam(P_SEQ_HOLD);
            if (pressed & PSP_CTRL_SELECT) CiclarParam(P_SEQ_RES);
            if (pressed & PSP_CTRL_CROSS) AcionarItem(cur);
            if (pressed & PSP_CTRL_CIRCLE) ResetarItem(cur);
            audition_down = (btn & PSP_CTRL_SQUARE) ? 1 : 0;

            if (pressed & PSP_CTRL_LEFT) Navegar(-1, 0);
            if (pressed & PSP_CTRL_RIGHT) Navegar(1, 0);
            if (pressed & PSP_CTRL_UP) Navegar(0, -1);
            if (pressed & PSP_CTRL_DOWN) Navegar(0, 1);

            if (stick != 0.0f) {
                BuildItems(active_tab);
                AjustarItem(&items[sel_tab[active_tab]], stick, frames);
            }

            if (pressed & PSP_CTRL_LTRIGGER) MudarAba(-1);
            if (pressed & PSP_CTRL_RTRIGGER) MudarAba(1);
        }

        // troca de tabela pelo analogico: carrega quando o stick para
        if (stick == 0.0f && now - wt_browse_tick > 450) {
            for (int o = 0; o < 2; o++) {
                if (wt_browse_pending[o]) {
                    int idx = (int)floorf(wt_browse[o] + 0.5f);
                    if (idx != wt[o].file_idx) CarregarComAviso(o, idx);
                    wt_browse_pending[o] = 0;
                }
            }
        }

        prev = btn;
        RenderizarInterface(renderer);
        SDL_Delay(16);
    }

    SDL_CloseAudio();
    for (int o = 0; o < 2; o++) if (wt[o].data) free(wt[o].data);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    sceKernelExitGame();
    return 0;
}
