// Offline test of transport_grid.h driving the REAL maze_seq_core.c (built with -DMAZE_VST -DMAZE_LFO): notes must come out only
// on the song-position grid (pulse m with m % RATE_PULSES == 0, m = ppq*24), across loop wraps that are not block aligned, a start in
// the middle of a 32nd, a forward locate and a dropped pulse, and no note may be left hanging.
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <vector>
#include "maze_seq_host.h"
#include "transport_grid.h"

static long g_m = -1;                       // song-position index of the pulse being delivered
static std::vector<long> g_on;              // g_m at each note-on
static int g_off = 0, g_ons = 0;
static int midi_out(const uint8_t *msg, int len) {
    (void)len;
    uint8_t t = msg[1] & 0xF0;   // USB-MIDI packet: [cable|CIN, status, d1, d2]
    if (t == 0x90 && msg[3] > 0) { g_on.push_back(g_m); g_ons++; }
    else if (t == 0x80 || t == 0x90) g_off++;
    return len;
}

struct Clock {
    plugin_api_v2_t *api; void *inst; int drop = 0; int rate_pulses = 6;
    void start() { uint8_t b = 0xFA; api->on_midi(inst, &b, 1, 2); }
    void stop() { uint8_t b = 0xFC; api->on_midi(inst, &b, 1, 2); }
    void songpos(long m) { char b[24]; std::snprintf(b, sizeof b, "%ld", m); api->set_param(inst, "song_pulse", b); }
    void pulse(long m) { g_m = m; if (drop > 0) { drop--; return; } uint8_t b = 0xF8; api->on_midi(inst, &b, 1, 2); }
};

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)
static double sr = 44100.0, tempo = 128.0;
static double ppb() { return tempo / 60.0 * 128.0 / sr; }
static double loop4(long k) { return std::fmod(k * ppb(), 4.0); }
static double from33(long k) { return 3.3 + k * ppb(); }
static double locate(long k) { double p = k * ppb(); return p < 2.0 ? p : 40.0 + (p - 2.0); }
static double lin(long k) { return k * ppb(); }
// as measured on a Force (MPC OS 3.9.1): block positions wobble by up to -0.0009/+0.0002 beat, on the wrapped position
static double jit(long k) { unsigned h = (unsigned)k * 2654435761u; return ((h >> 8) % 1101) / 1e6 - 0.0009; }
static double loop4j(long k) { return std::fmod(k * ppb(), 4.0) + (k ? jit(k) : 0.0); }

// Pulses alone: each one goes out with the block it belongs to, [p, p + blk) (ahead of time, never a block late; L earlier for
// the loop start's), and over 50 loops every 3-pulse sync point comes exactly once and in order.
static void pulse_grid(double (*pos)(long), bool report, double tol, const char *name) {
    TransportGrid g; struct E { std::vector<long> v; void start() {} void stop() {} void songpos(long) {} void pulse(long m) { v.push_back(m); } } e;
    double blk = ppb(); long blocks = (long)(4.0 * 50 / blk); int late = 0;
    for (long k = 0; k < blocks; k++) {
        double p = pos(k); size_t n0 = e.v.size();
        g.block(e, true, p, tempo, sr, 128, 0.0, report ? 4.0 : 0.0);
        for (size_t i = n0; i < e.v.size(); i++) {
            double q = e.v[i] / 24.0, lo = p - std::max(tol, 0.0021), hi = p + blk + tol;
            if (report && !((q >= lo && q < hi) || (q + 4.0 >= lo && q + 4.0 < hi))) late++;
        }
    }
    long beats = 0, order = 0;
    for (size_t i = 0; i < e.v.size(); i++) if (e.v[i] % 24 == 0) beats++;
    for (size_t i = 1; i < e.v.size(); i++) { long a = e.v[i - 1] % 96, b = e.v[i] % 96; if (b != (a + 1) % 96 && !(report == false && b > a)) order++; }
    printf("%s: %ld beat pulses (expect 200, within 1), %d out of their block, %ld order breaks\n", name, beats, late, order);
    CHECK(std::labs(beats - 200) <= 1, "%s: %ld beat pulses", name, beats);
    CHECK(late == 0, "%s: %d pulses out of their block", name, late);
    CHECK(!report || order == 0, "%s: %ld order breaks", name, order);
}

static void run(plugin_api_v2_t *api, void *inst, double (*pos)(long), long blocks, int rate_idx, long drop_at = -1, double L = 0.0) {
    TransportGrid g; Clock c{api, inst};
    char b[8]; std::snprintf(b, sizeof b, "%d", rate_idx); api->set_param(inst, "note_rate", b);
    g_on.clear(); g_off = g_ons = 0; g_m = -1;
    for (long k = 0; k < blocks; k++) { if (k == drop_at) c.drop = 2; g.block(c, true, pos(k), tempo, sr, 128, 0.0, L); }
    g.block(c, false, 0, tempo, sr, 128);   // stop -> all notes off
}

int main() {
    static const int RATE[] = {3, 6, 12, 24, 48, 96};
    host_api_v1_t host = { midi_out };
    plugin_api_v2_t *api = move_plugin_init_v2(&host);
    for (int ri = 0; ri < 6; ri++) {
        void *inst = api->create_instance(".", "{}");
        long blocks = (long)(16.0 * 8 / ppb());                 // 8 loops of 16 beats (every rate has a step in it)
        // trig_mix/length defaults give notes; use a 4-beat loop for rates up to a beat, 16 for slower
        double (*pos)(long) = loop4;
        if (ri >= 4) { pos = lin; }
        run(api, inst, pos, blocks, ri, -1, pos == loop4 ? 4.0 : 0.0);   // the loop reported, as MPC does
        int bad = 0; for (long m : g_on) if (m % RATE[ri] != 0) bad++;
        printf("rate %d pulses: %d note-ons, %d off the grid, %d note-offs\n", RATE[ri], g_ons, bad, g_off);
        CHECK(g_ons > 4, "rate %d produced %d notes", RATE[ri], g_ons);
        CHECK(bad == 0, "rate %d: %d note-ons off the song grid", RATE[ri], bad);
        CHECK(g_off >= g_ons, "rate %d: %d note-ons but only %d note-offs (hanging note)", RATE[ri], g_ons, g_off);
        api->destroy_instance(inst);
    }
    { void *inst = api->create_instance(".", "{}");   // start in the middle of a 16th: first note on the next 16th boundary
      run(api, inst, from33, (long)(4.0 / ppb()), 1);
      long first = g_on.empty() ? -1 : g_on[0];
      printf("start at ppq 3.3: first note-on at pulse %ld (>= %ld, on the 6-grid)\n", first, 84L);
      CHECK(first >= 84 && first % 6 == 0, "first note at pulse %ld", first);
      api->destroy_instance(inst); }
    { void *inst = api->create_instance(".", "{}");   // forward locate to 40.0: no flood, back on the grid
      run(api, inst, locate, (long)(4.0 / ppb()), 1);
      int bad = 0; for (long m : g_on) if (m % 6 != 0) bad++;
      printf("locate 2.0 -> 40.0: %d note-ons, %d off grid\n", g_ons, bad);
      CHECK(bad == 0, "locate left %d notes off the grid", bad);
      api->destroy_instance(inst); }
    { void *inst = api->create_instance(".", "{}");   // a dropped pulse is healed at the next bar: still on the grid afterwards
      long blocks = (long)(24.0 / ppb());
      run(api, inst, lin, blocks, 1, (long)(5.3 / ppb()));
      long last_bar_start = (long)(8.0 * 24);          // everything from ppq 8 on (>1 bar after the drop at 5.3) must be on the grid
      int bad = 0; for (long m : g_on) if (m >= last_bar_start && m % 6 != 0) bad++;
      printf("dropped pulse: %d note-ons after the next bar are off the grid\n", bad);
      CHECK(bad == 0, "not healed: %d", bad);
      api->destroy_instance(inst); }
    pulse_grid(loop4, true, 1e-6, "reported loop");
    pulse_grid(loop4j, true, 0.001, "reported loop, jittered ppq");
    pulse_grid(loop4, false, 1e-6, "unreported loop");
    // MPC Live III (OS 3.11) reports a 4-bar loop's end a hair past the bar line (16.000020 at 138 BPM / 44.1 kHz, issue #26): the pulse
    // ON the loop end (384) and the loop start's pulse (0) are the same step, so they must not both be sent. Host wraps on a block boundary.
    for (double bpm : {125.0, 130.0, 133.0, 138.0, 138.1, 142.0}) {
        TransportGrid g; struct E { long both = 0, last = -1; void start() {} void stop() {} void songpos(long) {} void pulse(long m) { if (last == 384 && m == 0) both++; last = m; } } e;
        double blk = 128 * bpm / (60.0 * sr), ph = 0;
        for (long k = 0; k < 40000; k++) { if (ph >= 16.00002) ph -= 16.0; g.block(e, true, ph, bpm, sr, 128, 0.0, 16.00002); ph += blk; }
        CHECK(e.both == 0, "%.1f BPM: loop end 16.00002 sent pulse 384 and then 0, %ld times (a step twice)", bpm, e.both);
    }
    printf("loop end reported a hair past the bar line: checked\n");
    int lurch_bad = 0; for (long T = 1000; T < 1060; T++) { TransportGrid g; struct E { std::vector<long> v; void start() {} void stop() {} void songpos(long) {} void pulse(long m) { v.push_back(m); } } e;
      double ph = 0; bool ok = true;   // tempo change: ppq steps back ~0.07 beat, crawls, lurches ahead; no pulse may repeat or go backwards
      for (long k = 0; k < 6000; k++) {
          if (k < T) ph = k * ppb();
          else if (k == T) ph = T * ppb() - 0.07;
          else if (k < T + 150) ph += ppb() * 0.2;
          else if (k == T + 150) ph += 0.4;
          else ph += ppb();
          g.block(e, true, ph, tempo, sr, 128);
      }
      for (size_t i = 1; i < e.v.size(); i++) if (e.v[i] <= e.v[i - 1]) ok = false;
      if (!ok) lurch_bad++; }
    printf("tempo lurch: %d of 60 phases repeated/reversed a pulse\n", lurch_bad);
    CHECK(lurch_bad == 0, "pulses repeated across the tempo change");
    printf("%s\n", fails ? "GRID FAILED" : "GRID OK");
    return fails ? 1 : 0;
}
