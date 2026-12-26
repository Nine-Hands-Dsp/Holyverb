// Controle du moteur Holyverb hors DAW : g++ -O2 -std=c++17 tests/test_dsp.cpp -o test_dsp && ./test_dsp
#ifndef HV_HEADER
 #define HV_HEADER "../Source/HolyverbDSP.h"
#endif
#include HV_HEADER
#include <cstdio>
#include <memory>
#include <functional>
#include <random>
#include <chrono>
#include <string>

using namespace holyverb;
static int failures = 0;
static void check (bool ok, const std::string& what) { printf ("  %s  %s\n", ok ? "ok   " : "ECHEC", what.c_str()); if (! ok) ++failures; }
static std::string str (const char* f, double a = 0, double b = 0, double c = 0) { char t[256]; snprintf (t, sizeof (t), f, a, b, c); return t; }

struct Stereo { std::vector<float> l, r; explicit Stereo (size_t n) : l (n), r (n) {} };
static std::unique_ptr<Engine> make (const Params& p, double fs) { auto e = std::make_unique<Engine>(); e->setParams (p); e->prepare (fs); return e; }
static void run (Engine& e, Stereo& s, int block) { const int n = (int) s.l.size(); for (int i = 0; i < n; i += block) e.process (&s.l[(size_t) i], &s.r[(size_t) i], std::min (block, n - i)); }

// duree de declin mesuree (-5 a -35 dB) entre 700 et 1400 Hz
static double t60Of (const std::vector<float>& x, double fs)
{
    Svf hp, lp; hp.set (700, (float) fs); lp.set (1400, (float) fs);
    std::vector<double> e (x.size()); double acc = 0;
    std::vector<float> y (x); for (auto& v : y) v = lp.lowpass (hp.highpass (v));
    for (size_t i = y.size(); i-- > 0;) { acc += (double) y[i] * y[i]; e[i] = acc; }
    size_t a = 0, b = 0; for (size_t i = 0; i < e.size(); ++i) { const double d = 10 * std::log10 (e[i] / acc + 1e-30); if (a == 0 && d < -5) a = i; if (d < -35) { b = i; break; } }
    return 2.0 * (double) (b - a) / fs;
}

// CHURCH ecrit simplement, echantillon par echantillon : c'est le son de reference du mode, le moteur doit donner le meme
struct NaveReference
{
    struct Line
    {
        std::vector<float> b; size_t w = 0;
        void size (int n) { b.assign ((size_t) n, 0.0f); }
        void push (float x) { b[w] = x; w = (w + 1) % b.size(); }
        float at (int d) const { return b[(w + b.size() - (size_t) d) % b.size()]; }
        float glide (double d) const
        {
            const int i = (int) d; const float f = (float) (d - i), xm = at (i - 1), x0 = at (i), x1 = at (i + 1), x2 = at (i + 2);
            return (((0.5f * (x2 - xm) + 1.5f * (x0 - x1)) * f + xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2) * f + 0.5f * (x1 - xm)) * f + x0;
        }
    };
    struct Filter
    {
        double b0, b1, b2, a1, a2, z1 = 0, z2 = 0;
        Filter (double fc, double fs, bool high)
        {
            const double w = 6.283185307179586 * fc / fs, c = std::cos (w), al = std::sin (w) / (2.0 * 0.70710678), a0 = 1.0 + al;
            b0 = (high ? 1.0 + c : 1.0 - c) * 0.5 / a0; b1 = (high ? -(1.0 + c) : 1.0 - c) / a0; b2 = b0; a1 = -2.0 * c / a0; a2 = (1.0 - al) / a0;
        }
        double tick (double x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
    };
    Line pre, dif[4], line[8]; int preLen, difLen[4]; double fs, len[8], ph[8], inc[8]; float gain[8], pole[8], z[8] {}, level;
    Filter hp[2], lp[2];
    NaveReference (float rate, const Params& p)
        : fs (rate), hp { { 70.0, rate, true }, { 70.0, rate, true } }, lp { { 1400.0 * std::pow (12.0, p.tone), rate, false }, { 1400.0 * std::pow (12.0, p.tone), rate, false } }
    {
        static const double l[8] = { 3862, 4426, 5078, 5702, 6326, 6982, 7606, 8254 }, m[8] = { 1.0, 1.13, 0.87, 1.27, 0.79, 1.41, 0.93, 1.07 }, d[4] = { 255.6, 192.6, 682.2, 498.6 };
        double t60 = 2.5 * std::pow (12.0 / 2.5, p.decay); t60 += p.expression * (20.0 - t60); const double hf = 0.18 + 0.42 * p.tone;
        preLen = (int) ((p.preLong ? 0.120 : 0.025) * fs + 0.001); pre.size (preLen + 4);
        for (int i = 0; i < 4; ++i) { difLen[i] = (int) std::lround (d[i] * fs / 48000.0); dif[i].size (difLen[i] + 4); }
        for (int i = 0; i < 8; ++i)
        {
            len[i] = l[i] * fs / 48000.0; line[i].size ((int) (len[i] + 0.0008 * fs) + 16); ph[i] = 0.8 * i; inc[i] = 6.283185307179586 * 0.3 * m[i] / fs;
            const double g0 = std::pow (10.0, -3.0 * len[i] / (fs * t60)), g1 = std::pow (10.0, -3.0 * len[i] / (fs * t60 * hf));
            pole[i] = (float) ((g0 - g1) / (g0 + g1)); gain[i] = (float) (g0 * (1.0 - (g0 - g1) / (g0 + g1)));
        }
        level = 1.46f * 2.0f * p.level * p.level;
    }
    void tick (float in, float& l, float& r)
    {
        float x = pre.at (preLen); pre.push (in);
        for (int i = 0; i < 4; ++i) { const float d = dif[i].at (difLen[i]), u = x + 0.75f * d; dif[i].push (u); x = d - 0.75f * u; }
        float v[8];
        for (int i = 0; i < 8; ++i) { ph[i] += inc[i]; z[i] = gain[i] * line[i].glide (len[i] + 0.00035 * fs * (1.0 + std::sin (ph[i]))) + pole[i] * z[i]; v[i] = z[i]; }
        const float a = 0.35f * (v[0] - v[1] + v[2] - v[3] + v[4] - v[5] + v[6] - v[7]), b = 0.35f * (v[0] + v[1] - v[2] - v[3] + v[4] + v[5] - v[6] - v[7]);
        for (int h = 1; h < 8; h <<= 1) for (int i = 0; i < 8; i += h << 1) for (int j = i; j < i + h; ++j) { const float p = v[j], q = v[j + h]; v[j] = p + q; v[j + h] = p - q; }
        static const float sign[8] = { 1, -1, 1, 1, -1, 1, -1, -1 };
        for (int i = 0; i < 8; ++i) line[i].push (0.35355339f * v[i] + 0.5f * sign[i] * x);
        l = limit (level * (float) lp[0].tick (hp[0].tick (a))); r = limit (level * (float) lp[1].tick (hp[1].tick (b)));
    }
    static float limit (float x) { const float a = std::fabs (x); return a <= 1.0f ? x : std::copysign (1.0f + std::tanh (a - 1.0f), x); }
};

int main (int argc, char**)
{
    const int seconds = argc > 1 ? 4 : 60;          // un argument quelconque : controle court
    std::mt19937 rng (7); std::normal_distribution<float> nd (0.0f, 1.0f); std::uniform_real_distribution<float> ud (0.0f, 1.0f);

    printf ("Duree de declin (DECAY 0,5), selon la frequence d'echantillonnage\n");
    for (int m = 0; m < 8; ++m)
    {
        const double want = std::sqrt (modeSpec (m).tMin * modeSpec (m).tMax); std::string line; bool ok = true;
        for (double fs : { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 })
        {
            Params p; p.mode = m; auto e = make (p, fs); Stereo s ((size_t) (fs * (want * 1.2 + 0.8))); s.l[0] = s.r[0] = 0.02f;
            run (*e, s, 512); s.l[0] = 0; const double t = t60Of (s.l, fs); line += str (" %.2f", t); if (std::fabs (t / want - 1) > 0.16) ok = false;
        }
        check (ok, std::string (modeName (m)) + str (" vise %.2f s :", want) + line);
    }

    printf ("Resultat independant de la taille de bloc, signal sec intact\n");
    for (int m = 0; m < 8; ++m)
    {
        Params p; p.mode = m; Stereo ref (24000); for (auto& v : ref.l) v = 0.1f * nd (rng); for (auto& v : ref.r) v = 0.1f * nd (rng);
        const Stereo in = ref; auto a = make (p, 48000); run (*a, ref, 512); bool same = true;
        for (int b : { 1, 17, 64, 480 }) { Stereo t = in; auto e = make (p, 48000); run (*e, t, b); if (t.l != ref.l || t.r != ref.r) same = false; }
        p.level = 0.0f; Stereo d = in; auto z = make (p, 48000); run (*z, d, 128);
        check (same && d.l == in.l && d.r == in.r, modeName (m));
    }

    printf ("Tenue aux extremes : tout a fond, signal fort pendant 60 s, puis silence\n");
    for (int m = 0; m < 8; ++m)
    {
        Params p; p.mode = m; p.decay = p.expression = p.tone = p.level = 1.0f; auto e = make (p, 48000);
        float pk = 0; bool fin = true; Stereo s (512); double ph = 0, last = 0;
        for (int i = 0; i < seconds * 94; ++i)
        {
            for (size_t k = 0; k < 512; ++k) { ph += 1; s.l[k] = s.r[k] = 0.7f * (float) std::sin (ph * 98.0 * 6.2831853 / 48000) + 0.25f * (float) std::sin (ph * 311.1 * 6.2831853 / 48000); }
            Stereo d = s; run (*e, s, 512); for (size_t k = 0; k < 512; ++k) { const float w = s.l[k] - d.l[k]; if (! std::isfinite (w)) fin = false; pk = std::max (pk, std::fabs (w)); }
        }
        for (int i = 0; i < 70 * 94; ++i) { std::fill (s.l.begin(), s.l.end(), 0.0f); std::fill (s.r.begin(), s.r.end(), 0.0f); run (*e, s, 512); last = 0; for (float v : s.l) last = std::max (last, (double) std::fabs (v)); }
        check (fin && pk <= 2.0f && last < 1e-5, std::string (modeName (m)) + str (" crete %.2f, reste apres 70 s de silence %.1e", pk, last));
    }

    printf ("Lieux reels : convolution exacte, a toutes les frequences\n");
    for (float fs : { 48000.0f, 44100.0f, 96000.0f, 192000.0f, 32000.0f })
    {
        SpaceBank bank; bank.prepare (fs); bool ok = true; double worst = -200, table = -200; int longest = 0;
        for (int which = 0; which < realspaces::count; ++which)
        {
            const auto& d = realspaces::data (which); const int n = (int) std::ceil (d.length * (double) fs / 48000.0), N = ((n + 9000) / kFrame + 1) * kFrame; longest = std::max (longest, n);
            std::vector<float> mem ((size_t) SpaceField::memoryFor (bank) + 16, 0.0f); SpaceField f; f.attach (mem.data(), &bank); f.configure (which); f.setDecay (d.t60, fs);
            std::vector<float> xl ((size_t) N, 0.0f), xr = xl, yl = xl, yr = xl; xl[17] = 1.0f;
            for (int i = 0; i < N; i += kFrame) f.process (&xl[(size_t) i], &xr[(size_t) i], &yl[(size_t) i], &yr[(size_t) i]);
            std::vector<double> hl ((size_t) n), hr ((size_t) n); double before = 0, after = 0, e = 0, r = 0;
            for (int i = 0; i < n; ++i) { hl[(size_t) i] = yl[(size_t) i + 17] / 0.75; hr[(size_t) i] = yr[(size_t) i + 17] / 0.25; }
            for (int i = 0; i < 17; ++i) before += std::fabs (yl[(size_t) i]);
            for (int i = n + 17; i < N; ++i) after += std::fabs (yl[(size_t) i]);
            if (fs == 48000.0f) { for (int i = 0; i < n; ++i) { const double a = d.left[i] * (double) d.scale, b = d.right[i] * (double) d.scale; e += (hl[(size_t) i] - a) * (hl[(size_t) i] - a) + (hr[(size_t) i] - b) * (hr[(size_t) i] - b); r += a * a + b * b; } table = std::max (table, 10 * std::log10 (e / r + 1e-30)); }
            for (int i = 0; i < N; ++i) { xl[(size_t) i] = 0.2f * nd (rng); xr[(size_t) i] = 0.2f * nd (rng); }
            std::fill (mem.begin(), mem.end(), 0.0f); f.configure (which); f.setDecay (d.t60, fs);
            for (int i = 0; i < N; i += kFrame) f.process (&xl[(size_t) i], &xr[(size_t) i], &yl[(size_t) i], &yr[(size_t) i]);
            double en = 0, es = 0;
            for (int t : { 5, 700, 1000, 3001, 5003, N - 700, N - 5 }) { double a = 0, b = 0; for (int k = 0; k <= std::min (t, n - 1); ++k) { const double u = xl[(size_t) (t - k)], v = xr[(size_t) (t - k)]; a += hl[(size_t) k] * (0.75 * u + 0.25 * v); b += hr[(size_t) k] * (0.75 * v + 0.25 * u); } en += (a - yl[(size_t) t]) * (a - yl[(size_t) t]) + (b - yr[(size_t) t]) * (b - yr[(size_t) t]); es += a * a + b * b; }
            const double db = 10 * std::log10 (en / es + 1e-30); worst = std::max (worst, db); if (db > -90 || before + after > 0.01) ok = false;
        }
        check (ok && table < -100, str ("%.0f Hz : ecart avec le calcul direct %.0f dB, lieu le plus long %.0f ms", fs, worst, 1000.0 * longest / fs));
    }

    printf ("Lieux reels : la queue prend le relais sans marche ni trou\n");
    for (int m : { 0, 1 })
        for (float dec : { 0.1f, 0.5f, 0.9f })
        {
            Params p; p.mode = m; p.decay = dec; auto e = make (p, 48000); const double T = modeSpec (m).tMin * std::pow (modeSpec (m).tMax / modeSpec (m).tMin, dec);
            const double span = std::min (0.6, 0.45 * T); Stereo s ((size_t) (48000 * (span + 0.3))); s.l[100] = s.r[100] = 0.02f; run (*e, s, 512); s.l[100] = s.r[100] = 0;
            Svf h[2], l[2]; for (int c = 0; c < 2; ++c) { h[c].set (350, 48000); l[c].set (2800, 48000); }
            std::vector<double> en; const int hop = 960, from = 100 + (int) (modeSpec (m).preShortMs * 48) + 480; double acc = 0;      // energie par 20 ms, ramenee a la droite de declin
            for (int i = 0; i < (int) s.l.size(); ++i) { const float a = l[0].lowpass (h[0].highpass (s.l[(size_t) i])), b = l[1].lowpass (h[1].highpass (s.r[(size_t) i])); if (i < from) continue; acc += a * a + b * b; if ((i - from) % hop == hop - 1) { en.push_back (10 * std::log10 (acc + 1e-30) + 60.0 * (double) (i - from) / 48000.0 / T); acc = 0; } }
            const int n = std::min ((int) en.size(), (int) (span / 0.02)); double lo = 1e9, hi = -1e9, step = 0; for (int i = 0; i < n; ++i) { lo = std::min (lo, en[(size_t) i]); hi = std::max (hi, en[(size_t) i]); if (i > 0) step = std::max (step, std::fabs (en[(size_t) i] - en[(size_t) i - 1])); }
            check (hi - lo < 9.0 && step < 4.5, std::string (modeName (m)) + str (" DECAY %.1f : relief %.1f dB, plus grand pas %.1f dB en 20 ms", dec, hi - lo, step));
        }

    printf ("CHURCH : le moteur donne exactement le son de reference, a tous les reglages\n");
    for (float fs : { 44100.0f, 48000.0f, 96000.0f })
    {
        float worst = -300.0f; int count = 0;
        for (float dec : { 0.0f, 0.7f, 1.0f }) for (float ton : { 0.0f, 0.4f, 1.0f })
        {
            Params p; p.mode = 4; p.decay = dec; p.tone = ton; p.level = 0.55f; p.expression = count % 3 == 2 ? 0.6f : 0.0f; p.preLong = count % 2 == 1; auto e = make (p, fs);
            Stereo s ((size_t) (fs * 1.2f)); for (size_t i = 0; i < s.l.size() / 3; ++i) { s.l[i] = 0.1f * nd (rng); s.r[i] = 0.1f * nd (rng); }
            Stereo d = s; run (*e, s, 512); NaveReference n (fs, p); float pk = 0, er = 0;
            for (size_t i = 0; i < s.l.size(); ++i) { float a, b; n.tick (0.5f * (d.l[i] + d.r[i]), a, b); pk = std::max (pk, std::max (std::fabs (a), std::fabs (b))); er = std::max (er, std::max (std::fabs (s.l[i] - d.l[i] - a), std::fabs (s.r[i] - d.r[i] - b))); }
            worst = std::max (worst, 20.0f * std::log10 (std::max (er, 1e-12f) / pk)); ++count;
        }
        check (worst < -66.0f, str ("%.0f Hz : %.0f reglages, ecart maximal %.0f dB sous la crete", fs, count, worst));
    }

    printf ("CHURCH : la reverb monte en douceur derriere la note, sur toute la largeur\n");
    for (float dec : { 0.3f, 0.7f, 1.0f })
    {
        Params p; p.mode = 4; p.decay = dec; p.tone = 0.4f; p.preLong = true; auto e = make (p, 48000);
        Stereo s (96000); s.l[0] = s.r[0] = 0.02f; run (*e, s, 512); s.l[0] = s.r[0] = 0;
        const int from = (int) (modeSpec (4).preLongMs * 48), hop = 480; std::vector<double> en;                                  // energie par 10 ms, depuis la fin du pre-delai
        for (int i = from; i + hop <= from + 60 * hop; i += hop) { double a = 0; for (int k = i; k < i + hop; ++k) a += s.l[(size_t) k] * s.l[(size_t) k] + s.r[(size_t) k] * s.r[(size_t) k]; en.push_back (a); }
        double first = 0, top = 0; for (int i = 0; i < 6; ++i) first += en[(size_t) i] / 6.0; for (size_t i = 0; i + 2 < en.size(); ++i) top = std::max (top, (en[i] + en[i + 1] + en[i + 2]) / 3.0);
        const double rise = 10 * std::log10 (first / top);
        Svf h[2], l[2]; for (int c = 0; c < 2; ++c) { h[c].set (150, 48000); l[c].set (1000, 48000); }
        double mid = 0, side = 0; for (size_t i = 0; i < s.l.size(); ++i) { const float a = l[0].lowpass (h[0].highpass (s.l[i])), b = l[1].lowpass (h[1].highpass (s.r[i])); mid += (a + b) * (a + b); side += (a - b) * (a - b); }
        const double width = 10 * std::log10 (side / mid);
        check (rise < -5.0 && width > -1.5, str ("DECAY %.1f : 60 premieres ms %.1f dB sous le maximum, cote / centre %.1f dB", dec, rise, width));
    }

    printf ("Footswitch, TAILS, changements de mode et reglages en jouant : aucun claquement\n");
    {
        // note grave tenue (110 Hz) : tout claquement ressort au-dessus de 6 kHz
        auto hiss = [&] (auto&& action, int m0, bool tails) -> std::pair<float, float>
        {
            Params p; p.mode = m0; p.spillover = tails; p.tone = 1.0f; auto e = make (p, 48000); Svf h1, h2; h1.set (6000, 48000); h2.set (6000, 48000);
            float worst = 0, base = 0; double ph = 0; Stereo s (64);
            for (int i = 0; i < 2600; ++i)
            {
                if (i > 1500) { action (p, i - 1500); e->setParams (p); }
                for (size_t k = 0; k < 64; ++k) { ph += 1; const float env = std::min (1.0f, (float) ph / 24000.0f); s.l[k] = s.r[k] = 0.3f * env * (float) std::sin (ph * 110.0 * 6.2831853 / 48000); }
                Stereo d = s; run (*e, s, 64);
                for (size_t k = 0; k < 64; ++k) { const float w = std::fabs (h2.highpass (h1.highpass (s.l[k] - d.l[k]))); if (i > 1200 && i <= 1500) base = std::max (base, w); if (i > 1500) worst = std::max (worst, w); }
            }
            auto db = [] (float v) { return 20.0f * std::log10 (std::max (v, 1e-9f) / 0.3f); };
            return { db (worst), db (base) };
        };
        struct T { const char* n; std::function<void (Params&, int)> f; bool tails; };
        const std::vector<T> tests = {
            { "footswitch, TAILS", [] (Params& p, int i) { p.on = (i / 200) % 2 == 1; }, true },
            { "footswitch, CUT", [] (Params& p, int i) { p.on = (i / 200) % 2 == 1; }, false },
            { "changement de mode", [] (Params& p, int i) { p.mode = (p.mode + (i % 170 == 0 ? 1 : 0)) & 7; }, true },
            { "changement de mode rapide", [] (Params& p, int i) { p.mode = (p.mode + (i % 6 == 0 ? 3 : 0)) & 7; }, true },
            { "PRE DELAY", [] (Params& p, int i) { p.preLong = (i / 90) % 2 == 0; }, true },
            { "DECAY, TONE, LEVEL balayes", [] (Params& p, int i) { p.decay = 0.5f + 0.5f * std::sin (i * 0.02f); p.level = 0.5f + 0.4f * std::sin (i * 0.03f); p.tone = 0.5f + 0.5f * std::cos (i * 0.017f); }, true },
            { "EXPRESSION balayee", [] (Params& p, int i) { p.expression = 0.5f - 0.5f * std::cos (i * 0.02f); }, true } };
        for (auto& t : tests)
        {
            float w = -200; bool ok = true;
            for (int m : { 0, 1, 2, 3, 4, 6, 7 }) { const auto r = hiss (t.f, m, t.tails); w = std::max (w, r.first); if (r.first > std::max (-62.0f, r.second + 12.0f)) ok = false; }     // le Shimmer a ses propres aigus : comparaison a la note tenue
            check (ok, std::string (t.n) + str (" : %.0f dB", w));
        }
    }

    printf ("Coupure nette, reprise, sommeil\n");
    {
        Params p; p.mode = 4; p.spillover = false; auto e = make (p, 48000); Stereo s (48000); for (auto& v : s.l) v = 0.2f * nd (rng); s.r = s.l; run (*e, s, 256);
        p.on = false; e->setParams (p); Stereo q (24000); run (*e, q, 256); float late = 0; for (size_t i = 2400; i < q.l.size(); ++i) late = std::max (late, std::fabs (q.l[i]));
        check (late == 0.0f, "CUT : silence complet 50 ms apres l'appui");
        p.on = true; e->setParams (p); Stereo u (24000); run (*e, u, 256); float ghost = 0; for (float v : u.l) ghost = std::max (ghost, std::fabs (v)); check (ghost == 0.0f, "reprise sans reste de l'ancienne queue");
        p.spillover = true; auto f = make (p, 48000); run (*f, s, 256); p.on = false; f->setParams (p); Stereo t (48000); run (*f, t, 256); float tail = 0; for (size_t i = 24000; i < t.l.size(); ++i) tail = std::max (tail, std::fabs (t.l[i])); check (tail > 1e-3f, "TAILS : la queue continue apres l'appui");
    }

    printf ("Reglages au hasard, blocs et frequences au hasard\n");
    {
        bool ok = true; float pk = 0;
        for (int it = 0; it < 24; ++it)
        {
            const double rates[] = { 44100, 48000, 88200, 96000, 176400, 192000 }; Params p; auto e = make (p, rates[it % 6]);
            for (int i = 0; i < 700; ++i)
            {
                if (ud (rng) < 0.15f) p.mode = (int) (ud (rng) * 7.99f);
                if (ud (rng) < 0.2f) p.decay = ud (rng); if (ud (rng) < 0.2f) p.tone = ud (rng); if (ud (rng) < 0.2f) p.level = ud (rng);
                if (ud (rng) < 0.1f) p.preLong = ! p.preLong; if (ud (rng) < 0.1f) p.on = ! p.on; if (ud (rng) < 0.05f) p.spillover = ! p.spillover; if (ud (rng) < 0.2f) p.expression = ud (rng);
                e->setParams (p); Stereo s ((size_t) (1 + (int) (ud (rng) * 900))); for (size_t k = 0; k < s.l.size(); ++k) { s.l[k] = 0.4f * nd (rng); s.r[k] = 0.4f * nd (rng); }
                const Stereo d = s; run (*e, s, 4096); for (size_t k = 0; k < s.l.size(); ++k) { const float w = s.l[k] - d.l[k]; if (! std::isfinite (w)) ok = false; pk = std::max (pk, std::fabs (w)); }
            }
        }
        check (ok && pk <= 2.01f, str ("crete de la reverb %.2f", pk));
    }
    printf (failures == 0 ? "\nTout est bon.\n" : "\n%d echec(s).\n", failures);
    return failures == 0 ? 0 : 1;
}
