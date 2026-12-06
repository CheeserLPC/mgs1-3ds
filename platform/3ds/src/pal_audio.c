#include "pal_3ds.h"
#include <3ds.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* =========================================================================
 * Constants & Hardware Parameters
 * ========================================================================= */

#define PAL_SAMPLE_RATE    44100
#define MIX_BUF_FRAMES     128
#define NUM_WAVEBUFS       64
#define MIX_SUBBLOCK       64

#define SPU_NUM_VOICES     24
#define SPU_RAM_SIZE       (512 * 1024)
#define SPU_ALLOC_BASE     0x1010

#define XA_QUEUE_CAP       32
#define XA_MAX_FRAMES_SEC  4032

static inline int16_t clamp_s16(int32_t v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

static inline int16_t boost_and_limit_s16(int32_t v)
{
    /* ~2.5x (+8 dB) master gain for 3DS speakers with soft knee above +/-24576 */
    v = (v * 5) >> 1;
    if (v > 24576) {
        v = 24576 + ((v - 24576) >> 2);
        if (v > 32767) v = 32767;
    } else if (v < -24576) {
        v = -(24576 + ((-v - 24576) >> 2));
        if (v < -32768) v = -32768;
    }
    return (int16_t)v;
}

/* =========================================================================
 * SPU RAM & Register Shadow
 * ========================================================================= */

static uint8_t  sSpuRam[SPU_RAM_SIZE];
static uint16_t sSpuRegs[512];
static uint32_t sSpuTransAddr = SPU_ALLOC_BASE;
static uint32_t sSpuIrqAddr = 0;
static bool     sSpuIrqEnabled = false;
static bool     sSpuIrqEverEnabled = false;
static volatile bool sSpuIrqFlag = false;
static volatile bool sSpuIrqPending = false;
static u32           sSpuIrqCount = 0;

/* =========================================================================
 * PS1 SPU ADPCM Decoder
 * ========================================================================= */

static const int32_t kSpuAdpcmF0[5] = { 0, 60, 115, 98, 122 };
static const int32_t kSpuAdpcmF1[5] = { 0, 0, -52, -55, -60 };

static void spu_decode_adpcm_block(const uint8_t *blk, int16_t out[28],
                                   int32_t *old, int32_t *older, uint8_t *flags_out)
{
    uint8_t header = blk[0];
    uint8_t flags = blk[1];
    int shift = header & 0x0F;
    int filter = (header >> 4) & 0x0F;

    if (shift > 12) shift = 9;
    if (filter > 4) filter = 0;

    int32_t f0 = kSpuAdpcmF0[filter];
    int32_t f1 = kSpuAdpcmF1[filter];
    int32_t s1 = *old;
    int32_t s2 = *older;

    for (int i = 0; i < 14; i++) {
        uint8_t byte = blk[2 + i];
        for (int n = 0; n < 2; n++) {
            int16_t nib = (n == 0) ? (int16_t)((uint16_t)(byte & 0x0F) << 12)
                                   : (int16_t)((uint16_t)(byte & 0xF0) << 8);
            int32_t delta = (int32_t)nib >> shift;
            int32_t pred = (s1 * f0 + s2 * f1 + 32) >> 6;
            int32_t sample = clamp_s16(delta + pred);
            out[i * 2 + n] = (int16_t)sample;
            s2 = s1;
            s1 = sample;
        }
    }

    *old = s1;
    *older = s2;
    if (flags_out) *flags_out = flags;
}

/* =========================================================================
 * SPU Voice State & ADSR
 * ========================================================================= */

typedef enum {
    ADSR_OFF = 0,
    ADSR_ATTACK,
    ADSR_DECAY,
    ADSR_SUSTAIN,
    ADSR_RELEASE
} AdsrPhase;

typedef struct {
    bool active;
    uint32_t start_addr;
    uint32_t cur_addr;
    uint32_t loop_addr;

    int16_t vol_l;
    int16_t vol_r;
    uint16_t pitch;

    uint8_t ar;
    uint8_t dr;
    uint8_t sr;
    uint8_t rr;
    uint8_t sl;
    bool a_exp;
    bool s_exp;
    bool s_dec;
    bool r_exp;

    AdsrPhase adsr_phase;
    int32_t env_level;
    uint32_t env_cycles;

    int16_t block_pcm[28];
    uint8_t block_flags;
    int block_pos;
    int32_t old;
    int32_t older;
    int16_t cur_sample;
    int16_t next_sample;
    uint32_t phase_fp;

    bool reverb;
} SpuVoice;

static SpuVoice sVoices[SPU_NUM_VOICES];
static uint32_t sEndxMask = 0;

static int32_t sSpuMVolL = 0x3FFF;
static int32_t sSpuMVolR = 0x3FFF;
static int32_t sSpuCdVolL = 0x3FFF;
static int32_t sSpuCdVolR = 0x3FFF;
static bool sSpuCdMix = true;

static bool sReverbOn = false;
static int32_t sReverbDepthL = 0;
static int32_t sReverbDepthR = 0;

/* PS1 SPU hardware reverb: runs at 22050 Hz on a work area inside SPU RAM.
 * Configuration comes from the game's reverb registers (0x1F801DC0..0x1F801DFE)
 * and the work-area base (0x1F801DA2). */
#define SPU_REG(a)      ((int32_t)(int16_t)sSpuRegs[((a) - 0x1F801C00u) >> 1])
#define SPU_REGU(a)     ((uint32_t)sSpuRegs[((a) - 0x1F801C00u) >> 1])
static uint32_t sReverbCur = 0;      /* byte offset into work area */
static bool     sReverbTick = false; /* toggles each 44.1 kHz sample */
static int32_t  sReverbOutL = 0;
static int32_t  sReverbOutR = 0;
static int32_t  sReverbPrevOutL = 0;
static int32_t  sReverbPrevOutR = 0;
static int32_t  sReverbInPrevL = 0;
static int32_t  sReverbInPrevR = 0;
static int32_t  sReverbInLpL = 0;
static int32_t  sReverbInLpR = 0;

/* =========================================================================
 * CD-XA Streaming Decoder & Queue
 * ========================================================================= */

typedef struct {
    int16_t pcm[XA_MAX_FRAMES_SEC * 2];
    int frame_count;
    int sample_rate;
    int lba;
} XaSectorSlot;

static XaSectorSlot sXaQueue[XA_QUEUE_CAP];
static int sXaQueueHead = 0;
static int sXaQueueTail = 0;
static int sXaQueueCount = 0;

static int32_t sXaOldL = 0, sXaOlderL = 0;
static int32_t sXaOldR = 0, sXaOlderR = 0;

static int sXaCurFrame = 0;
static uint32_t sXaPhaseNum = 0;
static int16_t sXaPrevL = 0, sXaPrevR = 0;
static int16_t sXaNextL = 0, sXaNextR = 0;
static bool sXaHasSample = false;

static bool sXaActive = false;
static int sXaReportedLba = 0;
static uint32_t sXaIdleSamples = 0;

static const int32_t kXaAdpcmF0[4] = { 0, 60, 115, 98 };
static const int32_t kXaAdpcmF1[4] = { 0, 0, -52, -55 };

static int16_t xa_decode_sample(int32_t nib, int shift, int filter,
                                int32_t *old, int32_t *older)
{
    int32_t delta = nib >> shift;
    int32_t pred = (*old * kXaAdpcmF0[filter] + *older * kXaAdpcmF1[filter] + 32) >> 6;
    int32_t s = clamp_s16(delta + pred);
    *older = *old;
    *old = s;
    return (int16_t)s;
}

static void xa_decode_sector(const uint8_t *raw2352, int lba, XaSectorSlot *slot)
{
    uint8_t coding = raw2352[19];
    bool stereo = (coding & 0x03) == 1;
    int sample_rate = ((coding >> 2) & 0x03) ? 18900 : 37800;
    bool is_8bit = ((coding >> 4) & 0x03) == 1;

    slot->sample_rate = sample_rate;
    slot->lba = lba;
    int out_idx = 0;

    const uint8_t *payload = raw2352 + 24;
    for (int sg_idx = 0; sg_idx < 18; sg_idx++) {
        const uint8_t *sg = payload + sg_idx * 128;

        if (!is_8bit) {
            uint8_t params[8];
            for (int u = 0; u < 4; u++) params[u] = sg[u];
            for (int u = 0; u < 4; u++) params[4 + u] = sg[8 + u];

            if (stereo) {
                for (int pair = 0; pair < 4; pair++) {
                    int uL = pair * 2;
                    int uR = pair * 2 + 1;
                    int shL = params[uL] & 0x0F; if (shL > 12) shL = 9;
                    int flL = (params[uL] >> 4) & 0x03;
                    int shR = params[uR] & 0x0F; if (shR > 12) shR = 9;
                    int flR = (params[uR] >> 4) & 0x03;

                    for (int s = 0; s < 28; s++) {
                        uint8_t b = sg[16 + s * 4 + pair];
                        int32_t nL = (int16_t)((uint16_t)(b & 0x0F) << 12);
                        int32_t nR = (int16_t)((uint16_t)(b & 0xF0) << 8);
                        slot->pcm[out_idx++] = xa_decode_sample(nL, shL, flL, &sXaOldL, &sXaOlderL);
                        slot->pcm[out_idx++] = xa_decode_sample(nR, shR, flR, &sXaOldR, &sXaOlderR);
                    }
                }
            } else {
                for (int u = 0; u < 8; u++) {
                    int sh = params[u] & 0x0F; if (sh > 12) sh = 9;
                    int fl = (params[u] >> 4) & 0x03;
                    int byte_off = u >> 1;
                    bool hi = (u & 1) != 0;

                    for (int s = 0; s < 28; s++) {
                        uint8_t b = sg[16 + s * 4 + byte_off];
                        int32_t nib = hi ? (int16_t)((uint16_t)(b & 0xF0) << 8)
                                         : (int16_t)((uint16_t)(b & 0x0F) << 12);
                        int16_t v = xa_decode_sample(nib, sh, fl, &sXaOldL, &sXaOlderL);
                        slot->pcm[out_idx++] = v;
                        slot->pcm[out_idx++] = v;
                    }
                }
            }
        } else {
            uint8_t params[4];
            for (int u = 0; u < 4; u++) params[u] = sg[u];

            if (stereo) {
                for (int pair = 0; pair < 2; pair++) {
                    int uL = pair * 2;
                    int uR = pair * 2 + 1;
                    int shL = params[uL] & 0x0F; if (shL > 8) shL = 8;
                    int flL = (params[uL] >> 4) & 0x03;
                    int shR = params[uR] & 0x0F; if (shR > 8) shR = 8;
                    int flR = (params[uR] >> 4) & 0x03;

                    for (int s = 0; s < 28; s++) {
                        int32_t nL = (int16_t)((uint16_t)sg[16 + s * 4 + uL] << 8);
                        int32_t nR = (int16_t)((uint16_t)sg[16 + s * 4 + uR] << 8);
                        slot->pcm[out_idx++] = xa_decode_sample(nL, shL, flL, &sXaOldL, &sXaOlderL);
                        slot->pcm[out_idx++] = xa_decode_sample(nR, shR, flR, &sXaOldR, &sXaOlderR);
                    }
                }
            } else {
                for (int u = 0; u < 4; u++) {
                    int sh = params[u] & 0x0F; if (sh > 8) sh = 8;
                    int fl = (params[u] >> 4) & 0x03;
                    for (int s = 0; s < 28; s++) {
                        int32_t n = (int16_t)((uint16_t)sg[16 + s * 4 + u] << 8);
                        int16_t v = xa_decode_sample(n, sh, fl, &sXaOldL, &sXaOlderL);
                        slot->pcm[out_idx++] = v;
                        slot->pcm[out_idx++] = v;
                    }
                }
            }
        }
    }

    slot->frame_count = out_idx / 2;
}

/* =========================================================================
 * NDSP Output & Audio Lock
 * ========================================================================= */

static LightLock sAudioLock;
static bool sAudioInited = false;
static ndspWaveBuf sWaveBufs[NUM_WAVEBUFS];
static int16_t *sWavePcmPool = NULL;
static int sWaveBufCursor = 0;

static void mix_audio_frames(int16_t *out, int nframes);

static int refill_wavebufs(bool try_lock, int max_bufs, int min_queued_guard)
{
    if (!sAudioInited || !sWavePcmPool) return 0;

    if (try_lock) {
        if (LightLock_TryLock(&sAudioLock) != 0) {
            return 0;
        }
    } else {
        LightLock_Lock(&sAudioLock);
    }

    if (min_queued_guard > 0) {
        int queued = 0;
        for (int i = 0; i < NUM_WAVEBUFS; i++) {
            if (sWaveBufs[i].status != NDSP_WBUF_DONE && sWaveBufs[i].status != NDSP_WBUF_FREE) {
                queued++;
            }
        }
        if (queued >= min_queued_guard) {
            LightLock_Unlock(&sAudioLock);
            return 0;
        }
    }

    int filled = 0;
    for (int n = 0; n < NUM_WAVEBUFS && filled < max_bufs; n++) {
        int i = (sWaveBufCursor + n) % NUM_WAVEBUFS;
        if (sWaveBufs[i].status == NDSP_WBUF_DONE || sWaveBufs[i].status == NDSP_WBUF_FREE) {
            mix_audio_frames(sWaveBufs[i].data_pcm16, MIX_BUF_FRAMES);

            DSP_FlushDataCache(sWaveBufs[i].data_pcm16,
                               (u32)(MIX_BUF_FRAMES * 2 * sizeof(int16_t)));
            ndspChnWaveBufAdd(0, &sWaveBufs[i]);
            sWaveBufCursor = (i + 1) % NUM_WAVEBUFS;
            filled++;
        }
    }

    LightLock_Unlock(&sAudioLock);
    return filled;
}

static void audio_ndsp_callback(void *arg)
{
    (void)arg;
    /* Once SPU IRQ has been enabled by the game's sound engine, keep wavebuf
     * mixing strictly on the CPU thread via pal_audio_pump_one() + ps1_spu_tick()
     * so NDSP callbacks never advance stream voices while spu_cb temporarily
     * masks IRQ9 during Sound Task 1 updates. */
    if (!sSpuIrqEverEnabled) {
        refill_wavebufs(false, 1, 3);
    }
}

static void ensure_audio_init(void)
{
    if (sAudioInited) return;

    LightLock_Init(&sAudioLock);
    memset(sVoices, 0, sizeof(sVoices));
    memset(sSpuRegs, 0, sizeof(sSpuRegs));

    sWavePcmPool = (int16_t *)linearAlloc(NUM_WAVEBUFS * MIX_BUF_FRAMES * 2 * sizeof(int16_t));
    if (sWavePcmPool) {
        memset(sWavePcmPool, 0, NUM_WAVEBUFS * MIX_BUF_FRAMES * 2 * sizeof(int16_t));
        ndspChnReset(0);
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
        ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
        ndspChnSetRate(0, (float)PAL_SAMPLE_RATE);
        ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
        float mix[12] = { 1.0f, 1.0f, 0.0f };
        ndspChnSetMix(0, mix);

        for (int i = 0; i < NUM_WAVEBUFS; i++) {
            memset(&sWaveBufs[i], 0, sizeof(ndspWaveBuf));
            sWaveBufs[i].data_pcm16 = sWavePcmPool + i * MIX_BUF_FRAMES * 2;
            sWaveBufs[i].nsamples = MIX_BUF_FRAMES;
            sWaveBufs[i].looping = false;
            DSP_FlushDataCache(sWaveBufs[i].data_pcm16,
                               (u32)(MIX_BUF_FRAMES * 2 * sizeof(int16_t)));
            ndspChnWaveBufAdd(0, &sWaveBufs[i]);
        }
        ndspSetCallback(audio_ndsp_callback, NULL);
    }

    sAudioInited = true;
}

/* =========================================================================
 * Voice Helpers (Caller holds sAudioLock)
 * ========================================================================= */

static void voice_load_block(int idx, SpuVoice *v)
{
    uint32_t addr = v->cur_addr & ~15u;
    if (addr + 16 > SPU_RAM_SIZE) {
        v->active = false;
        v->adsr_phase = ADSR_OFF;
        sEndxMask |= (1u << idx);
        return;
    }
    if (sSpuIrqEnabled && addr == (sSpuIrqAddr & ~15u)) {
        sSpuIrqFlag = true;
        sSpuIrqPending = true;
    }
    spu_decode_adpcm_block(sSpuRam + addr, v->block_pcm, &v->old, &v->older, &v->block_flags);
    if (v->block_flags & 0x04) {
        v->loop_addr = addr;
    }
    v->block_pos = 0;
}

static int16_t voice_next_sample(int idx, SpuVoice *v)
{
    if (!v->active) return 0;

    if (v->block_pos >= 28) {
        if (v->block_flags & 0x01) {
            sEndxMask |= (1u << idx);
            if (v->block_flags & 0x02) {
                v->cur_addr = v->loop_addr;
            } else {
                v->active = false;
                v->adsr_phase = ADSR_OFF;
                return 0;
            }
        } else {
            v->cur_addr += 16;
        }
        voice_load_block(idx, v);
        if (!v->active) return 0;
    }

    return v->block_pcm[v->block_pos++];
}

static void voice_key_on(int idx)
{
    if (idx < 0 || idx >= SPU_NUM_VOICES) return;
    SpuVoice *v = &sVoices[idx];
    uint32_t addr = v->start_addr & ~15u;
    if (addr < 0x1000u || addr + 16 > SPU_RAM_SIZE) {
        v->active = false;
        v->adsr_phase = ADSR_OFF;
        return;
    }
    sEndxMask &= ~(1u << idx);
    v->active = true;
    v->cur_addr = addr;
    v->loop_addr = addr;
    v->old = 0;
    v->older = 0;
    v->phase_fp = 0;
    v->adsr_phase = ADSR_ATTACK;
    v->env_level = 0;
    v->env_cycles = 0;

    voice_load_block(idx, v);
    if (v->active) {
        v->cur_sample = voice_next_sample(idx, v);
        v->next_sample = voice_next_sample(idx, v);
    }
}

static void voice_key_off(int idx)
{
    if (idx < 0 || idx >= SPU_NUM_VOICES) return;
    SpuVoice *v = &sVoices[idx];
    if (v->active && v->adsr_phase != ADSR_RELEASE && v->adsr_phase != ADSR_OFF) {
        v->adsr_phase = ADSR_RELEASE;
        v->env_cycles = 0;
    }
}

static void voice_set_adsr_from_regs(SpuVoice *v, uint16_t adsr1, uint16_t adsr2)
{
    v->sl = (uint8_t)(adsr1 & 0x0F);
    v->dr = (uint8_t)((adsr1 >> 4) & 0x0F);
    v->ar = (uint8_t)((adsr1 >> 8) & 0x7F);
    v->a_exp = ((adsr1 >> 15) & 1) != 0;

    v->rr = (uint8_t)(adsr2 & 0x1F);
    v->r_exp = ((adsr2 >> 5) & 1) != 0;
    v->sr = (uint8_t)((adsr2 >> 6) & 0x7F);
    v->s_dec = ((adsr2 >> 14) & 1) != 0;
    v->s_exp = ((adsr2 >> 15) & 1) != 0;
}

static void voice_step_adsr(SpuVoice *v)
{
    if (!v->active || v->adsr_phase == ADSR_OFF) return;

    int32_t rate = 0;
    bool exp_mode = false;
    bool decreasing = false;

    switch (v->adsr_phase) {
    case ADSR_ATTACK:
        if (v->ar >= 0x7F) return;
        rate = v->ar;
        exp_mode = v->a_exp;
        decreasing = false;
        break;
    case ADSR_DECAY:
        rate = (int32_t)v->dr << 2;
        exp_mode = true;
        decreasing = true;
        break;
    case ADSR_SUSTAIN:
        if (v->sr >= 0x7F) return;
        rate = v->sr;
        exp_mode = v->s_exp;
        decreasing = v->s_dec;
        break;
    case ADSR_RELEASE:
        if (v->rr >= 0x1F) return;
        rate = (int32_t)v->rr << 2;
        exp_mode = v->r_exp;
        decreasing = true;
        break;
    default:
        return;
    }

    int shift = rate >> 2;
    uint32_t period = (shift > 11) ? (1u << (shift - 11)) : 1u;
    if (!decreasing && exp_mode && v->env_level > 0x6000) {
        period <<= 2;
    }

    if (++v->env_cycles < period) return;
    v->env_cycles = 0;

    int32_t step = decreasing ? -(8 - (rate & 3)) : (7 - (rate & 3));
    if (shift < 11) {
        step <<= (11 - shift);
    }
    if (decreasing && exp_mode) {
        step = (step * v->env_level) >> 15;
        if (step == 0 && v->env_level > 0) step = -1;
    }

    v->env_level += step;

    if (v->adsr_phase == ADSR_ATTACK) {
        if (v->env_level >= 0x7FFF) {
            v->env_level = 0x7FFF;
            v->adsr_phase = ADSR_DECAY;
            v->env_cycles = 0;
        }
    } else if (v->adsr_phase == ADSR_DECAY) {
        int32_t target = ((int32_t)v->sl + 1) * 0x800 - 1;
        if (v->env_level <= target) {
            if (v->env_level < 0) v->env_level = 0;
            v->adsr_phase = ADSR_SUSTAIN;
            v->env_cycles = 0;
        }
    } else if (v->adsr_phase == ADSR_SUSTAIN) {
        if (v->env_level >= 0x7FFF) v->env_level = 0x7FFF;
        if (v->env_level <= 0) v->env_level = 0;
    } else if (v->adsr_phase == ADSR_RELEASE) {
        if (v->env_level <= 32) {
            v->env_level = 0;
            v->active = false;
            v->adsr_phase = ADSR_OFF;
        }
    }
}

/* =========================================================================
 * Software 44100 Hz Mixer (Caller holds sAudioLock)
 * ========================================================================= */

static void xa_mix_sample(int16_t *out_l, int16_t *out_r)
{
    if (sXaQueueCount == 0) {
        *out_l = 0;
        *out_r = 0;
        if (sXaActive) {
            sXaIdleSamples++;
            if (sXaIdleSamples >= 294) {
                sXaIdleSamples -= 294;
                sXaReportedLba++;
            }
        }
        return;
    }

    sXaIdleSamples = 0;
    XaSectorSlot *slot = &sXaQueue[sXaQueueHead];

    if (!sXaHasSample) {
        sXaCurFrame = 0;
        sXaPhaseNum = 0;
        sXaPrevL = slot->pcm[0];
        sXaPrevR = slot->pcm[1];
        if (slot->frame_count > 1) {
            sXaNextL = slot->pcm[2];
            sXaNextR = slot->pcm[3];
            sXaCurFrame = 1;
        } else {
            sXaNextL = sXaPrevL;
            sXaNextR = sXaPrevR;
        }
        sXaHasSample = true;
    }

    int32_t frac = (int32_t)(((uint64_t)sXaPhaseNum * 97392ULL) >> 17);
    int32_t sl = sXaPrevL + (((int32_t)(sXaNextL - sXaPrevL) * frac) >> 15);
    int32_t sr = sXaPrevR + (((int32_t)(sXaNextR - sXaPrevR) * frac) >> 15);
    *out_l = (int16_t)sl;
    *out_r = (int16_t)sr;

    sXaPhaseNum += (uint32_t)slot->sample_rate;
    while (sXaPhaseNum >= PAL_SAMPLE_RATE) {
        sXaPhaseNum -= PAL_SAMPLE_RATE;
        sXaPrevL = sXaNextL;
        sXaPrevR = sXaNextR;
        sXaCurFrame++;
        if (sXaCurFrame >= slot->frame_count) {
            sXaQueueHead = (sXaQueueHead + 1) % XA_QUEUE_CAP;
            sXaQueueCount--;
            sXaCurFrame = 0;
            if (sXaQueueCount == 0) {
                sXaNextL = 0;
                sXaNextR = 0;
                sXaHasSample = false;
                break;
            }
            slot = &sXaQueue[sXaQueueHead];
            sXaReportedLba = slot->lba;
        }
        sXaNextL = slot->pcm[sXaCurFrame * 2];
        sXaNextR = slot->pcm[sXaCurFrame * 2 + 1];
    }
}

static inline int32_t rv_read(uint32_t base, uint32_t size, int32_t off)
{
    int32_t rel = (int32_t)sReverbCur + off;
    int32_t sz = (int32_t)size;
    while (rel < 0) rel += sz;
    while (rel >= sz) rel -= sz;
    return *(const int16_t *)(sSpuRam + base + (uint32_t)rel);
}

static inline void rv_write(uint32_t base, uint32_t size, int32_t off, int32_t v)
{
    int32_t rel = (int32_t)sReverbCur + off;
    int32_t sz = (int32_t)size;
    while (rel < 0) rel += sz;
    while (rel >= sz) rel -= sz;
    *(int16_t *)(sSpuRam + base + (uint32_t)rel) = clamp_s16(v);
}

#define RV_OFF(reg) ((int32_t)(SPU_REGU(reg) * 8u))

typedef struct {
    uint32_t base, size;
    int32_t vIIR, vWALL, vAPF1, vAPF2;
    int32_t vC1, vC2, vC3, vC4;
    int32_t vLIN, vRIN;
    int32_t dAPF1, dAPF2;
    int32_t mLSAME, mRSAME, dLSAME, dRSAME;
    int32_t mLDIFF, mRDIFF, dLDIFF, dRDIFF;
    int32_t mLC1, mLC2, mLC3, mLC4;
    int32_t mRC1, mRC2, mRC3, mRC4;
    int32_t mLAPF1, mRAPF1, mLAPF2, mRAPF2;
} RvParams;

static void reverb_load_params(RvParams *rp)
{
    uint32_t base = (SPU_REGU(0x1F801DA2u) * 8u) & (SPU_RAM_SIZE - 1u);
    if (base < 0x1000u) base = 0x1000u;
    uint32_t size = SPU_RAM_SIZE - base;
    rp->base = base;
    rp->size = (size >= 64u) ? (size & ~1u) : 0u;
    rp->vIIR   = SPU_REG(0x1F801DC4u);
    rp->vWALL  = SPU_REG(0x1F801DCEu);
    rp->vAPF1  = SPU_REG(0x1F801DD0u);
    rp->vAPF2  = SPU_REG(0x1F801DD2u);
    rp->vC1    = SPU_REG(0x1F801DC6u);
    rp->vC2    = SPU_REG(0x1F801DC8u);
    rp->vC3    = SPU_REG(0x1F801DCAu);
    rp->vC4    = SPU_REG(0x1F801DCCu);
    rp->vLIN   = SPU_REG(0x1F801DFCu);
    rp->vRIN   = SPU_REG(0x1F801DFEu);
    rp->dAPF1  = RV_OFF(0x1F801DC0u);
    rp->dAPF2  = RV_OFF(0x1F801DC2u);
    rp->mLSAME = RV_OFF(0x1F801DD4u);
    rp->mRSAME = RV_OFF(0x1F801DD6u);
    rp->dLSAME = RV_OFF(0x1F801DE0u);
    rp->dRSAME = RV_OFF(0x1F801DE2u);
    rp->mLDIFF = RV_OFF(0x1F801DE4u);
    rp->mRDIFF = RV_OFF(0x1F801DE6u);
    rp->dLDIFF = RV_OFF(0x1F801DF0u);
    rp->dRDIFF = RV_OFF(0x1F801DF2u);
    rp->mLC1   = RV_OFF(0x1F801DD8u);
    rp->mLC2   = RV_OFF(0x1F801DDCu);
    rp->mLC3   = RV_OFF(0x1F801DE8u);
    rp->mLC4   = RV_OFF(0x1F801DECu);
    rp->mRC1   = RV_OFF(0x1F801DDAu);
    rp->mRC2   = RV_OFF(0x1F801DDEu);
    rp->mRC3   = RV_OFF(0x1F801DEAu);
    rp->mRC4   = RV_OFF(0x1F801DEEu);
    rp->mLAPF1 = RV_OFF(0x1F801DF4u);
    rp->mRAPF1 = RV_OFF(0x1F801DF6u);
    rp->mLAPF2 = RV_OFF(0x1F801DF8u);
    rp->mRAPF2 = RV_OFF(0x1F801DFAu);
}

/* One 22050 Hz reverb step. in_l/in_r are the summed reverb-enabled voices. */
static void reverb_step(const RvParams *rp, int32_t in_l, int32_t in_r)
{
    uint32_t base = rp->base;
    uint32_t size = rp->size;
    if (size == 0u) return;
    if (sReverbCur >= size) sReverbCur = 0;

    int32_t vIIR   = rp->vIIR;
    int32_t vWALL  = rp->vWALL;
    int32_t vAPF1  = rp->vAPF1;
    int32_t vAPF2  = rp->vAPF2;

    int32_t lin = (in_l * rp->vLIN) >> 15;
    int32_t rin = (in_r * rp->vRIN) >> 15;

    /* Same-side reflections */
    int32_t p, t;
    p = rv_read(base, size, rp->mLSAME - 2);
    t = lin + ((rv_read(base, size, rp->dLSAME) * vWALL) >> 15) - p;
    rv_write(base, size, rp->mLSAME, ((t * vIIR) >> 15) + p);
    p = rv_read(base, size, rp->mRSAME - 2);
    t = rin + ((rv_read(base, size, rp->dRSAME) * vWALL) >> 15) - p;
    rv_write(base, size, rp->mRSAME, ((t * vIIR) >> 15) + p);

    /* Different-side reflections */
    p = rv_read(base, size, rp->mLDIFF - 2);
    t = lin + ((rv_read(base, size, rp->dRDIFF) * vWALL) >> 15) - p;
    rv_write(base, size, rp->mLDIFF, ((t * vIIR) >> 15) + p);
    p = rv_read(base, size, rp->mRDIFF - 2);
    t = rin + ((rv_read(base, size, rp->dLDIFF) * vWALL) >> 15) - p;
    rv_write(base, size, rp->mRDIFF, ((t * vIIR) >> 15) + p);

    /* Early echo (comb filter) */
    int32_t lout = ((rp->vC1 * rv_read(base, size, rp->mLC1)) >> 15) +
                   ((rp->vC2 * rv_read(base, size, rp->mLC2)) >> 15) +
                   ((rp->vC3 * rv_read(base, size, rp->mLC3)) >> 15) +
                   ((rp->vC4 * rv_read(base, size, rp->mLC4)) >> 15);
    int32_t rout = ((rp->vC1 * rv_read(base, size, rp->mRC1)) >> 15) +
                   ((rp->vC2 * rv_read(base, size, rp->mRC2)) >> 15) +
                   ((rp->vC3 * rv_read(base, size, rp->mRC3)) >> 15) +
                   ((rp->vC4 * rv_read(base, size, rp->mRC4)) >> 15);

    /* Late reverb: all-pass filter 1 */
    int32_t ap1l = rv_read(base, size, rp->mLAPF1 - rp->dAPF1);
    int32_t ap1r = rv_read(base, size, rp->mRAPF1 - rp->dAPF1);
    lout = clamp_s16(lout - ((vAPF1 * ap1l) >> 15));
    rout = clamp_s16(rout - ((vAPF1 * ap1r) >> 15));
    rv_write(base, size, rp->mLAPF1, lout);
    rv_write(base, size, rp->mRAPF1, rout);
    lout = clamp_s16(((lout * vAPF1) >> 15) + ap1l);
    rout = clamp_s16(((rout * vAPF1) >> 15) + ap1r);

    /* Late reverb: all-pass filter 2 */
    int32_t ap2l = rv_read(base, size, rp->mLAPF2 - rp->dAPF2);
    int32_t ap2r = rv_read(base, size, rp->mRAPF2 - rp->dAPF2);
    lout = clamp_s16(lout - ((vAPF2 * ap2l) >> 15));
    rout = clamp_s16(rout - ((vAPF2 * ap2r) >> 15));
    rv_write(base, size, rp->mLAPF2, lout);
    rv_write(base, size, rp->mRAPF2, rout);
    lout = clamp_s16(((lout * vAPF2) >> 15) + ap2l);
    rout = clamp_s16(((rout * vAPF2) >> 15) + ap2r);

    sReverbOutL = lout;
    sReverbOutR = rout;

    sReverbCur += 2u;
    if (sReverbCur >= size) sReverbCur = 0;
}

static void mix_audio_frames(int16_t *out, int nframes)
{
    bool do_reverb = sReverbOn;
    RvParams rp;
    if (do_reverb) {
        reverb_load_params(&rp);
    }
    int pos = 0;
    while (pos < nframes) {
        int chunk = nframes - pos;
        if (chunk > MIX_SUBBLOCK) chunk = MIX_SUBBLOCK;

        int32_t buf_l[MIX_SUBBLOCK];
        int32_t buf_r[MIX_SUBBLOCK];
        int32_t rev_l[MIX_SUBBLOCK];
        int32_t rev_r[MIX_SUBBLOCK];
        memset(buf_l, 0, (size_t)chunk * sizeof(int32_t));
        memset(buf_r, 0, (size_t)chunk * sizeof(int32_t));
        if (do_reverb) {
            memset(rev_l, 0, (size_t)chunk * sizeof(int32_t));
            memset(rev_r, 0, (size_t)chunk * sizeof(int32_t));
        }

        for (int vi = 0; vi < SPU_NUM_VOICES; vi++) {
            SpuVoice *v = &sVoices[vi];
            if (!v->active) continue;

            int32_t vl_gain = v->vol_l;
            int32_t vr_gain = v->vol_r;
            uint32_t phase_step = (uint32_t)v->pitch << 4;
            bool use_rev = do_reverb && v->reverb;
            bool steady_env = (v->adsr_phase == ADSR_SUSTAIN && v->sr >= 0x7F) ||
                              (v->adsr_phase == ADSR_ATTACK && v->ar >= 0x7F);

            uint32_t phase_fp = v->phase_fp;
            int32_t cur_s = v->cur_sample;
            int32_t next_s = v->next_sample;

            if (steady_env) {
                int32_t gl = (v->env_level * vl_gain) >> 14;
                int32_t gr = (v->env_level * vr_gain) >> 14;
                if (gl == 0 && gr == 0) {
                    for (int f = 0; f < chunk; f++) {
                        phase_fp += phase_step;
                        while (phase_fp >= 0x10000u) {
                            phase_fp -= 0x10000u;
                            cur_s = next_s;
                            next_s = voice_next_sample(vi, v);
                            if (!v->active) break;
                        }
                        if (!v->active) break;
                    }
                } else if (use_rev) {
                    for (int f = 0; f < chunk; f++) {
                        int32_t frac = (int32_t)((phase_fp >> 1) & 0x7FFF);
                        int32_t samp = cur_s + (((next_s - cur_s) * frac) >> 15);
                        int32_t vl = (samp * gl) >> 15;
                        int32_t vr = (samp * gr) >> 15;
                        buf_l[f] += vl;
                        buf_r[f] += vr;
                        rev_l[f] += vl;
                        rev_r[f] += vr;
                        phase_fp += phase_step;
                        while (phase_fp >= 0x10000u) {
                            phase_fp -= 0x10000u;
                            cur_s = next_s;
                            next_s = voice_next_sample(vi, v);
                            if (!v->active) break;
                        }
                        if (!v->active) break;
                    }
                } else {
                    for (int f = 0; f < chunk; f++) {
                        int32_t frac = (int32_t)((phase_fp >> 1) & 0x7FFF);
                        int32_t samp = cur_s + (((next_s - cur_s) * frac) >> 15);
                        buf_l[f] += (samp * gl) >> 15;
                        buf_r[f] += (samp * gr) >> 15;
                        phase_fp += phase_step;
                        while (phase_fp >= 0x10000u) {
                            phase_fp -= 0x10000u;
                            cur_s = next_s;
                            next_s = voice_next_sample(vi, v);
                            if (!v->active) break;
                        }
                        if (!v->active) break;
                    }
                }
            } else {
                for (int f = 0; f < chunk; f++) {
                    voice_step_adsr(v);
                    if (!v->active) break;

                    int32_t frac = (int32_t)((phase_fp >> 1) & 0x7FFF);
                    int32_t samp = cur_s + (((next_s - cur_s) * frac) >> 15);

                    int32_t env_samp = (samp * v->env_level) >> 15;
                    int32_t vl = (env_samp * vl_gain) >> 14;
                    int32_t vr = (env_samp * vr_gain) >> 14;

                    buf_l[f] += vl;
                    buf_r[f] += vr;
                    if (use_rev) {
                        rev_l[f] += vl;
                        rev_r[f] += vr;
                    }

                    phase_fp += phase_step;
                    while (phase_fp >= 0x10000u) {
                        phase_fp -= 0x10000u;
                        cur_s = next_s;
                        next_s = voice_next_sample(vi, v);
                        if (!v->active) break;
                    }
                }
            }
            v->phase_fp = phase_fp;
            v->cur_sample = (int16_t)cur_s;
            v->next_sample = (int16_t)next_s;
        }

        for (int f = 0; f < chunk; f++) {
            int32_t acc_l = buf_l[f];
            int32_t acc_r = buf_r[f];

            if (do_reverb) {
                /* Hardware reverb runs at half rate (22050 Hz); anti-alias input & linearly interpolate output */
                int32_t rout_l, rout_r;
                sReverbTick = !sReverbTick;
                if (sReverbTick) {
                    int32_t avg_l = (sReverbInPrevL + rev_l[f]) >> 1;
                    int32_t avg_r = (sReverbInPrevR + rev_r[f]) >> 1;
                    sReverbInLpL = (avg_l + sReverbInLpL) >> 1;
                    sReverbInLpR = (avg_r + sReverbInLpR) >> 1;
                    sReverbPrevOutL = sReverbOutL;
                    sReverbPrevOutR = sReverbOutR;
                    reverb_step(&rp, clamp_s16(sReverbInLpL), clamp_s16(sReverbInLpR));
                    rout_l = (sReverbPrevOutL + sReverbOutL) >> 1;
                    rout_r = (sReverbPrevOutR + sReverbOutR) >> 1;
                } else {
                    sReverbInPrevL = rev_l[f];
                    sReverbInPrevR = rev_r[f];
                    rout_l = sReverbOutL;
                    rout_r = sReverbOutR;
                }
                acc_l += (rout_l * sReverbDepthL) >> 15;
                acc_r += (rout_r * sReverbDepthR) >> 15;
            }

            acc_l = (acc_l * sSpuMVolL) >> 14;
            acc_r = (acc_r * sSpuMVolR) >> 14;

            if (sXaQueueCount > 0 || sXaActive) {
                int16_t cd_l = 0, cd_r = 0;
                xa_mix_sample(&cd_l, &cd_r);

                if (sSpuCdMix) {
                    int32_t cd_scaled_l = ((int32_t)cd_l * sSpuCdVolL) >> 14;
                    int32_t cd_scaled_r = ((int32_t)cd_r * sSpuCdVolR) >> 14;
                    acc_l += cd_scaled_l;
                    acc_r += cd_scaled_r;
                }
            }

            int idx = (pos + f) * 2;
            out[idx]     = boost_and_limit_s16(acc_l);
            out[idx + 1] = boost_and_limit_s16(acc_r);
        }

        pos += chunk;
    }

    if (sXaQueueCount > 0) {
        const XaSectorSlot *slot = &sXaQueue[sXaQueueHead];
        if (slot->frame_count > 0) {
            sXaReportedLba = slot->lba + (sXaCurFrame * 32) / slot->frame_count;
        }
    }
}

/* =========================================================================
 * Public PAL Audio / SPU / CD-XA Interface
 * ========================================================================= */

static int16_t spu_reg_to_vol(u16 val)
{
    if (val & 0x8000u) {
        /* Sweep mode: approximate using lower bits */
        return 0x3FFFu;
    }
    int16_t s = (int16_t)(val << 1) >> 1;
    if (s > 0x3FFF) s = 0x3FFF;
    if (s < -0x3FFF) s = -0x3FFF;
    return s;
}

void pal_audio_init(void)
{
    ensure_audio_init();
}

void pal_audio_pump(void)
{
    if (!sAudioInited) return;
    refill_wavebufs(true, NUM_WAVEBUFS, 0);
}

int pal_audio_pump_one(void)
{
    if (!sAudioInited) return 0;
    return refill_wavebufs(true, 1, 0);
}

int pal_audio_spu_irq_masked(void)
{
    return (sAudioInited && sSpuIrqEverEnabled && !sSpuIrqEnabled && sVoices[23].active && !sXaActive) ? 1 : 0;
}

int pal_audio_consume_spu_irq(void)
{
    if (!sAudioInited || !sSpuIrqEnabled || !sSpuIrqPending) {
        return 0;
    }
    sSpuIrqPending = false;
    sSpuIrqCount++;
    return 1;
}

void pal_audio_spu_write_reg(u32 addr, u16 val)
{
    ensure_audio_init();
    if (addr < 0x1F801C00u || addr >= 0x1F802000u) return;

    u32 idx = (addr - 0x1F801C00u) >> 1;
    sSpuRegs[idx & 511u] = val;

    LightLock_Lock(&sAudioLock);

    if (addr < 0x1F801D80u) {
        int v = (int)((addr - 0x1F801C00u) >> 4);
        u32 reg = addr & 0x0Fu;
        if (v >= 0 && v < SPU_NUM_VOICES) {
            SpuVoice *sv = &sVoices[v];
            switch (reg) {
            case 0x0: sv->vol_l = spu_reg_to_vol(val); break;
            case 0x2: sv->vol_r = spu_reg_to_vol(val); break;
            case 0x4: sv->pitch = (val > 0x4000u) ? 0x4000u : val; break;
            case 0x6: sv->start_addr = (uint32_t)val * 8u; break;
            case 0x8:
            case 0xA: {
                u32 base = (0x1F801C00u + (u32)v * 16u - 0x1F801C00u) >> 1;
                voice_set_adsr_from_regs(sv, sSpuRegs[base + 4u], sSpuRegs[base + 5u]);
                break;
            }
            case 0xC: sv->env_level = (int16_t)val; break;
            case 0xE: sv->loop_addr = (uint32_t)val * 8u; break;
            default: break;
            }
        }
    } else {
        switch (addr) {
        case 0x1F801D80u: sSpuMVolL = spu_reg_to_vol(val); break;
        case 0x1F801D82u: sSpuMVolR = spu_reg_to_vol(val); break;
        case 0x1F801D84u: sReverbDepthL = (int16_t)val; break;
        case 0x1F801D86u: sReverbDepthR = (int16_t)val; break;
        case 0x1F801DA2u:
            sReverbCur = 0;
            sReverbOutL = 0;
            sReverbOutR = 0;
            sReverbPrevOutL = 0;
            sReverbPrevOutR = 0;
            sReverbInPrevL = 0;
            sReverbInPrevR = 0;
            sReverbInLpL = 0;
            sReverbInLpR = 0;
            break;
        case 0x1F801D88u:
            for (int i = 0; i < 16; i++) {
                if (val & (1u << i)) voice_key_on(i);
            }
            break;
        case 0x1F801D8Au:
            for (int i = 0; i < 8; i++) {
                if (val & (1u << i)) voice_key_on(16 + i);
            }
            break;
        case 0x1F801D8Cu:
            for (int i = 0; i < 16; i++) {
                if (val & (1u << i)) voice_key_off(i);
            }
            break;
        case 0x1F801D8Eu:
            for (int i = 0; i < 8; i++) {
                if (val & (1u << i)) voice_key_off(16 + i);
            }
            break;
        case 0x1F801D98u:
            for (int i = 0; i < 16; i++) {
                sVoices[i].reverb = (val & (1u << i)) != 0;
            }
            break;
        case 0x1F801D9Au:
            for (int i = 0; i < 8; i++) {
                sVoices[16 + i].reverb = (val & (1u << i)) != 0;
            }
            break;
        case 0x1F801DA4u:
            sSpuIrqAddr = ((uint32_t)val * 8u) & (SPU_RAM_SIZE - 1u);
            break;
        case 0x1F801DA6u:
            sSpuTransAddr = ((uint32_t)val * 8u) & (SPU_RAM_SIZE - 1u);
            break;
        case 0x1F801DA8u:
            if (sSpuTransAddr + 1u < SPU_RAM_SIZE) {
                sSpuRam[sSpuTransAddr] = (uint8_t)(val & 0xFFu);
                sSpuRam[sSpuTransAddr + 1u] = (uint8_t)((val >> 8) & 0xFFu);
                sSpuTransAddr = (sSpuTransAddr + 2u) & (SPU_RAM_SIZE - 1u);
            }
            break;
        case 0x1F801DAAu:
            sSpuCdMix = (val & 0x0001u) != 0;
            sReverbOn = (val & 0x0080u) != 0;
            sSpuIrqEnabled = (val & 0x0040u) != 0;
            if (sSpuIrqEnabled) {
                sSpuIrqEverEnabled = true;
            } else {
                sSpuIrqFlag = false;
                sSpuIrqPending = false;
            }
            break;
        case 0x1F801DB0u: {
            int32_t v = (int16_t)val;
            if (v > 0x3FFF) v = 0x3FFF;
            if (v < -0x3FFF) v = -0x3FFF;
            sSpuCdVolL = v;
            break;
        }
        case 0x1F801DB2u: {
            int32_t v = (int16_t)val;
            if (v > 0x3FFF) v = 0x3FFF;
            if (v < -0x3FFF) v = -0x3FFF;
            sSpuCdVolR = v;
            break;
        }
        default:
            break;
        }
    }

    LightLock_Unlock(&sAudioLock);
}

u16 pal_audio_spu_read_reg(u32 addr)
{
    ensure_audio_init();
    if (addr < 0x1F801C00u || addr >= 0x1F802000u) return 0;

    if (addr == 0x1F801DAEu) {
        u32 cnt_idx = (0x1F801DAAu - 0x1F801C00u) >> 1;
        u16 stat = sSpuRegs[cnt_idx] & 0x3Fu;
        if (sSpuIrqFlag) stat |= 0x0040u;
        return stat;
    }
    if (addr == 0x1F801D9Cu) {
        return (u16)(sEndxMask & 0xFFFFu);
    }
    if (addr == 0x1F801D9Eu) {
        return (u16)((sEndxMask >> 16) & 0xFFu);
    }
    if (addr < 0x1F801D80u) {
        int v = (int)((addr - 0x1F801C00u) >> 4);
        if (v >= 0 && v < SPU_NUM_VOICES) {
            u32 reg = addr & 0x0Fu;
            if (reg == 0xCu) {
                return (u16)sVoices[v].env_level;
            }
            if (reg == 0xEu) {
                return (u16)((sVoices[v].loop_addr >> 3) & 0xFFFFu);
            }
        }
    }

    u32 idx = (addr - 0x1F801C00u) >> 1;
    return sSpuRegs[idx & 511u];
}

void pal_audio_spu_dma_write(const u8 *src, u32 bytes)
{
    if (!src || bytes == 0) return;
    ensure_audio_init();

    LightLock_Lock(&sAudioLock);
    uint32_t dst = sSpuTransAddr & (SPU_RAM_SIZE - 1u);
    uint32_t rem = bytes;
    const uint8_t *p = src;
    while (rem > 0) {
        uint32_t chunk = SPU_RAM_SIZE - dst;
        if (chunk > rem) chunk = rem;
        memcpy(sSpuRam + dst, p, chunk);
        dst = (dst + chunk) & (SPU_RAM_SIZE - 1u);
        p += chunk;
        rem -= chunk;
    }
    sSpuTransAddr = dst;
    LightLock_Unlock(&sAudioLock);
}

void pal_audio_spu_dma_read(u8 *dst, u32 bytes)
{
    if (!dst || bytes == 0) return;
    ensure_audio_init();

    LightLock_Lock(&sAudioLock);
    uint32_t src = sSpuTransAddr & (SPU_RAM_SIZE - 1u);
    uint32_t rem = bytes;
    uint8_t *p = dst;
    while (rem > 0) {
        uint32_t chunk = SPU_RAM_SIZE - src;
        if (chunk > rem) chunk = rem;
        memcpy(p, sSpuRam + src, chunk);
        src = (src + chunk) & (SPU_RAM_SIZE - 1u);
        p += chunk;
        rem -= chunk;
    }
    sSpuTransAddr = src;
    LightLock_Unlock(&sAudioLock);
}

void pal_audio_xa_start(int start_lba)
{
    ensure_audio_init();
    LightLock_Lock(&sAudioLock);
    sXaQueueHead = 0;
    sXaQueueTail = 0;
    sXaQueueCount = 0;
    sXaOldL = sXaOlderL = 0;
    sXaOldR = sXaOlderR = 0;
    sXaCurFrame = 0;
    sXaPhaseNum = 0;
    sXaPrevL = sXaPrevR = 0;
    sXaNextL = sXaNextR = 0;
    sXaHasSample = false;
    sXaActive = true;
    sXaReportedLba = start_lba;
    sXaIdleSamples = 0;
    LightLock_Unlock(&sAudioLock);
}

void pal_audio_xa_stop(void)
{
    if (!sAudioInited) return;
    LightLock_Lock(&sAudioLock);
    sXaActive = false;
    sXaQueueHead = 0;
    sXaQueueTail = 0;
    sXaQueueCount = 0;
    sXaHasSample = false;
    LightLock_Unlock(&sAudioLock);
}

int pal_audio_xa_need_sectors(void)
{
    if (!sAudioInited || !sXaActive) return 0;
    LightLock_Lock(&sAudioLock);
    int need = (sXaQueueCount < 8) ? (8 - sXaQueueCount) : 0;
    LightLock_Unlock(&sAudioLock);
    return need;
}

void pal_audio_xa_feed_sector(const u8 *raw2352, int lba)
{
    if (!raw2352) return;
    ensure_audio_init();
    LightLock_Lock(&sAudioLock);
    if (sXaQueueCount < XA_QUEUE_CAP) {
        XaSectorSlot *slot = &sXaQueue[sXaQueueTail];
        xa_decode_sector(raw2352, lba, slot);
        sXaQueueTail = (sXaQueueTail + 1) % XA_QUEUE_CAP;
        sXaQueueCount++;
    }
    LightLock_Unlock(&sAudioLock);
}

int pal_audio_xa_get_lba(int fallback_lba)
{
    if (!sAudioInited) return fallback_lba;
    LightLock_Lock(&sAudioLock);
    int lba = sXaActive ? sXaReportedLba : fallback_lba;
    LightLock_Unlock(&sAudioLock);
    return lba;
}
