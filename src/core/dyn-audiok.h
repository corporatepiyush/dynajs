#ifndef DYN_AUDIOK_H
#define DYN_AUDIOK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIOK_MAX_RATE     384000u
#define AUDIOK_MIN_RATE     8000u
#define AUDIOK_MAX_CHANNELS 8u
#define AUDIOK_MAX_FRAMES   (128u * 1024u * 1024u)

typedef enum {
    AUDIOK_OK = 0,
    AUDIOK_ERR_INVAL = -1,
    AUDIOK_ERR_FORMAT = -2,
    AUDIOK_ERR_LIMIT = -3,
    AUDIOK_ERR_NOMEM = -4,
    AUDIOK_ERR_UNSUPPORTED = -5,
    AUDIOK_ERR_DEVICE = -6
} audiok_rc_t;

typedef enum {
    AUDIOK_FMT_UNKNOWN = 0,
    AUDIOK_FMT_WAV = 1,
    AUDIOK_FMT_AIFF = 2,
    AUDIOK_FMT_FLAC = 3,
    AUDIOK_FMT_MP3 = 4,
    AUDIOK_FMT_OPUS = 5,
    AUDIOK_FMT_RAW_F32 = 6,
    AUDIOK_FMT_RAW_S16 = 7
} audiok_format_t;

typedef enum {
    AUDIOK_BACKEND_AUTO = 0,
    AUDIOK_BACKEND_NULL = 1,
    AUDIOK_BACKEND_LOOPBACK = 2,
    AUDIOK_BACKEND_COREAUDIO = 3,
    AUDIOK_BACKEND_ALSA = 4,
    AUDIOK_BACKEND_PULSE = 5,
    AUDIOK_BACKEND_OSS = 6
} audiok_backend_t;

typedef enum {
    AUDIOK_DIR_PLAYBACK = 1,
    AUDIOK_DIR_CAPTURE = 2,
    AUDIOK_DIR_DUPLEX = 3
} audiok_dir_t;

typedef struct {
    float* samples;
    uint32_t sample_rate;
    uint32_t channels;
    size_t frames;
} audiok_pcm_t;

typedef struct {
    audiok_format_t format;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t bits_per_sample;
    uint32_t bitrate_kbps;
    size_t frames;
    double duration_sec;
    int is_lossless;
} audiok_info_t;

typedef struct {
    int bitrate_kbps;
    int quality;
    int compression_level;
    int frame_ms;
    int bits_per_sample;
    int vbr;
} audiok_encode_opts_t;

typedef struct {
    uint32_t taps_per_phase;
    uint32_t num_phases;
    double cutoff_scale;
    double stopband_db;
} audiok_resample_opts_t;

typedef struct audiok_resampler audiok_resampler_t;
typedef struct audiok_spsc audiok_spsc_t;
typedef struct audiok_dev audiok_dev_t;

typedef struct {
    audiok_backend_t backend;
    audiok_dir_t direction;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t period_frames;
    uint32_t buffer_frames;
    const char* device_name;
    void (*wakeup_cb)(void* ud);
    void* wakeup_ud;
} audiok_dev_cfg_t;

typedef struct {
    uint64_t frames_played;
    uint64_t frames_captured;
    uint64_t xruns;
    uint64_t wakeups;
    uint32_t ring_avail_read;
    uint32_t ring_avail_write;
    audiok_backend_t active_backend;
    int running;
} audiok_dev_stats_t;

void audiok_pcm_free(audiok_pcm_t* pcm);
const char* audiok_format_name(audiok_format_t fmt);
audiok_format_t audiok_format_from_name(const char* s);
const char* audiok_backend_name(audiok_backend_t b);
audiok_backend_t audiok_backend_from_name(const char* s);

int audiok_has_opus(void);
int audiok_has_hardware_backend(audiok_backend_t b);

audiok_format_t audiok_detect(const uint8_t* buf, size_t len);
int audiok_probe(const uint8_t* buf, size_t len, audiok_info_t* info);
int audiok_decode(const uint8_t* buf, size_t len, audiok_pcm_t* pcm_out, audiok_info_t* info_out);
int audiok_encode(const audiok_pcm_t* pcm, audiok_format_t fmt, const audiok_encode_opts_t* opts,
                  uint8_t** out_buf, size_t* out_len);

int audiok_resampler_create(uint32_t in_rate, uint32_t out_rate, uint32_t channels,
                            const audiok_resample_opts_t* opts, audiok_resampler_t** out);
void audiok_resampler_destroy(audiok_resampler_t* rs);
void audiok_resampler_reset(audiok_resampler_t* rs);
size_t audiok_resampler_max_out(const audiok_resampler_t* rs, size_t in_frames);
int audiok_resampler_process(audiok_resampler_t* rs, const float* in, size_t in_frames,
                             float* out, size_t out_cap, size_t* out_frames);
int audiok_resample_oneshot(const audiok_pcm_t* src, uint32_t out_rate,
                            const audiok_resample_opts_t* opts, audiok_pcm_t* dst);

audiok_spsc_t* audiok_spsc_create(uint32_t channels, uint32_t cap_frames);
void audiok_spsc_destroy(audiok_spsc_t* q);
void audiok_spsc_reset(audiok_spsc_t* q);
uint32_t audiok_spsc_avail_read(audiok_spsc_t* q);
uint32_t audiok_spsc_avail_write(audiok_spsc_t* q);
uint32_t audiok_spsc_write(audiok_spsc_t* q, const float* in, uint32_t frames);
uint32_t audiok_spsc_read(audiok_spsc_t* q, float* out, uint32_t frames);

int audiok_dev_open(const audiok_dev_cfg_t* cfg, audiok_dev_t** out);
void audiok_dev_close(audiok_dev_t* dev);
int audiok_dev_start(audiok_dev_t* dev);
int audiok_dev_stop(audiok_dev_t* dev);
uint32_t audiok_dev_write_frames(audiok_dev_t* dev, const float* interleaved, uint32_t frames);
uint32_t audiok_dev_read_frames(audiok_dev_t* dev, float* interleaved, uint32_t frames);
void audiok_dev_stats(audiok_dev_t* dev, audiok_dev_stats_t* stats);

#define AUDIOK_MAX_FFT   65536u
#define AUDIOK_MAX_MELS  1024u

typedef int (*audiok_stop_fn)(void* arg);

typedef struct {
    uint32_t n_fft;
    uint32_t hop;
    int window;
    double beta;
    int center;
} audiok_stft_opts_t;

typedef struct {
    double sample_rate;
    uint32_t n_fft;
    uint32_t hop;
    uint32_t n_mels;
    double f_min;
    double f_max;
    double power;
    int window;
    double beta;
    int center;
    int log_mel;
    int slaney_norm;
} audiok_mel_opts_t;

size_t audiok_stft_frames(size_t len, uint32_t n_fft, uint32_t hop, int center);
int audiok_stft(const float* x, size_t len, const audiok_stft_opts_t* opts,
                float* out_re, float* out_im, size_t* out_frames, audiok_stop_fn stop, void* stop_arg);
int audiok_istft(const float* re, const float* im, size_t n_frames, const audiok_stft_opts_t* opts,
                 float* out, size_t out_len, audiok_stop_fn stop, void* stop_arg);
int audiok_mel_filterbank(double sample_rate, uint32_t n_fft, uint32_t n_mels,
                          double f_min, double f_max, int slaney_norm, float* out_fb);
int audiok_mel_spectrogram(const float* x, size_t len, const audiok_mel_opts_t* opts,
                           float* out_mel, size_t* out_frames, audiok_stop_fn stop, void* stop_arg);
int audiok_mfcc(const float* log_mel, size_t n_frames, uint32_t n_mels, uint32_t n_mfcc,
                float* out_mfcc, audiok_stop_fn stop, void* stop_arg);

#define AUDIOK_MAX_LPC_ORDER 128u

typedef struct {
    float* centroid;
    float* bandwidth;
    float* rolloff;
    float* flatness;
    float* flux;
    float* crest;
} audiok_spectral_desc_out_t;

typedef struct {
    double sample_rate;
    uint32_t frame_len;
    uint32_t hop;
    double f_min;
    double f_max;
    double threshold;
    int center;
} audiok_yin_opts_t;

/* Per-frame spectral descriptors [n_frames, n_fft/2+1]; out must not alias mag; sr in (0, FLT_MAX]. */
int audiok_spectral_desc(const float* mag, size_t n_frames, uint32_t n_fft, double sample_rate,
                         double rolloff_frac, const audiok_spectral_desc_out_t* out,
                         audiok_stop_fn stop, void* stop_arg);
/* Per-frame zero-crossing rate in [0, 1] over signal[len]; center=1 zero-pads frame_len/2 on each side. */
int audiok_zcr(const float* x, size_t len, uint32_t frame_len, uint32_t hop, int center,
               float* out, size_t* out_frames, audiok_stop_fn stop, void* stop_arg);
/* YIN fundamental frequency estimator (de Cheveigne & Kawahara 2002); unvoiced/silent frames emit f0=0. */
int audiok_yin_pitch(const float* x, size_t len, const audiok_yin_opts_t* opts,
                     float* out_f0, float* out_aper, size_t* out_frames,
                     audiok_stop_fn stop, void* stop_arg);
/* Levinson-Durbin LPC order 1..128 (len > order); a[0]=1, *out_err is residual energy (prev on early stop). */
int audiok_lpc(const float* x, size_t len, uint32_t order,
               float* out_a, float* out_k, double* out_err,
               audiok_stop_fn stop, void* stop_arg);

#ifdef __cplusplus
}
#endif

#endif
