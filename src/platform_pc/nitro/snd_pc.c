/*
 * snd_pc.c - the DS sound driver (ARM7 side) and its ARM9 API, in software
 * (milestone 6).
 *
 * On the DS, NitroSystem (NNS_Snd*, lib/NitroSystem/src/snd_*.c, unchanged)
 * sends SND_* commands to the ARM7, whose driver plays SSEQ sequences with
 * SBNK instruments and SWAR waves on 16 hardware channels. Here the SND_*
 * functions act on that driver directly, and the driver runs on SDL's audio
 * thread (pc_audio_set_mixer): the audio clock paces the music. Game-thread
 * calls take pc_audio_lock().
 *
 * Driver (GBATEK "DS Sound", SDAT/SSEQ format):
 *   - 16 players, 32 tracks, sequencer at 192 Hz with tempo/tempo ratio,
 *     all SSEQ commands (notes with tie/note-wait, calls, loops, jumps,
 *     variables, random/variable/conditional prefixes, volumes, pan,
 *     transpose, pitch bend, ADSR overrides, LFO, sweep, portamento);
 *   - instruments: PCM, PSG, noise, drum sets, key splits;
 *   - channels: PCM8, PCM16, IMA-ADPCM (with loop state), PSG duty, noise,
 *     DS envelope (attack/decay/sustain/release), priorities, locking;
 *   - direct channels (SND_SetupChannelPcm, wave out), alarms.
 * Not emulated: sound capture (HGSS never starts it: no reverb/effects).
 */
#include "nitro_pc.h"
#include "snd_pc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define powf   __builtin_powf

#define PLAYERS   16
#define TRACKS    32
#define CHANNELS  16
#define ALARMS    8
#define OUT_RATE  32768.0f
/* ARM7 sound frame: 2728 * 64 cycles of the 33.51 MHz bus -> ~192 Hz */
#define FRAME_SEC (2728.0f * 64.0f / 33513982.0f)
#define ARM7_CLOCK 16756991.0f
#define ENV_MIN    (-92544)   /* silence: -723 (1/10 dB) * 128 */

/* --------------------------------------------------------------- data */

/* volume 0..127 -> 1/10 dB (SNDi_DecibelSquareTable). The game also asks for
 * 128 (when a save is loaded, near places with a sound of their own): full volume, like
 * the zeros that follow the table on the DS. */
const s16 gPcSndDecibelSquareTable[256] = {
    -32768, -722, -721, -651, -601, -562, -530, -503, -480, -460, -442, -425, -410, -396, -383, -371,
    -360, -349, -339, -330, -321, -313, -305, -297, -289, -282, -276, -269, -263, -257, -251, -245,
    -239, -234, -229, -224, -219, -214, -210, -205, -201, -196, -192, -188, -184, -180, -176, -173,
    -169, -165, -162, -158, -155, -152, -149, -145, -142, -139, -136, -133, -130, -127, -125, -122,
    -119, -116, -114, -111, -109, -106, -103, -101, -99, -96, -94, -91, -89, -87, -85, -82,
    -80, -78, -76, -74, -72, -70, -68, -66, -64, -62, -60, -58, -56, -54, -52, -50,
    -49, -47, -45, -43, -42, -40, -38, -36, -35, -33, -31, -30, -28, -27, -25, -23,
    -22, -20, -19, -17, -16, -14, -13, -11, -10, -8, -7, -6, -4, -3, -1, 0,
};

static u32 rd32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u16 rd16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }

/* Wave address in a wave archive (SND_GetWaveDataAddress rules). */
static const u8 *wave_address(const u8 *arc, u32 index) {
    if (arc == NULL || index >= rd32(arc + 0x38)) {
        return NULL;
    }
    u32 off = rd32(arc + 0x3C + index * 4);
    if (off == 0) {
        return NULL;
    }
    return off < 0x2000000 ? arc + off : (const u8 *)(uintptr_t)off;
}

typedef struct {
    u8 type;
    u16 wave, waveArc;
    u8 rootKey, attack, decay, sustain, release, pan;
} Inst;

static void read_inst(const u8 *p, u8 type, Inst *in) {
    in->type = type;
    in->wave = rd16(p);
    in->waveArc = rd16(p + 2);
    in->rootKey = p[4];
    in->attack = p[5];
    in->decay = p[6];
    in->sustain = p[7];
    in->release = p[8];
    in->pan = p[9];
}

static BOOL find_inst(const u8 *bank, int prg, int key, Inst *out) {
    if (bank == NULL || prg < 0 || (u32)prg >= rd32(bank + 0x38)) {
        return FALSE;
    }
    u32 off = rd32(bank + 0x3C + (u32)prg * 4);
    u8 type = (u8)off;
    const u8 *p = bank + (off >> 8);
    switch (type) {
    case 1: case 2: case 3: case 4:
        read_inst(p, type, out);
        return TRUE;
    case 16: {   /* drum set */
        int lo = p[0], hi = p[1];
        if (key < lo || key > hi) return FALSE;
        const u8 *e = p + 2 + (key - lo) * 12;
        if (e[0] == 0) return FALSE;
        read_inst(e + 2, e[0], out);
        return TRUE;
    }
    case 17: {   /* key split */
        for (int i = 0; i < 8; i++) {
            if (p[i] == 0) break;
            if (key <= p[i]) {
                const u8 *e = p + 8 + i * 12;
                if (e[0] == 0) return FALSE;
                read_inst(e + 2, e[0], out);
                return TRUE;
            }
        }
        return FALSE;
    }
    default:
        return FALSE;
    }
}

/* --------------------------------------------------------------- state */

/* What the 16 hardware channels do (GBATEK "DS Sound"). */
typedef struct {
    BOOL active;
    int  type;          /* 1 PCM, 2 PSG, 3 noise */
    const u8 *data;
    int  format;        /* 0 PCM8, 1 PCM16, 2 ADPCM */
    BOOL loop;
    u32  loopStart, length;   /* in samples */
    double pos;
    int  duty;
    u16  lfsr;
    int  adpcmPred, adpcmIdx, adpcmPos;
    int  adpcmLoopPred, adpcmLoopIdx;
    BOOL adpcmLoopSaved;
    s16  adpcmSample;
    int  volume, shift, timer, pan;   /* registers */
    float gainL, gainR;
    double step;        /* source samples per output sample */
} HwChannel;

struct Track;

typedef struct { u8 target, speed, depth, range; u16 delay; } LfoParam;

/* What the driver plays on them. */
typedef struct Channel {
    int  id;
    BOOL active, start, autoSweep;
    int  type;
    int  envStage;      /* 0 attack 1 decay 2 sustain 3 release */
    s32  envLevel;      /* 1/10 dB * 128 */
    int  attackRate, decayRate, sustain, releaseRate;
    int  key, rootKey, velocity;
    int  instPan;       /* -64..63 */
    int  userDecay, userDecay2, userPitch, userPan, panRange;
    LfoParam lfo;
    u16  lfoDelay, lfoCounter;
    s16  sweepPitch;
    s32  sweepLength, sweepCounter;
    s32  length;        /* sequencer ticks, -1 = until released */
    u8   priority;
    int  volume;        /* SND_CalcChannelVolume: volume | shift << 8 */
    int  waveTimer;
    const u8 *wave;     /* wave header, or NULL */
    int  duty;
    struct Track *track;       /* NULL once let go */
    struct Channel *next;      /* same track */
} Channel;

typedef struct Track {
    BOOL active;
    const u8 *base, *cur;      /* cur NULL: allocated, not started */
    const u8 *callPos[3];
    u8   loopCount[3];
    int  depth;
    s32  wait;
    BOOL noteWait, noteFinishWait, tie, mute, porta, cond, ownChannels;
    int  prg, vol, vol2, pan, extraPan, bend, bendRange, extraPitch, transpose, priority;
    int  attack, decay, sustain, release;   /* 255 = instrument's */
    int  portaKey, portaTime;
    LfoParam mod;
    s16  sweep;
    u32  chMask;
    Channel *channels;
} Track;

typedef struct Player {
    BOOL active, started, paused;
    const u8 *bank;
    int  tracks[16];    /* indexes in s_tracks, -1 */
    int  tempo, tempoRatio, tempoCounter;
    int  volume;        /* 0xC2, 0..127 */
    int  fader;         /* SND_SetPlayerVolume, 1/10 dB */
    int  priority;
    s16  vars[16];
} Player;

static HwChannel s_hw[CHANNELS];
static Channel s_ch[CHANNELS];
static Track   s_tracks[TRACKS];
static Player  s_players[PLAYERS];
static s16     s_globalVars[16];
static u32     s_weakLock, s_strongLock;
static int     s_masterVolume = 127;
static int     s_masterPan = -1;     /* SND_SetMasterPan: -1 = stereo, else every channel's pan (mono option) */
static float   s_frameAccum;
static u32     s_rand = 0x12345678;
static u32     s_tag;

typedef struct {
    BOOL active;
    double tick, period, next;   /* seconds */
    void (*callback)(void *);
    void *arg;
    int pending;           /* callbacks to run on the game thread */
} Alarm;
static Alarm s_alarms[ALARMS];
static double s_time;      /* seconds of audio produced */

/* --------------------------------------------------- hardware channels */

/* Registers -> mixing gains. 127 counts as 128, like the hardware. */
static void hw_apply(HwChannel *h) {
    static const float shift_div[4] = { 1.0f, 2.0f, 4.0f, 16.0f };
    int v = h->volume >= 127 ? 128 : h->volume, p = s_masterPan >= 0 ? s_masterPan : h->pan;
    float g = (float)v / 128.0f / shift_div[h->shift & 3];
    p = p >= 127 ? 128 : p < 0 ? 0 : p;
    h->gainL = g * (float)(128 - p) / 128.0f;
    h->gainR = g * (float)p / 128.0f;
    h->step = ARM7_CLOCK / (double)(h->timer > 0 ? h->timer : 1) / OUT_RATE;
}

static void adpcm_reset(HwChannel *c) {
    c->adpcmPred = (s16)rd16(c->data);
    c->adpcmIdx = c->data[2] & 0x7F;
    if (c->adpcmIdx > 88) c->adpcmIdx = 88;
    c->adpcmPos = 0;
    c->adpcmSample = (s16)c->adpcmPred;
    c->adpcmLoopSaved = FALSE;
}

/* loop start and length in 32-bit words, as in the registers */
static void hw_setup_pcm(HwChannel *h, const u8 *data, int format, BOOL loop, u32 loopWords, u32 lenWords) {
    memset(h, 0, sizeof *h);
    u32 words = loopWords + lenWords;
    h->type = 1;
    h->format = format;
    h->data = data;
    h->loop = loop;
    if (format == 0) { h->length = words * 4; h->loopStart = loopWords * 4; }
    else if (format == 1) { h->length = words * 2; h->loopStart = loopWords * 2; }
    else {   /* the first word is the decoder's start state */
        h->length = words > 0 ? (words - 1) * 8 : 0;
        h->loopStart = loopWords > 0 ? (loopWords - 1) * 8 : 0;
        adpcm_reset(h);
    }
}

static const s16 s_adpcmStep[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767,
};
static const s8 s_adpcmIndex[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

static void adpcm_step(HwChannel *c) {
    if (c->loop && !c->adpcmLoopSaved && (u32)c->adpcmPos == c->loopStart) {
        c->adpcmLoopPred = c->adpcmPred;
        c->adpcmLoopIdx = c->adpcmIdx;
        c->adpcmLoopSaved = TRUE;
    }
    u8 b = c->data[4 + c->adpcmPos / 2];
    int n = (c->adpcmPos & 1) ? b >> 4 : b & 15;
    int step = s_adpcmStep[c->adpcmIdx];
    int diff = step >> 3;
    if (n & 1) diff += step >> 2;
    if (n & 2) diff += step >> 1;
    if (n & 4) diff += step;
    if (n & 8) { c->adpcmPred -= diff; if (c->adpcmPred < -32767) c->adpcmPred = -32767; }
    else { c->adpcmPred += diff; if (c->adpcmPred > 32767) c->adpcmPred = 32767; }
    c->adpcmIdx += s_adpcmIndex[n & 7];
    if (c->adpcmIdx < 0) c->adpcmIdx = 0;
    if (c->adpcmIdx > 88) c->adpcmIdx = 88;
    c->adpcmSample = (s16)c->adpcmPred;
    c->adpcmPos++;
}

/* One output sample of a channel, in -1..1. */
static float channel_sample(HwChannel *c) {
    float v = 0;
    if (c->type == 2) {          /* PSG square, 8 steps; duty 7 is always low */
        int phase = (int)c->pos & 7;
        v = c->duty < 7 && phase >= 7 - c->duty ? 1.0f : -1.0f;
        c->pos += c->step;
        if (c->pos >= 8.0) c->pos -= 8.0 * (int)(c->pos / 8.0);
        return v;
    }
    if (c->type == 3) {          /* noise */
        c->pos += c->step;
        int adv = (int)c->pos;
        c->pos -= adv;
        while (adv-- > 0) {
            u16 bit = c->lfsr & 1;
            c->lfsr >>= 1;
            if (bit) c->lfsr ^= 0x6000;
        }
        return (c->lfsr & 1) ? -1.0f : 1.0f;
    }
    u32 i = (u32)c->pos;
    if (i >= c->length) {
        if (!c->loop || c->length <= c->loopStart) {
            c->active = FALSE;
            return 0;
        }
        u32 span = c->length - c->loopStart;
        double over = c->pos - (double)c->length;
        c->pos = (double)c->loopStart + (over - (double)span * (int)(over / span));
        i = (u32)c->pos;
        if (c->format == 2 && c->adpcmLoopSaved) {
            c->adpcmPred = c->adpcmLoopPred;
            c->adpcmIdx = c->adpcmLoopIdx;
            c->adpcmPos = (int)c->loopStart;
        }
    }
    switch (c->format) {
    case 0: v = (float)(s8)c->data[i] / 128.0f; break;
    case 1: v = (float)(s16)rd16(c->data + i * 2) / 32768.0f; break;
    default:
        if ((int)i < c->adpcmPos - 1) {   /* went backwards without loop state */
            adpcm_reset(c);
        }
        while (c->adpcmPos <= (int)i) adpcm_step(c);
        v = (float)c->adpcmSample / 32768.0f;
        break;
    }
    c->pos += c->step;
    return v;
}

/* ------------------------------------------------------------- driver */
/* From here to sound_frame(): the rules of the ARM7 driver of NitroSDK
 * (SND_exChannel, SND_seq, SND_bank), volumes in 1/10 dB. */

static u32 rnd(void) {
    s_rand = s_rand * 0x19660Du + 0x3C6EF35Fu;
    return s_rand >> 16;
}

static int decibel(int v) {
    return gPcSndDecibelSquareTable[v < 0 ? 0 : v > 127 ? 127 : v];
}

static int attack_rate(int a) {
    static const u8 tbl[19] = { 0, 1, 5, 14, 26, 38, 51, 63, 73, 84, 92, 100, 109, 116, 123, 127, 132, 137, 143 };
    if (a >= 109) return tbl[127 - (a > 127 ? 127 : a)];
    return 255 - a;
}

static int release_rate(int d) {
    if (d == 127) return 0xFFFF;
    if (d == 126) return 0x3C00;
    if (d < 50) return d * 2 + 1;
    return d > 127 ? 0xFFFF : 0x1E00 / (126 - d);
}

/* 0..127 -> a sine period, -127..127 */
static int sine(int i) {
    static const s8 quarter[33] = { 0, 6, 12, 19, 25, 31, 37, 43, 49, 54, 60, 65, 71, 76, 81, 85, 90,
                                    94, 98, 102, 106, 109, 112, 115, 117, 120, 122, 123, 125, 126, 126, 127, 127 };
    if (i < 32) return quarter[i];
    if (i < 64) return quarter[64 - i];
    if (i < 96) return -quarter[i - 64];
    return -quarter[128 - i];
}

static void lfo_init(LfoParam *p) {
    *p = (LfoParam){ .target = 0, .speed = 16, .depth = 0, .range = 1, .delay = 0 };
}

/* The channel leaves its track, which must not touch it any more. */
static void channel_let_go(Channel *c) {
    if (c->track == NULL) return;
    for (Channel **pp = &c->track->channels; *pp != NULL; pp = &(*pp)->next) {
        if (*pp == c) { *pp = c->next; break; }
    }
    c->track = NULL;
    c->next = NULL;
}

static void channel_end(Channel *c) {
    channel_let_go(c);
    c->active = FALSE;
    c->priority = 0;
    c->volume = 0;
}

static Channel *alloc_channel(u32 mask, int prio, BOOL useWeaklyLocked, Track *t) {
    static const u8 order[CHANNELS] = { 4, 5, 6, 7, 2, 0, 3, 1, 8, 9, 10, 11, 14, 12, 15, 13 };
    static const u8 shift[4] = { 0, 1, 2, 4 };
    mask &= ~s_strongLock;
    if (!useWeaklyLocked) mask &= ~s_weakLock;
    Channel *best = NULL;
    for (int i = 0; i < CHANNELS; i++) {
        Channel *c = &s_ch[order[i]];
        if (!(mask & (1u << order[i]))) continue;
        if (best != NULL) {
            if (c->priority > best->priority) continue;
            if (c->priority == best->priority &&
                ((c->volume & 0xFF) << 4) >> shift[c->volume >> 8 & 3] >=
                    ((best->volume & 0xFF) << 4) >> shift[best->volume >> 8 & 3]) continue;
        }
        best = c;
    }
    if (best == NULL || prio < best->priority) return NULL;
    channel_let_go(best);
    int id = best->id;
    memset(best, 0, sizeof *best);
    best->id = id;
    s_hw[id].active = FALSE;
    best->priority = (u8)prio;
    best->volume = 127;
    best->autoSweep = TRUE;
    best->panRange = 127;
    lfo_init(&best->lfo);
    best->track = t;
    return best;
}

static BOOL note_on(Channel *c, int key, int vel, s32 length, const u8 *bank, const Inst *in) {
    int release = in->release;
    if (release == 255) {
        length = -1;
        release = 0;
    }
    c->type = in->type == 4 ? 1 : in->type;
    if (c->type == 1) {
        if (in->type == 4) c->wave = (const u8 *)(uintptr_t)((u32)in->wave | (u32)in->waveArc << 16);
        else if (in->waveArc < 4) c->wave = wave_address((const u8 *)(uintptr_t)rd32(bank + 0x18 + (u32)in->waveArc * 8), in->wave);
        if (c->wave == NULL) return FALSE;
        c->waveTimer = rd16(c->wave + 4);
    } else if (c->type == 2) {
        if (c->id < 8 || c->id > 13) return FALSE;
        c->duty = in->wave & 7;
        c->waveTimer = 8006;   /* 8 steps at 261.6 Hz: C4 */
    } else if (c->type == 3) {
        if (c->id < 14) return FALSE;
        c->waveTimer = 8006;
    } else {
        return FALSE;
    }
    c->envLevel = ENV_MIN;
    c->envStage = 0;
    c->length = length;
    c->start = TRUE;
    c->active = TRUE;
    c->key = key;
    c->rootKey = in->rootKey;
    c->velocity = vel;
    c->attackRate = attack_rate(in->attack);
    c->decayRate = release_rate(in->decay);
    c->sustain = in->sustain;
    c->releaseRate = release_rate(release);
    c->instPan = in->pan - 64;
    return TRUE;
}

/* Track and player settings -> the channels of the track. A released note
 * keeps the settings it had, only the fader still applies. */
static void track_update_channels(Track *t, Player *pl, BOOL release) {
    int volume = decibel(t->vol) + decibel(t->vol2) + decibel(pl->volume);
    int pitch = ((t->bend * (t->bendRange << 6)) >> 7) + t->extraPitch;
    int pan = t->pan + t->extraPan;
    if (volume < -0x8000) volume = -0x8000;
    pan = pan < -128 ? -128 : pan > 127 ? 127 : pan;
    for (Channel *c = t->channels; c != NULL; c = c->next) {
        c->userDecay2 = pl->fader;
        if (c->envStage == 3) continue;
        c->userDecay = volume;
        c->userPitch = pitch;
        c->userPan = pan;
        c->lfo = t->mod;
        if (c->length == 0 && release) {
            c->priority = 1;
            c->envStage = 3;
        }
    }
}

/* release: a rate 0..127, or -1 for the instrument's */
static void track_release_channels(Track *t, Player *pl, int release) {
    track_update_channels(t, pl, FALSE);
    for (Channel *c = t->channels; c != NULL; c = c->next) {
        if (!c->active) continue;
        if (release >= 0) c->releaseRate = release_rate(release);
        c->priority = 1;
        c->envStage = 3;
    }
}

static void track_free_channels(Track *t) {
    while (t->channels != NULL) channel_let_go(t->channels);
}

static void track_init(Track *t) {
    memset(t, 0, sizeof *t);
    t->active = TRUE;
    t->noteWait = TRUE;
    t->cond = TRUE;
    t->vol = 127;
    t->vol2 = 127;
    t->bendRange = 2;
    t->priority = 64;
    t->attack = t->decay = t->sustain = t->release = 255;
    t->portaKey = 60;
    t->chMask = 0xFFFF;
    lfo_init(&t->mod);
}

static int alloc_track(void) {
    for (int i = 0; i < TRACKS; i++) {
        if (!s_tracks[i].active) {
            track_init(&s_tracks[i]);
            return i;
        }
    }
    return -1;
}

static Track *player_track(Player *pl, int n) {
    return n >= 0 && n < 16 && pl->tracks[n] >= 0 ? &s_tracks[pl->tracks[n]] : NULL;
}

static void player_close_track(Player *pl, int n) {
    Track *t = player_track(pl, n);
    if (t == NULL) return;
    track_release_channels(t, pl, -1);
    track_free_channels(t);
    t->active = FALSE;
    pl->tracks[n] = -1;
}

static void player_stop(Player *pl) {
    for (int i = 0; i < 16; i++) player_close_track(pl, i);
    pl->active = FALSE;
}

static s16 *var_ptr(Player *pl, int n) {
    return n < 16 ? &pl->vars[n] : &s_globalVars[n & 15];
}

/* ----------------------------------------------------- sequence commands */

enum { ARG_U8, ARG_U16, ARG_VARLEN, ARG_RANDOM, ARG_VARIABLE };

static int read_arg(Track *t, Player *pl, int type) {
    const u8 *p = t->cur;
    switch (type) {
    case ARG_U8:
        t->cur += 1;
        return p[0];
    case ARG_U16:
        t->cur += 2;
        return rd16(p);
    case ARG_VARLEN: {
        u32 v = 0;
        u8 b;
        do {
            b = *t->cur++;
            v = v << 7 | (b & 0x7F);
        } while (b & 0x80);
        return (int)v;
    }
    case ARG_RANDOM: {
        int min = (s16)rd16(p), max = (s16)rd16(p + 2);
        t->cur += 4;
        return ((s32)(rnd() * (u32)(max - min + 1)) >> 16) + min;
    }
    default:
        t->cur += 1;
        return *var_ptr(pl, p[0]);
    }
}

static u32 read24(Track *t) {
    const u8 *p = t->cur;
    t->cur += 3;
    return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16;
}

static void play_note(Track *t, Player *pl, int key, int vel, s32 length) {
    Channel *c = NULL;
    if (t->tie && t->channels != NULL) {
        c = t->channels;
        c->key = key;
        c->velocity = vel;
    } else {
        static const u32 masks[5] = { 0, 0xFFFF, 0x3F00, 0xC000, 0xFFFF };   /* PCM, PSG, noise, direct PCM */
        Inst in;
        if (!find_inst(pl->bank, t->prg, key, &in) || in.type < 1 || in.type > 4) return;
        c = alloc_channel(masks[in.type] & t->chMask, pl->priority + t->priority, t->ownChannels, t);
        if (c == NULL) return;
        if (!note_on(c, key, vel, t->tie ? -1 : length > 0 ? length : -1, pl->bank, &in)) {
            c->track = NULL;
            c->priority = 0;
            return;
        }
        c->next = t->channels;
        t->channels = c;
    }
    if (t->attack != 255) c->attackRate = attack_rate(t->attack);
    if (t->decay != 255) c->decayRate = release_rate(t->decay);
    if (t->sustain != 255) c->sustain = t->sustain;
    if (t->release != 255) c->releaseRate = release_rate(t->release);
    c->sweepPitch = t->sweep;
    if (t->porta) c->sweepPitch = (s16)(c->sweepPitch + (t->portaKey - key) * 64);
    if (t->portaTime == 0) {
        c->sweepLength = length > 0 ? length : -1;   /* over the note, in sequencer ticks */
        c->autoSweep = FALSE;
    } else {
        int d = c->sweepPitch < 0 ? -c->sweepPitch : c->sweepPitch;
        c->sweepLength = (t->portaTime * t->portaTime * d) >> 11;
    }
    c->sweepCounter = 0;
}

static void track_mute(Track *t, Player *pl, int mode) {
    t->mute = mode != 0;
    if (mode == 2) {
        track_release_channels(t, pl, -1);
    } else if (mode == 3) {
        track_release_channels(t, pl, 127);
        track_free_channels(t);
    }
}

static void set_track_param(Track *t, Player *pl, int cmd, u8 v) {
    switch (cmd) {
    case 0xC0: t->pan = v - 64; break;
    case 0xC1: t->vol = v; break;
    case 0xC2: pl->volume = v; break;
    case 0xC3: t->transpose = (s8)v; break;
    case 0xC4: t->bend = (s8)v; break;
    case 0xC5: t->bendRange = v; break;
    case 0xC6: t->priority = v; break;
    case 0xC7: t->noteWait = v & 1; break;
    case 0xC8:
        t->tie = v & 1;
        track_release_channels(t, pl, -1);
        track_free_channels(t);
        break;
    case 0xC9: t->portaKey = v + t->transpose; t->porta = TRUE; break;
    case 0xCA: t->mod.depth = v; break;
    case 0xCB: t->mod.speed = v; break;
    case 0xCC: t->mod.target = v; break;
    case 0xCD: t->mod.range = v; break;
    case 0xCE: t->porta = v & 1; break;
    case 0xCF: t->portaTime = v; break;
    case 0xD0: t->attack = v; break;
    case 0xD1: t->decay = v; break;
    case 0xD2: t->sustain = v; break;
    case 0xD3: t->release = v; break;
    case 0xD4:
        if (t->depth < 3) {
            t->callPos[t->depth] = t->cur;
            t->loopCount[t->depth++] = v;
        }
        break;
    case 0xD5: t->vol2 = v; break;
    case 0xD7: track_mute(t, pl, v); break;
    default: break;   /* 0xD6: debug print */
    }
}

static void set_variable(Track *t, s16 *var, int cmd, s16 v) {
    switch (cmd) {
    case 0xB0: *var = v; break;
    case 0xB1: *var = (s16)(*var + v); break;
    case 0xB2: *var = (s16)(*var - v); break;
    case 0xB3: *var = (s16)(*var * v); break;
    case 0xB4: if (v != 0) *var = (s16)(*var / v); break;
    case 0xB5: *var = (s16)(v >= 0 ? *var * (1 << (v & 15)) : *var >> (-v & 15)); break;
    case 0xB6: {
        int n = v < 0 ? -v : v;
        int r = (int)(rnd() * (u32)(n + 1) >> 16);
        *var = (s16)(v < 0 ? -r : r);
        break;
    }
    case 0xB8: t->cond = *var == v; break;
    case 0xB9: t->cond = *var >= v; break;
    case 0xBA: t->cond = *var > v; break;
    case 0xBB: t->cond = *var <= v; break;
    case 0xBC: t->cond = *var < v; break;
    case 0xBD: t->cond = *var != v; break;
    default: break;
    }
}

/* One sequencer tick of a track. FALSE when it ends. */
static BOOL track_tick(Track *t, Player *pl) {
    for (Channel *c = t->channels; c != NULL; c = c->next) {
        if (c->length > 0) c->length--;
        if (!c->autoSweep && c->sweepCounter < c->sweepLength) c->sweepCounter++;
    }
    if (t->noteFinishWait) {
        if (t->channels != NULL) return TRUE;
        t->noteFinishWait = FALSE;
    }
    if (t->wait > 0 && --t->wait > 0) return TRUE;
    for (int guard = 0; t->wait == 0 && !t->noteFinishWait; guard++) {
        if (guard > 10000) return FALSE;   /* runaway data */
        BOOL run = TRUE;
        int arg = -1;   /* the prefixes replace the last argument */
        int cmd = *t->cur++;
        if (cmd == 0xA2) { cmd = *t->cur++; run = t->cond; }
        if (cmd == 0xA0) { cmd = *t->cur++; arg = ARG_RANDOM; }
        if (cmd == 0xA1) { cmd = *t->cur++; arg = ARG_VARIABLE; }
        if (cmd < 0x80) {   /* note */
            int vel = *t->cur++;
            s32 len = read_arg(t, pl, arg >= 0 ? arg : ARG_VARLEN);
            if (!run) continue;
            int key = cmd + t->transpose;
            key = key < 0 ? 0 : key > 127 ? 127 : key;
            if (!t->mute) play_note(t, pl, key, vel, len);
            t->portaKey = key;
            if (t->noteWait) {
                t->wait = len;
                t->noteFinishWait = len == 0;
            }
            continue;
        }
        switch (cmd & 0xF0) {
        case 0x80: {
            int v = read_arg(t, pl, arg >= 0 ? arg : ARG_VARLEN);
            if (!run) break;
            if (cmd == 0x80) t->wait = v;
            else if (cmd == 0x81 && v < 0x10000) t->prg = v;
            break;
        }
        case 0x90:
            if (cmd == 0x93) {
                int n = *t->cur++;
                u32 off = read24(t);
                Track *o = player_track(pl, n);
                if (run && o != NULL && o != t) {
                    track_release_channels(o, pl, -1);
                    track_free_channels(o);
                    o->base = t->base;
                    o->cur = t->base + off;
                }
            } else if (cmd == 0x94) {
                u32 off = read24(t);
                if (run) t->cur = t->base + off;
            } else if (cmd == 0x95) {
                u32 off = read24(t);
                if (run && t->depth < 3) {
                    t->callPos[t->depth++] = t->cur;
                    t->cur = t->base + off;
                }
            }
            break;
        case 0xB0: {
            int n = *t->cur++;
            s16 v = (s16)read_arg(t, pl, arg >= 0 ? arg : ARG_U16);
            if (run) set_variable(t, var_ptr(pl, n), cmd, v);
            break;
        }
        case 0xC0: case 0xD0: {
            u8 v = (u8)read_arg(t, pl, arg >= 0 ? arg : ARG_U8);
            if (run) set_track_param(t, pl, cmd, v);
            break;
        }
        case 0xE0: {
            s16 v = (s16)read_arg(t, pl, arg >= 0 ? arg : ARG_U16);
            if (!run) break;
            if (cmd == 0xE0) t->mod.delay = (u16)v;
            else if (cmd == 0xE1) pl->tempo = (u16)v;
            else if (cmd == 0xE3) t->sweep = v;
            break;
        }
        case 0xF0:
            if (!run) break;
            if (cmd == 0xFF) return FALSE;
            if (cmd == 0xFD) {
                if (t->depth > 0) t->cur = t->callPos[--t->depth];
            } else if (cmd == 0xFC && t->depth > 0) {
                u8 *count = &t->loopCount[t->depth - 1];
                if (*count != 0 && --*count == 0) t->depth--;   /* 0: endless */
                else t->cur = t->callPos[t->depth - 1];
            }
            break;
        default:
            break;
        }
    }
    return TRUE;
}

/* ----------------------------------------------------------- 192 Hz frame */

static void player_frame(Player *pl) {
    if (!pl->active || !pl->started) return;
    if (!pl->paused) {
        while (pl->tempoCounter >= 240 && pl->active) {
            BOOL playing = FALSE;
            pl->tempoCounter -= 240;
            for (int i = 0; i < 16; i++) {
                Track *t = player_track(pl, i);
                if (t == NULL || t->cur == NULL) continue;
                if (track_tick(t, pl)) playing = TRUE;
                else player_close_track(pl, i);
            }
            if (!playing) player_stop(pl);
        }
        pl->tempoCounter += pl->tempo * pl->tempoRatio >> 8;
    }
    for (int i = 0; i < 16; i++) {
        Track *t = player_track(pl, i);
        if (t != NULL) track_update_channels(t, pl, TRUE);
    }
}

static int lfo_value(const Channel *c) {
    if (c->lfo.depth == 0 || c->lfoDelay < c->lfo.delay) return 0;
    int v = sine(c->lfoCounter >> 8) * c->lfo.depth * c->lfo.range;
    return (int)((s64)v * (c->lfo.target == 1 ? 60 : 64) >> 14);
}

static void channel_frame(Channel *c) {
    HwChannel *h = &s_hw[c->id];
    if (!c->active) return;
    if (!c->start && !h->active) {   /* the wave ended */
        channel_end(c);
        return;
    }
    switch (c->envStage) {
    case 0:
        c->envLevel = -((-c->envLevel * c->attackRate) >> 8);
        if (c->envLevel == 0) c->envStage = 1;
        break;
    case 1: {
        s32 sustain = decibel(c->sustain) * 128;
        c->envLevel -= c->decayRate;
        if (c->envLevel <= sustain) { c->envLevel = sustain; c->envStage = 2; }
        break;
    }
    case 3:
        c->envLevel -= c->releaseRate;
        break;
    default:
        break;
    }
    int volume = decibel(c->velocity) + (c->envLevel >> 7) + c->userDecay + c->userDecay2;
    int pitch = (c->key - c->rootKey) * 64 + c->userPitch;
    int pan = 0;
    if (c->sweepPitch != 0 && c->sweepCounter < c->sweepLength) {
        pitch += (int)((s64)c->sweepPitch * (c->sweepLength - c->sweepCounter) / c->sweepLength);
        if (c->autoSweep) c->sweepCounter++;
    }
    int lfo = lfo_value(c);
    if (c->lfoDelay < c->lfo.delay) c->lfoDelay++;
    else c->lfoCounter = (u16)((c->lfoCounter + (c->lfo.speed << 6)) & 0x7FFF);
    if (c->lfo.target == 0) pitch += lfo;
    else if (c->lfo.target == 1) { if (volume > -0x8000) volume += lfo; }
    else if (c->lfo.target == 2) pan += lfo;
    pan += c->instPan + c->userPan + 64;
    if (c->envStage == 3 && volume <= -723) {
        h->active = FALSE;
        channel_end(c);
        return;
    }
    if (c->start) {
        c->start = FALSE;
        if (c->type == 1) {
            const u8 *w = c->wave;
            hw_setup_pcm(h, w + 12, w[0], w[1] != 0, rd16(w + 6), rd32(w + 8));
        } else {
            memset(h, 0, sizeof *h);
            h->type = c->type;
            h->duty = c->duty;
            h->lfsr = 0x7FFF;
        }
        h->active = TRUE;
    }
    c->volume = SND_CalcChannelVolume(volume);
    h->volume = c->volume & 0xFF;
    h->shift = c->volume >> 8;
    float timer = (float)c->waveTimer * powf(2.0f, (float)-pitch / 768.0f);
    h->timer = timer < 16.0f ? 16 : timer > 65535.0f ? 65535 : (int)timer;
    if (c->type == 2) h->timer &= 0xFFFC;
    h->pan = pan < 0 ? 0 : pan > 127 ? 127 : pan;
    hw_apply(h);
}

static void sound_frame(void) {
    for (int i = 0; i < PLAYERS; i++) player_frame(&s_players[i]);
    for (int i = 0; i < CHANNELS; i++) channel_frame(&s_ch[i]);
    rnd();
}

static void mix(int16_t *out, int frames, void *user) {
    (void)user;
    const float master = (float)(s_masterVolume >= 127 ? 128 : s_masterVolume) / 128.0f;
    for (int f = 0; f < frames; f++) {
        s_frameAccum += 1.0f / OUT_RATE;
        if (s_frameAccum >= FRAME_SEC) {
            s_frameAccum -= FRAME_SEC;
            sound_frame();
        }
        float l = 0, r = 0;
        for (int i = 0; i < CHANNELS; i++) {
            HwChannel *c = &s_hw[i];
            if (!c->active) continue;
            float s = channel_sample(c);
            l += s * c->gainL;
            r += s * c->gainR;
        }
        l *= master;
        r *= master;
        if (l > 1) l = 1;
        if (l < -1) l = -1;
        if (r > 1) r = 1;
        if (r < -1) r = -1;
        if (out != NULL) {
            out[f * 2] = (int16_t)(l * 32767.0f);
            out[f * 2 + 1] = (int16_t)(r * 32767.0f);
        }
        s_time += 1.0 / OUT_RATE;
    }
    /* PHG_AUDIO_DUMP=file: raw 32768 Hz stereo s16 output, for tests */
    static FILE *dump;
    static int dump_state;
    if (dump_state == 0) {
        const char *d = getenv("PHG_AUDIO_DUMP");
        dump = d != NULL ? fopen(d, "wb") : NULL;
        dump_state = 1;
    }
    if (dump != NULL && out != NULL) {
        fwrite(out, 4, (size_t)frames, dump);
        fflush(dump);
    }
    /* PHG_MUTE=1: the driver runs (and PHG_AUDIO_DUMP records) but the
     * speakers stay silent - for automated tests. */
    static int mute = -1;
    if (mute < 0) {
        const char *m = getenv("PHG_MUTE");
        mute = m != NULL && m[0] != '\0' && m[0] != '0';
    }
    if (mute && out != NULL) {
        memset(out, 0, (size_t)frames * 4);
    }
    for (int i = 0; i < ALARMS; i++) {
        Alarm *a = &s_alarms[i];
        while (a->active && s_time >= a->next) {
            a->pending++;
            a->next += a->period;
            a->active = a->period > 0;   /* no period: rings once */
        }
    }
}

/* ============================================================ public API */

#define LOCK()   pc_audio_lock()
#define UNLOCK() pc_audio_unlock()

void SND_Init(void) {
    LOCK();
    memset(s_hw, 0, sizeof s_hw);
    memset(s_ch, 0, sizeof s_ch);
    memset(s_tracks, 0, sizeof s_tracks);
    memset(s_players, 0, sizeof s_players);
    memset(s_alarms, 0, sizeof s_alarms);
    memset(s_globalVars, 0xFF, sizeof s_globalVars);   /* -1 */
    for (int i = 0; i < CHANNELS; i++) s_ch[i].id = i;
    for (int p = 0; p < PLAYERS; p++) {
        for (int i = 0; i < 16; i++) s_players[p].tracks[i] = -1;
    }
    s_weakLock = s_strongLock = 0;
    s_masterPan = -1;
    s_masterVolume = 127;
    UNLOCK();
    pc_audio_set_mixer(mix, NULL);
}

/* Commands complete immediately. */
const void *SND_RecvCommandReply(u32 flags) { (void)flags; return NULL; }
BOOL SND_FlushCommand(u32 flags) { (void)flags; s_tag++; return TRUE; }
void SND_WaitForCommandProc(u32 tag) { (void)tag; }
u32 SND_GetCurrentCommandTag(void) { return s_tag; }
BOOL SND_IsFinishedCommandTag(u32 tag) { (void)tag; return TRUE; }

/* Driver info snapshot: our own layout inside SndDriverInfo (0x11E0 bytes). */
typedef struct {
    u16 prg;
    u8 vol, vol2, range, pan, chCount, valid;
    s8 bend, transpose;
} TrackSnap;

typedef struct {
    SNDChannelInfo ch[CHANNELS];
    TrackSnap track[PLAYERS][16];
} DriverSnapshot;
_Static_assert(sizeof(DriverSnapshot) <= 0x11E0, "driver snapshot too large");

void SND_ReadDriverInfo(SndDriverInfo *info) {
    DriverSnapshot snap;
    memset(&snap, 0, sizeof snap);
    LOCK();
    for (int i = 0; i < CHANNELS; i++) {
        snap.ch[i].activeFlag = s_hw[i].active;
        snap.ch[i].lockFlag = (s_strongLock >> i) & 1;
        snap.ch[i].volume = (u16)((s_hw[i].gainL + s_hw[i].gainR) * 127.0f);
        snap.ch[i].pan = (u8)s_hw[i].pan;
        snap.ch[i].envStatus = (SNDEnvStatus)s_ch[i].envStage;
    }
    for (int p = 0; p < PLAYERS; p++) {
        for (int t = 0; t < 16; t++) {
            int ti = s_players[p].tracks[t];
            if (ti < 0 || !s_tracks[ti].active) continue;
            Track *tr = &s_tracks[ti];
            TrackSnap *o = &snap.track[p][t];
            o->valid = 1;
            o->prg = (u16)tr->prg;
            o->vol = (u8)tr->vol;
            o->vol2 = (u8)tr->vol2;
            o->bend = (s8)tr->bend;
            o->range = (u8)tr->bendRange;
            o->pan = (u8)(tr->pan + 64);
            o->transpose = (s8)tr->transpose;
            for (Channel *c = tr->channels; c != NULL; c = c->next) o->chCount++;
        }
    }
    UNLOCK();
    memcpy(info, &snap, sizeof snap);
}

BOOL SND_ReadChannelInfo(const SndDriverInfo *driverInfo, int chNo, SNDChannelInfo *chInfo) {
    if (chNo < 0 || chNo >= CHANNELS) return FALSE;
    const DriverSnapshot *s = (const DriverSnapshot *)driverInfo;
    *chInfo = s->ch[chNo];
    return TRUE;
}

BOOL SND_ReadTrackInfo(const SndDriverInfo *driverInfo, int playerNo, int trackNo, SNDTrackInfo *trackInfo) {
    if (playerNo < 0 || playerNo >= PLAYERS || trackNo < 0 || trackNo >= 16) return FALSE;
    const DriverSnapshot *s = (const DriverSnapshot *)driverInfo;
    const TrackSnap *o = &s->track[playerNo][trackNo];
    if (!o->valid) return FALSE;
    memset(trackInfo, 0, sizeof *trackInfo);
    trackInfo->prgNo = o->prg;
    trackInfo->volume = o->vol;
    trackInfo->volume2 = o->vol2;
    trackInfo->pitchBend = o->bend;
    trackInfo->bendRange = o->range;
    trackInfo->pan = o->pan;
    trackInfo->transpose = o->transpose;
    trackInfo->chCount = o->chCount;
    return TRUE;
}

u32 SND_GetPlayerStatus(void) {
    u32 m = 0;
    LOCK();
    for (int p = 0; p < PLAYERS; p++) {
        if (s_players[p].active) m |= 1u << p;
    }
    UNLOCK();
    return m;
}

u16 SND_GetChannelStatus(void) {
    u16 m = 0;
    LOCK();
    for (int i = 0; i < CHANNELS; i++) {
        if (s_hw[i].active) m |= (u16)(1u << i);
    }
    UNLOCK();
    return m;
}

int SND_GetPlayerLocalVariable(u32 playerNo, int varNo) {
    if (playerNo >= PLAYERS || varNo < 0 || varNo >= 16) return 0;
    LOCK();
    int v = s_players[playerNo].vars[varNo];
    UNLOCK();
    return v;
}

u16 SND_CalcChannelVolume(s32 decibel) {
    /* decibel in 1/10 dB (-723..0) -> 9-bit volume with shift in bits 8-9 */
    if (decibel < -723) decibel = -723;
    if (decibel > 0) decibel = 0;
    float lin = powf(10.0f, (float)decibel / 200.0f) * 127.0f;
    static const float scale[4] = { 1.0f, 2.0f, 4.0f, 16.0f };
    int shift = decibel < -240 ? 3 : decibel < -120 ? 2 : decibel < -60 ? 1 : 0;
    int v = (int)(lin * scale[shift] + 0.5f);
    if (v > 127) v = 127;
    return (u16)(v | shift << 8);
}

void SND_SetMasterVolume(s32 volume) { LOCK(); s_masterVolume = volume < 0 ? 0 : volume > 127 ? 127 : volume; UNLOCK(); }
static void set_master_pan(int pan) {
    LOCK();
    s_masterPan = pan;
    for (int i = 0; i < CHANNELS; i++) hw_apply(&s_hw[i]);
    UNLOCK();
}
void SND_SetMasterPan(s32 pan) { set_master_pan(pan < 0 ? 0 : pan > 127 ? 127 : pan); }
void SND_ResetMasterPan(void) { set_master_pan(-1); }
void SND_SetOutputSelector(s32 left, s32 right, s32 channel1, s32 channel3) { (void)left; (void)right; (void)channel1; (void)channel3; }

void SND_StartTimer(u32 chBitMask, u32 capBitMask, u32 alarmBitMask, u32 flags) {
    (void)capBitMask; (void)flags;
    LOCK();
    for (int i = 0; i < CHANNELS; i++) {
        if ((chBitMask & (1u << i)) && s_hw[i].type != 0) {
            s_hw[i].active = TRUE;
        }
    }
    for (int i = 0; i < ALARMS; i++) {
        if (alarmBitMask & (1u << i)) {
            s_alarms[i].next = s_time + s_alarms[i].tick;
            s_alarms[i].active = TRUE;
        }
    }
    UNLOCK();
}

void SND_StopTimer(u32 chBitMask, u32 capBitMask, u32 alarmBitMask, u32 flags) {
    (void)capBitMask; (void)flags;
    LOCK();
    for (int i = 0; i < CHANNELS; i++) {
        if (chBitMask & (1u << i)) s_hw[i].active = FALSE;
    }
    for (int i = 0; i < ALARMS; i++) {
        if (alarmBitMask & (1u << i)) { s_alarms[i].active = FALSE; s_alarms[i].pending = 0; }
    }
    UNLOCK();
}

void SND_SetupAlarm(s32 alarmNo, u32 tick, u32 period, void (*callback)(void *arg), void *arg) {
    if (alarmNo < 0 || alarmNo >= ALARMS) return;
    LOCK();
    Alarm *a = &s_alarms[alarmNo];
    /* tick/period in ARM7 timer units (64 cycles of 33.51 MHz) */
    a->period = (double)period * 64.0 / 33513982.0;
    a->tick = (double)tick * 64.0 / 33513982.0;
    a->callback = callback;
    a->arg = arg;
    a->pending = 0;
    a->active = FALSE;
    UNLOCK();
}

void SND_LockChannel(u32 chBitMask, u32 flags) {
    LOCK();
    for (int i = 0; i < CHANNELS; i++) {
        if ((chBitMask & ~s_strongLock) & (1u << i)) {
            channel_end(&s_ch[i]);
            s_hw[i].active = FALSE;
        }
    }
    if (flags & 1) s_weakLock |= chBitMask;
    else s_strongLock |= chBitMask;
    UNLOCK();
}

void SND_UnlockChannel(u32 chBitMask, u32 flags) {
    LOCK();
    if (flags & 1) s_weakLock &= ~chBitMask;
    else s_strongLock &= ~chBitMask;
    UNLOCK();
}

/* Channels the game drives itself, once locked (NNS_SndWaveOut, NNS_SndStrm). */
void SND_SetupChannelPcm(s32 chNo, s32 format, const void *data, s32 loopMode, s32 loopStart, s32 dataLen, s32 volume, s32 shift,
                         s32 timer, s32 pan) {
    if (chNo < 0 || chNo >= CHANNELS) return;
    LOCK();
    HwChannel *h = &s_hw[chNo];
    hw_setup_pcm(h, data, format, loopMode == 1, (u32)loopStart, (u32)dataLen);
    h->volume = volume;
    h->shift = shift;
    h->timer = timer & 0xFFFF;
    h->pan = pan;
    hw_apply(h);
    UNLOCK();   /* SND_StartTimer starts it */
}

void SND_SetChannelTimer(u32 chBitMask, s32 timer) {
    LOCK();
    for (int i = 0; i < CHANNELS; i++) {
        if (chBitMask & (1u << i)) { s_hw[i].timer = timer & 0xFFFF; hw_apply(&s_hw[i]); }
    }
    UNLOCK();
}

void SND_SetChannelVolume(u32 chBitMask, s32 volume, s32 shift) {
    LOCK();
    for (int i = 0; i < CHANNELS; i++) {
        if (chBitMask & (1u << i)) { s_hw[i].volume = volume; s_hw[i].shift = shift; hw_apply(&s_hw[i]); }
    }
    UNLOCK();
}

void SND_SetChannelPan(u32 chBitMask, s32 pan) {
    LOCK();
    for (int i = 0; i < CHANNELS; i++) {
        if (chBitMask & (1u << i)) { s_hw[i].pan = pan; hw_apply(&s_hw[i]); }
    }
    UNLOCK();
}

/* Everything the last sequence left (faded volume, tempo, priority) goes back
 * to the defaults: NitroSystem counts on it and only sends what changes. */
void SND_PrepareSeq(s32 playerNo, const void *seqBase, u32 seqOffset, void *bank) {
    if (playerNo < 0 || playerNo >= PLAYERS) return;
    LOCK();
    Player *pl = &s_players[playerNo];
    player_stop(pl);
    memset(pl, 0, sizeof *pl);
    pl->tempo = 120;
    pl->tempoRatio = 256;
    pl->tempoCounter = 240;   /* the first tick runs at once */
    pl->volume = 127;
    pl->priority = 64;
    pl->bank = bank;
    for (int i = 0; i < 16; i++) {
        pl->tracks[i] = -1;
        pl->vars[i] = -1;
    }
    int ti = alloc_track();
    if (ti >= 0) {
        Track *t = &s_tracks[ti];
        t->base = seqBase;
        t->cur = t->base + seqOffset;
        pl->tracks[0] = ti;
        /* 0xFE: the other tracks it uses; allocated now, since the game then
         * says which channels they may play on; started by 0x93 */
        if (t->cur[0] == 0xFE) {
            u32 mask = rd16(t->cur + 1);
            t->cur += 3;
            for (int i = 1; i < 16; i++) {
                if (mask & (1u << i)) pl->tracks[i] = alloc_track();
            }
        }
        pl->active = TRUE;   /* a prepared player already counts as active */
    }
    UNLOCK();
}

void SND_StartPreparedSeq(s32 playerNo) {
    if (playerNo < 0 || playerNo >= PLAYERS) return;
    LOCK();
    s_players[playerNo].started = TRUE;
    UNLOCK();
}

void SND_StopSeq(s32 playerNo) {
    if (playerNo < 0 || playerNo >= PLAYERS) return;
    LOCK();
    if (s_players[playerNo].active) player_stop(&s_players[playerNo]);
    UNLOCK();
}

void SND_PauseSeq(s32 playerNo, BOOL flag) {
    if (playerNo < 0 || playerNo >= PLAYERS) return;
    LOCK();
    Player *pl = &s_players[playerNo];
    pl->paused = flag;
    for (int i = 0; flag && i < 16; i++) {
        Track *t = player_track(pl, i);
        if (t == NULL) continue;
        track_release_channels(t, pl, 127);   /* at once */
        track_free_channels(t);
    }
    UNLOCK();
}

void SND_SetPlayerVolume(s32 playerNo, s32 volume) {
    if (playerNo < 0 || playerNo >= PLAYERS) return;
    LOCK(); s_players[playerNo].fader = (s16)volume; UNLOCK();
}

void SND_SetPlayerTempoRatio(s32 playerNo, s32 ratio) {
    if (playerNo < 0 || playerNo >= PLAYERS) return;
    LOCK(); s_players[playerNo].tempoRatio = ratio; UNLOCK();
}

void SND_SetPlayerChannelPriority(s32 playerNo, s32 prio) {
    if (playerNo < 0 || playerNo >= PLAYERS) return;
    LOCK(); s_players[playerNo].priority = (u8)prio; UNLOCK();
}

static void for_tracks(s32 playerNo, u32 mask, void (*fn)(Track *, s32), s32 v) {
    if (playerNo < 0 || playerNo >= PLAYERS) return;
    LOCK();
    for (int i = 0; i < 16; i++) {
        int ti = s_players[playerNo].tracks[i];
        if ((mask & (1u << i)) && ti >= 0) fn(&s_tracks[ti], v);
    }
    UNLOCK();
}
static void set_pitch(Track *t, s32 v) { t->extraPitch = v; }
static void set_pan(Track *t, s32 v) { t->extraPan = v; }
static void set_mask(Track *t, s32 v) { t->chMask = (u32)v & 0xFFFF; t->ownChannels = TRUE; }

void SND_SetTrackPitch(s32 playerNo, u32 trackBitMask, s32 pitch) { for_tracks(playerNo, trackBitMask, set_pitch, pitch); }
void SND_SetTrackPan(s32 playerNo, u32 trackBitMask, s32 pan) { for_tracks(playerNo, trackBitMask, set_pan, pan); }
void SND_SetTrackAllocatableChannel(s32 playerNo, u32 trackBitMask, u32 chBitMask) {
    for_tracks(playerNo, trackBitMask, set_mask, (s32)chBitMask);
}

/* ----------------------------------------------------------- banks / waves */

/* The wave archive links inside SBNK/SWAR files hold 32-bit pointers. */
void SND_AssignWaveArc(void *bank, int index, void *waveArc) {
    u8 *b = bank;
    LOCK();
    u8 *link = b + 0x18 + (u32)index * 8;
    u32 old = rd32(link);
    if (old != 0) {
        /* unlink from the previous archive's list */
        u8 *arc = (u8 *)(uintptr_t)old;
        u32 *pp = (u32 *)(arc + 0x18);
        while (*pp != 0) {
            if (*pp == (u32)(uintptr_t)link) { *pp = rd32(link + 4); break; }
            pp = (u32 *)(uintptr_t)(*pp + 4);
        }
    }
    *(u32 *)link = (u32)(uintptr_t)waveArc;
    if (waveArc != NULL) {
        u8 *arc = waveArc;
        *(u32 *)(link + 4) = rd32(arc + 0x18);
        *(u32 *)(arc + 0x18) = (u32)(uintptr_t)link;
    } else {
        *(u32 *)(link + 4) = 0;
    }
    UNLOCK();
}

void SND_DestroyBank(void *bank) {
    for (int i = 0; i < 4; i++) {
        if (rd32((u8 *)bank + 0x18 + i * 8) != 0) SND_AssignWaveArc(bank, i, NULL);
    }
}

void SND_DestroyWaveArc(void *waveArc) {
    u8 *arc = waveArc;
    LOCK();
    u32 link = rd32(arc + 0x18);
    while (link != 0) {
        u8 *l = (u8 *)(uintptr_t)link;
        u32 next = rd32(l + 4);
        *(u32 *)l = 0;
        *(u32 *)(l + 4) = 0;
        link = next;
    }
    *(u32 *)(arc + 0x18) = 0;
    UNLOCK();
}

u32 SND_GetWaveDataCount(const void *waveArc) { return rd32((const u8 *)waveArc + 0x38); }

const void *SND_GetWaveDataAddress(const void *waveArc, int index) { return wave_address(waveArc, (u32)index); }

void SND_SetWaveDataAddress(void *waveArc, int index, const void *waveData) {
    LOCK();
    *(u32 *)((u8 *)waveArc + 0x3C + (u32)index * 4) = (u32)(uintptr_t)waveData;
    UNLOCK();
}

SndInstPos SND_GetFirstInstDataPos(const void *bank) {
    (void)bank;
    SndInstPos p = { 0, 0 };
    return p;
}

BOOL SND_GetNextInstData(const void *bank, SndInstData *instData, SndInstPos *pos) {
    const u8 *b = bank;
    u32 count = rd32(b + 0x38);
    for (; pos->prgNo < count; pos->prgNo++, pos->index = 0) {
        u32 off = rd32(b + 0x3C + pos->prgNo * 4);
        u8 type = (u8)off;
        const u8 *p = b + (off >> 8);
        if (type >= 1 && type <= 5) {
            if (pos->index == 0) {
                instData->type = type;
                instData->padding = 0;
                memcpy(&instData->waveNo, p, 10);
                pos->index = 1;
                return TRUE;
            }
            continue;
        }
        if (type == 16) {
            u32 n = (u32)(p[1] - p[0] + 1);
            if (pos->index < n) {
                const u8 *e = p + 2 + pos->index * 12;
                instData->type = e[0];
                instData->padding = 0;
                memcpy(&instData->waveNo, e + 2, 10);
                pos->index++;
                return TRUE;
            }
            continue;
        }
        if (type == 17) {
            u32 n = 0;
            while (n < 8 && p[n] != 0) n++;
            if (pos->index < n) {
                const u8 *e = p + 8 + pos->index * 12;
                instData->type = e[0];
                instData->padding = 0;
                memcpy(&instData->waveNo, e + 2, 10);
                pos->index++;
                return TRUE;
            }
            continue;
        }
    }
    return FALSE;
}

/* The game is about to reuse this memory: whatever plays from it stops. */
static BOOL within(const void *p, const void *start, const void *end) {
    return p != NULL && (uintptr_t)p >= (uintptr_t)start && (uintptr_t)p <= (uintptr_t)end;
}

void SND_InvalidateSeqData(const void *start, const void *end) {
    LOCK();
    for (int p = 0; p < PLAYERS; p++) {
        Player *pl = &s_players[p];
        for (int i = 0; i < 16 && pl->active; i++) {
            Track *t = player_track(pl, i);
            if (t != NULL && within(t->cur, start, end)) player_stop(pl);
        }
    }
    UNLOCK();
}

void SND_InvalidateBankData(const void *start, const void *end) {
    LOCK();
    for (int p = 0; p < PLAYERS; p++) {
        if (s_players[p].active && within(s_players[p].bank, start, end)) player_stop(&s_players[p]);
    }
    UNLOCK();
}

void SND_InvalidateWaveData(const void *start, const void *end) {
    LOCK();
    for (int i = 0; i < CHANNELS; i++) {
        if (s_ch[i].active && within(s_ch[i].wave, start, end)) {
            s_ch[i].start = FALSE;
            s_hw[i].active = FALSE;   /* channel_frame() ends the note */
        }
    }
    UNLOCK();
}

/* ----------------------------------------------------------- game thread */

void pc_snd_vblank(void) {
    if (!pc_audio_active()) {
        /* no output device: run the driver anyway so that sequences end */
        static int16_t silent[2 * 548];
        mix(silent, (int)(OUT_RATE / 59.8261f), NULL);
    }
    /* alarm callbacks run on the game thread, like PXI callbacks on the DS */
    for (int i = 0; i < ALARMS; i++) {
        void (*cb)(void *) = NULL;
        void *arg = NULL;
        int n = 0;
        LOCK();
        if (s_alarms[i].pending > 0) {
            n = s_alarms[i].pending;
            s_alarms[i].pending = 0;
            cb = s_alarms[i].callback;
            arg = s_alarms[i].arg;
        }
        UNLOCK();
        while (cb != NULL && n-- > 0) cb(arg);
    }
}

void pc_snd_reset(void) {
    SND_Init();
}
