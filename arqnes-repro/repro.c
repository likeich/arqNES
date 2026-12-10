/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 the authors of this repro bundle
 *
 * A minimal libretro frontend (dlopen + libretro.h, no audio or video output) that checks what a
 * save state brings back of the arqNES sound.
 *
 *   repro cold      <core.so> <rom> <N> [-o key=value]...   save at frame N, load in a fresh process, run 300 frames, compare with the uninterrupted run
 *   repro roundtrip <core.so> <rom> <N> [-o key=value]...   serialize(unserialize(s)) == s in a fresh process; the state size
 *   repro warm      <core.so> <rom> <N> [-o key=value]...   save at N, run 300, load in the same process, run 300 again: must match
 *   repro rewind    <core.so> <rom> <N> [-o key=value]...   from N, 600 frames of save, run, load, run again, keep the second: must equal the plain run
 *   repro bytes     <core.so> <rom> <N> -o a=b ... --vs -o c=d ...   the same game with two sets of options: are the states byte for byte equal?
 * REPRO_CORE_B=<other.so> makes the second process load the state with another build (a state from an old core).
 *   repro dump      <core.so> <rom> <N> <out.state>         write the state at frame N
 *
 * Input is a fixed pad pattern per frame number, so every run feeds the same buttons. Each run is a
 * fresh process (fork, then dlopen), so nothing but the state file is shared.
 * Prints plain numbers; the line starting "RESULT" is the one to read. -o overrides a core option
 * (every other option stays at the core's own default).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "libretro.h"

#define AFTER 300
#define REWIND_FRAMES 600
#define MAX_OVR 32

static void *lib;
static void (*p_set_environment)(retro_environment_t);
static void (*p_set_video_refresh)(retro_video_refresh_t);
static void (*p_set_audio_sample)(retro_audio_sample_t);
static void (*p_set_audio_sample_batch)(retro_audio_sample_batch_t);
static void (*p_set_input_poll)(retro_input_poll_t);
static void (*p_set_input_state)(retro_input_state_t);
static void (*p_init)(void);
static void (*p_run)(void);
static void (*p_get_system_info)(struct retro_system_info *);
static bool (*p_load_game)(const struct retro_game_info *);
static size_t (*p_serialize_size)(void);
static bool (*p_serialize)(void *, size_t);
static bool (*p_unserialize)(const void *, size_t);
static void *(*p_get_memory_data)(unsigned);
static size_t (*p_get_memory_size)(unsigned);

struct kv { char key[96]; char val[96]; };
static struct kv ovr[MAX_OVR];
static int novr;
static char tmpdir[256];
static const char *rom_path;
static unsigned pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;

static uint32_t frame_no;           /* the frame the next retro_run is */
static uint64_t vhash;

/* what the frames run since the recorder was cleared produced */
struct rec {
   int16_t *aud; size_t nsamp, cap;     /* interleaved L,R; nsamp counts pairs */
   uint32_t *cnt;                       /* samples (pairs) per frame */
   uint64_t *vh, *rh;                   /* picture and RAM hash per frame */
   int nframes;
};
static struct rec cur;

static void die(const char *m) { fprintf(stderr, "repro: %s\n", m); exit(2); }

static const char *find_opt(const char *key)
{
   for (int i = 0; i < novr; i++) if (!strcmp(ovr[i].key, key)) return ovr[i].val;
   return NULL;
}
static bool env(unsigned cmd, void *data)
{
   static bool updated;
   switch (cmd) {
   case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: pixfmt = *(unsigned *)data; return true;
   case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
   case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char **)data = tmpdir; return true;
   case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: *(unsigned *)data = 0; return true;
   case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *(bool *)data = !updated; updated = true; return true;
   case RETRO_ENVIRONMENT_GET_VARIABLE: {
      struct retro_variable *v = data;
      v->value = find_opt(v->key);       /* NULL: the core's own default */
      return v->value != NULL;
   }
   default: return false;
   }
}
static uint64_t fnv(const void *d, size_t n, uint64_t x)
{
   const unsigned char *p = d;
   for (size_t i = 0; i < n; i++) x = (x ^ p[i]) * 1099511628211ULL;
   return x;
}
static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   uint64_t x = 1469598103934665603ULL;
   size_t bpp = pixfmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
   if (!data) return;
   for (unsigned y = 0; y < h; y++) x = fnv((const unsigned char *)data + y * pitch, w * bpp, x);
   vhash = x;
}
static void put_audio(const int16_t *d, size_t frames)
{
   if ((cur.nsamp + frames) * 2 > cur.cap) {
      cur.cap = (cur.cap + frames * 2) * 2;
      cur.aud = realloc(cur.aud, cur.cap * sizeof(int16_t));
      if (!cur.aud) die("out of memory");
   }
   memcpy(cur.aud + cur.nsamp * 2, d, frames * 2 * sizeof(int16_t));
   cur.nsamp += frames;
}
static void audio1(int16_t l, int16_t r) { int16_t s[2] = { l, r }; put_audio(s, 1); }
static size_t audiob(const int16_t *d, size_t n) { put_audio(d, n); return n; }
static void poll(void) {}
/* the same buttons for the same frame number in every run: the pad changes every 8 frames */
static uint32_t pad_for(uint32_t f)
{
   /* REPRO_NOPAD=1: no buttons at all (an NSF's Left/Right/Start change the song and restart it, in both runs) */
   static int nopad = -1;
   if (nopad < 0) nopad = getenv("REPRO_NOPAD") != NULL;
   if (nopad) return 0;
   uint32_t x = (f / 8) * 2654435761u; x ^= x >> 15; x *= 2246822519u; x ^= x >> 13;
   return x & ((1u << 0) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8));
}
static int16_t input(unsigned port, unsigned dev, unsigned idx, unsigned id)
{
   (void)idx;
   if (port != 0 || dev != RETRO_DEVICE_JOYPAD) return 0;
   uint32_t b = pad_for(frame_no);
   if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return (int16_t)b;
   return id < 16 ? (b >> id) & 1 : 0;
}

#define SYM(p, n) do { *(void **)&(p) = dlsym(lib, n); if (!(p)) die("missing symbol " n); } while (0)

static void core_start(const char *so)
{
   struct retro_system_info si;
   struct retro_game_info gi;
   void *data = NULL;
   lib = dlopen(so, RTLD_NOW | RTLD_LOCAL);
   if (!lib) { fprintf(stderr, "repro: %s\n", dlerror()); exit(2); }
   SYM(p_set_environment, "retro_set_environment"); SYM(p_set_video_refresh, "retro_set_video_refresh");
   SYM(p_set_audio_sample, "retro_set_audio_sample"); SYM(p_set_audio_sample_batch, "retro_set_audio_sample_batch");
   SYM(p_set_input_poll, "retro_set_input_poll"); SYM(p_set_input_state, "retro_set_input_state");
   SYM(p_init, "retro_init"); SYM(p_run, "retro_run");
   SYM(p_get_system_info, "retro_get_system_info");
   SYM(p_load_game, "retro_load_game"); SYM(p_serialize_size, "retro_serialize_size");
   SYM(p_serialize, "retro_serialize"); SYM(p_unserialize, "retro_unserialize");
   SYM(p_get_memory_data, "retro_get_memory_data"); SYM(p_get_memory_size, "retro_get_memory_size");
   p_set_environment(env);
   p_init();
   p_set_video_refresh(video); p_set_audio_sample(audio1); p_set_audio_sample_batch(audiob);
   p_set_input_poll(poll); p_set_input_state(input);
   p_get_system_info(&si);
   memset(&gi, 0, sizeof gi);
   gi.path = rom_path;
   if (!si.need_fullpath) {
      FILE *f = fopen(rom_path, "rb");
      if (!f) die("cannot open the rom");
      fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
      data = malloc((size_t)n);
      if (fread(data, 1, (size_t)n, f) != (size_t)n) die("short read");
      fclose(f);
      gi.data = data; gi.size = (size_t)n;
   }
   if (!p_load_game(&gi)) die("retro_load_game failed");
   frame_no = 0;
}

static uint64_t ram_hash(void)
{
   void *m = p_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   size_t n = p_get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
   return m ? fnv(m, n, 1469598103934665603ULL) : 0;
}
static void clear_rec(void)
{
   free(cur.aud); free(cur.cnt); free(cur.vh); free(cur.rh);
   memset(&cur, 0, sizeof cur);
}
/* run n frames, recording the sound, the picture and the RAM of each */
static void run_rec(int n)
{
   cur.cnt = realloc(cur.cnt, (size_t)(cur.nframes + n) * sizeof(uint32_t));
   cur.vh = realloc(cur.vh, (size_t)(cur.nframes + n) * sizeof(uint64_t));
   cur.rh = realloc(cur.rh, (size_t)(cur.nframes + n) * sizeof(uint64_t));
   for (int i = 0; i < n; i++) {
      size_t before = cur.nsamp;
      p_run(); frame_no++;
      cur.cnt[cur.nframes] = (uint32_t)(cur.nsamp - before);
      cur.vh[cur.nframes] = vhash;
      cur.rh[cur.nframes] = ram_hash();
      cur.nframes++;
   }
}
static void run_plain(int n) { for (int i = 0; i < n; i++) { p_run(); frame_no++; } }
static unsigned char *save_state(size_t *n)
{
   *n = p_serialize_size();
   unsigned char *b = calloc(1, *n);
   if (!b || !p_serialize(b, *n)) die("retro_serialize failed");
   return b;
}

static void write_file(const char *name, const void *d, size_t n)
{
   char p[512]; snprintf(p, sizeof p, "%s/%s", tmpdir, name);
   FILE *f = fopen(p, "wb");
   if (!f || (n && fwrite(d, 1, n, f) != n)) die("write failed");
   fclose(f);
}
static unsigned char *read_file(const char *name, size_t *n)
{
   char p[512]; snprintf(p, sizeof p, "%s/%s", tmpdir, name);
   FILE *f = fopen(p, "rb");
   if (!f) die("read failed");
   fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
   unsigned char *b = malloc(*n + 1);
   if (fread(b, 1, *n, f) != *n) die("short read");
   fclose(f);
   return b;
}
static void dump_rec(const char *name)
{
   char p[512]; snprintf(p, sizeof p, "%s/%s", tmpdir, name);
   FILE *f = fopen(p, "wb");
   if (!f) die("write failed");
   fwrite(&cur.nsamp, sizeof cur.nsamp, 1, f); fwrite(&cur.nframes, sizeof cur.nframes, 1, f);
   fwrite(cur.aud, sizeof(int16_t) * 2, cur.nsamp, f);
   fwrite(cur.cnt, sizeof(uint32_t), (size_t)cur.nframes, f);
   fwrite(cur.vh, sizeof(uint64_t), (size_t)cur.nframes, f); fwrite(cur.rh, sizeof(uint64_t), (size_t)cur.nframes, f);
   fclose(f);
}
static struct rec load_rec(const char *name)
{
   struct rec r; memset(&r, 0, sizeof r);
   char p[512]; snprintf(p, sizeof p, "%s/%s", tmpdir, name);
   FILE *f = fopen(p, "rb");
   if (!f) die("read failed");
   if (fread(&r.nsamp, sizeof r.nsamp, 1, f) != 1 || fread(&r.nframes, sizeof r.nframes, 1, f) != 1) die("short read");
   r.aud = malloc(r.nsamp * 2 * sizeof(int16_t) + 4); r.cnt = malloc((size_t)r.nframes * 4 + 4);
   r.vh = malloc((size_t)r.nframes * 8 + 8); r.rh = malloc((size_t)r.nframes * 8 + 8);
   if (fread(r.aud, sizeof(int16_t) * 2, r.nsamp, f) != r.nsamp || fread(r.cnt, 4, (size_t)r.nframes, f) != (size_t)r.nframes ||
       fread(r.vh, 8, (size_t)r.nframes, f) != (size_t)r.nframes || fread(r.rh, 8, (size_t)r.nframes, f) != (size_t)r.nframes) die("short read");
   fclose(f);
   return r;
}

typedef void (*childfn)(const char *so, int n);
static void in_fresh_process(childfn fn, const char *so, int n)
{
   fflush(stdout);
   pid_t pid = fork();
   int st;
   if (pid < 0) die("fork failed");
   if (pid == 0) { fn(so, n); fflush(stdout); _exit(0); }
   if (waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) die("a child process failed");
}

/* the loudest sample of frames [from, to) */
static int peak_of(const struct rec *r, int from, int to)
{
   size_t s0 = 0; int peak = 0;
   for (int f = 0; f < to; f++) {
      if (f >= from)
         for (uint32_t i = 0; i < r->cnt[f] * 2; i++) { int v = abs(r->aud[s0 * 2 + i]); if (v > peak) peak = v; }
      s0 += r->cnt[f];
   }
   return peak;
}
struct cmp { long first, last_frame, ndiff; int maxd, maxd3, cdiff, vdiff, rdiff; int exact; };
static struct cmp compare(const struct rec *a, const struct rec *b)
{
   struct cmp c = { -1, -1, 0, 0, 0, 0, 0, 0, 0 };
   size_t from3 = 0; for (int f = 0; f < 3 && f < a->nframes; f++) from3 += a->cnt[f];
   size_t n = a->nsamp < b->nsamp ? a->nsamp : b->nsamp;
   long last = -1;
   for (size_t i = 0; i < n * 2; i++) {
      int d = abs(a->aud[i] - b->aud[i]);
      if (d) { if (c.first < 0) c.first = (long)i; last = (long)i; c.ndiff++; if (d > c.maxd) c.maxd = d; if (i >= from3 * 2 && d > c.maxd3) c.maxd3 = d; }
   }
   int nf = a->nframes < b->nframes ? a->nframes : b->nframes;
   for (int f = 0; f < nf; f++) {
      c.cdiff += a->cnt[f] != b->cnt[f];
      c.vdiff += a->vh[f] != b->vh[f];
      c.rdiff += a->rh[f] != b->rh[f];
   }
   if (last >= 0) {
      size_t acc = 0;
      for (int f = 0; f < nf; f++) { if ((size_t)last < (acc + a->cnt[f]) * 2) { c.last_frame = f; break; } acc += a->cnt[f]; }
   }
   c.exact = (c.ndiff == 0 && a->nsamp == b->nsamp && c.cdiff == 0 && c.vdiff == 0 && c.rdiff == 0);
   return c;
}
static void same_or_first(const unsigned char *a, size_t an, const unsigned char *b, size_t bn, long *first, size_t *ndiff)
{
   *first = (an != bn) ? -2 : -1; *ndiff = 0;
   if (an == bn) for (size_t i = 0; i < an; i++) if (a[i] != b[i]) { if (*first < 0) *first = (long)i; (*ndiff)++; }
}

/* ---- cold: a state loaded in a fresh process ---- */
static void child_uninterrupted(const char *so, int n)
{
   core_start(so);
   run_plain(n / 2);
   size_t psz; unsigned char *ps = save_state(&psz);
   write_file("pre.state", ps, psz);           /* another moment of the same run, for REPRO_PRE_LOAD */
   run_plain(n - n / 2);
   size_t sz; unsigned char *s = save_state(&sz);
   write_file("a.state", s, sz);
   clear_rec(); run_rec(AFTER); dump_rec("a.rec");
   size_t sz2; unsigned char *s2 = save_state(&sz2);
   write_file("a.end", s2, sz2);
}
static void child_restored(const char *so, int n)
{
   core_start(so);
   /* REPRO_PRE_RUN=M: the new process plays M frames (its own sound) before the load;
      REPRO_PRE_LOAD=1: it loads another state of the run first, then this one, no frame between */
   const char *pre_run = getenv("REPRO_PRE_RUN");
   if (pre_run && atoi(pre_run) > 0) run_plain(atoi(pre_run));
   if (getenv("REPRO_PRE_LOAD")) {
      size_t psz; unsigned char *ps = read_file("pre.state", &psz);
      if (!p_unserialize(ps, psz)) die("retro_unserialize refused the first state");
   }
   size_t sz; unsigned char *s = read_file("a.state", &sz);
   if (!p_unserialize(s, sz)) die("retro_unserialize refused the state");
   frame_no = (uint32_t)n;
   size_t bsz; unsigned char *back = save_state(&bsz);
   write_file("b.back", back, bsz);
   clear_rec(); run_rec(AFTER); dump_rec("b.rec");
   size_t esz; unsigned char *e = save_state(&esz);
   write_file("b.end", e, esz);
}
static int do_cold(const char *so, int n, int quiet)
{
   const char *so2 = getenv("REPRO_CORE_B");   /* the core that loads the state, if not the one that saved it */
   in_fresh_process(child_uninterrupted, so, n);
   in_fresh_process(child_restored, so2 ? so2 : so, n);
   struct rec a = load_rec("a.rec"), b = load_rec("b.rec");
   size_t sz, bsz, aes, bes;
   unsigned char *s = read_file("a.state", &sz), *back = read_file("b.back", &bsz);
   unsigned char *ae = read_file("a.end", &aes), *be = read_file("b.end", &bes);
   long rt, en; size_t rtn, enn;
   same_or_first(s, sz, back, bsz, &rt, &rtn);
   same_or_first(ae, aes, be, bes, &en, &enn);
   int pa1 = peak_of(&a, 0, 1), pb1 = peak_of(&b, 0, 1), pa = peak_of(&a, 0, AFTER), pb = peak_of(&b, 0, AFTER);
   struct cmp c = compare(&a, &b);
   if (getenv("REPRO_PRINT")) {   /* the first samples (left) of the uninterrupted and the restored run, and where the restored one is loudest */
      int k = atoi(getenv("REPRO_PRINT")); size_t imax = 0; int pk = 0;
      for (size_t i = 0; i < b.nsamp && i < 800; i++) { int v = abs(b.aud[2*i]); if (v > pk) { pk = v; imax = i; } }
      printf("restored peak %d at sample %zu of the first frame\n", pk, imax);
      for (int i = 0; i < k; i++) printf("  [%d] uninterrupted %d restored %d\n", i, a.aud[2*i], b.aud[2*i]);
   }
   if (!quiet) {
      printf("first-frame peak: uninterrupted %d, restored %d; %d-frame peak %d vs %d\n", pa1, pb1, AFTER, pa, pb);
      printf("samples %zu vs %zu; differing %ld (first index %ld, last in frame %ld, max abs diff %d); frames with another sample count %d\n",
             a.nsamp, b.nsamp, c.ndiff, c.first, c.last_frame, c.maxd, c.cdiff);
      printf("picture differs on %d frames, RAM on %d frames\n", c.vdiff, c.rdiff);
      printf("state size %zu; saved back straight after the load: %s (%zu bytes differ, first at %ld)\n", sz, rt == -1 ? "identical" : "DIFFERENT", rtn, rt);
      printf("states after the %d frames: %s (%zu bytes differ)\n", AFTER, en == -1 ? "identical" : "DIFFERENT", enn);
   }
   printf("RESULT cold N=%d samplesA=%zu samplesB=%zu countdiff_frames=%d ndiff=%ld firstdiff=%ld lastdiff_frame=%ld maxdiff=%d maxdiff_after3=%d peak1A=%d peak1B=%d peakA=%d peakB=%d video_diff=%d ram_diff=%d roundtrip=%s size=%zu exact_audio=%s\n",
          n, a.nsamp, b.nsamp, c.cdiff, c.ndiff, c.first, c.last_frame, c.maxd, c.maxd3, pa1, pb1, pa, pb, c.vdiff, c.rdiff,
          rt == -1 ? "equal" : "differs", sz, c.ndiff == 0 && a.nsamp == b.nsamp ? "yes" : "no");
   return 0;
}

/* ---- roundtrip: serialize(unserialize(s)) == s ---- */
static int do_roundtrip(const char *so, int n)
{
   in_fresh_process(child_uninterrupted, so, n);
   in_fresh_process(child_restored, getenv("REPRO_CORE_B") ? getenv("REPRO_CORE_B") : so, n);
   size_t sz, bsz; unsigned char *s = read_file("a.state", &sz), *back = read_file("b.back", &bsz);
   long d; size_t nd;
   same_or_first(s, sz, back, bsz, &d, &nd);
   printf("RESULT roundtrip N=%d size=%zu bytes_differing=%zu first=%ld %s\n", n, sz, nd, d, d == -1 ? "equal" : "DIFFERENT");
   return 0;
}

/* ---- warm: the same process loads its own state ---- */
static void child_warm(const char *so, int n)
{
   core_start(so);
   run_plain(n);
   size_t sz; unsigned char *s = save_state(&sz);
   clear_rec(); run_rec(AFTER); dump_rec("w1.rec");
   size_t e1s; unsigned char *e1 = save_state(&e1s);
   /* REPRO_WARM_SAVES=K: K more saves before the load, so the core no longer remembers the first one's
      sound (it keeps the last 32), as a rewind further back than that */
   const char *more = getenv("REPRO_WARM_SAVES");
   for (int i = 0; more && i < atoi(more); i++) { size_t xs; free(save_state(&xs)); }
   if (!p_unserialize(s, sz)) die("retro_unserialize refused the state");
   frame_no = (uint32_t)n;
   clear_rec(); run_rec(AFTER); dump_rec("w2.rec");
   size_t e2s; unsigned char *e2 = save_state(&e2s);
   write_file("w.endeq", (e1s == e2s && !memcmp(e1, e2, e1s)) ? "1" : "0", 1);
}
static int do_warm(const char *so, int n)
{
   in_fresh_process(child_warm, so, n);
   struct rec a = load_rec("w1.rec"), b = load_rec("w2.rec");
   size_t l; unsigned char *e = read_file("w.endeq", &l);
   struct cmp c = compare(&a, &b);
   printf("RESULT warm N=%d samples=%zu ndiff=%ld countdiff_frames=%d maxdiff=%d peak1=%d/%d peak=%d/%d states_equal_after=%c exact_audio=%s\n", n, a.nsamp, c.ndiff, c.cdiff,
          c.maxd, peak_of(&a, 0, 1), peak_of(&b, 0, 1), peak_of(&a, 0, AFTER), peak_of(&b, 0, AFTER), e[0] == '1' ? 'y' : 'n', c.exact ? "yes" : "no");
   return 0;
}

/* ---- rewind: save, run, load, run again, every frame ---- */
static void child_plain600(const char *so, int n)
{
   core_start(so); run_plain(n);
   clear_rec(); run_rec(REWIND_FRAMES); dump_rec("p.rec");
}
static void child_rewind(const char *so, int n)
{
   core_start(so); run_plain(n);
   clear_rec();
   for (int i = 0; i < REWIND_FRAMES; i++) {
      size_t sz; unsigned char *s = save_state(&sz);
      size_t keep = cur.nsamp;
      p_run(); frame_no++;                       /* the frame that gets rewound over: its sound is dropped */
      cur.nsamp = keep;
      if (!p_unserialize(s, sz)) die("retro_unserialize refused the state");
      frame_no--;
      free(s);
      run_rec(1);                                /* the one kept */
   }
   dump_rec("r.rec");
}
static int do_rewind(const char *so, int n)
{
   in_fresh_process(child_plain600, so, n);
   in_fresh_process(child_rewind, so, n);
   struct rec a = load_rec("p.rec"), b = load_rec("r.rec");
   struct cmp c = compare(&a, &b);
   printf("RESULT rewind N=%d frames=%d samples=%zu ndiff=%ld firstdiff=%ld maxdiff=%d countdiff_frames=%d video_diff=%d ram_diff=%d exact_audio=%s\n", n, REWIND_FRAMES, a.nsamp,
          c.ndiff, c.first, c.maxd, c.cdiff, c.vdiff, c.rdiff, c.exact ? "yes" : "no");
   return 0;
}

/* ---- bytes: two option sets, one state each ---- */
static void child_state_file(const char *so, int n)
{
   core_start(so); run_plain(n);
   size_t sz; unsigned char *s = save_state(&sz);
   write_file("dump.state", s, sz);
}
static int do_bytes(const char *so, int n, int split)
{
   struct kv all[MAX_OVR]; int total = novr;
   memcpy(all, ovr, sizeof ovr);
   novr = split; /* the first set is ovr[0..split) */
   in_fresh_process(child_state_file, so, n);
   size_t a, b; unsigned char *x = read_file("dump.state", &a);
   novr = 0;
   for (int i = split; i < total; i++) ovr[novr++] = all[i];
   in_fresh_process(child_state_file, so, n);
   unsigned char *y = read_file("dump.state", &b);
   long first; size_t nd;
   same_or_first(x, a, y, b, &first, &nd);
   printf("RESULT bytes N=%d size=%zu/%zu bytes_differing=%zu first=%ld %s\n", n, a, b, nd, first, first == -1 ? "equal" : "DIFFERENT");
   return 0;
}

int main(int argc, char **argv)
{
   if (argc < 5) { fprintf(stderr, "usage: see the top of repro.c\n"); return 2; }
   const char *cmd = argv[1], *so = argv[2];
   rom_path = argv[3];
   int n = atoi(argv[4]);
   int split = -1;
   for (int i = 5; i < argc; i++) {
      if (!strcmp(argv[i], "--vs")) { split = novr; continue; }
      if (!strcmp(argv[i], "-o") && i + 1 < argc) {
         char *eq = strchr(argv[++i], '=');
         if (!eq || novr >= MAX_OVR) die("bad -o");
         snprintf(ovr[novr].key, sizeof ovr[novr].key, "%.*s", (int)(eq - argv[i]), argv[i]);
         snprintf(ovr[novr].val, sizeof ovr[novr].val, "%s", eq + 1);
         novr++;
      }
   }
   snprintf(tmpdir, sizeof tmpdir, "/tmp/arqnes-repro.XXXXXX");
   if (!mkdtemp(tmpdir)) die("mkdtemp");
   int rc = 0;
   if (!strcmp(cmd, "cold")) rc = do_cold(so, n, 0);
   else if (!strcmp(cmd, "coldq")) rc = do_cold(so, n, 1);
   else if (!strcmp(cmd, "roundtrip")) rc = do_roundtrip(so, n);
   else if (!strcmp(cmd, "warm")) rc = do_warm(so, n);
   else if (!strcmp(cmd, "rewind")) rc = do_rewind(so, n);
   else if (!strcmp(cmd, "bytes")) rc = do_bytes(so, n, split < 0 ? 0 : split);
   else if (!strcmp(cmd, "dump") && argc > 5) {
      in_fresh_process(child_state_file, so, n);
      size_t l; unsigned char *d = read_file("dump.state", &l);
      FILE *f = fopen(argv[5], "wb");
      if (!f || fwrite(d, 1, l, f) != l) die("write");
      fclose(f);
   } else die("unknown command");
   /* the scratch directory only holds the files made above */
   char cl[1024];
   snprintf(cl, sizeof cl, "find '%s' -mindepth 1 -delete && rmdir '%s'", tmpdir, tmpdir);
   if (!strncmp(tmpdir, "/tmp/arqnes-repro.", 18) && system(cl)) fprintf(stderr, "repro: could not clean %s\n", tmpdir);
   return rc;
}
