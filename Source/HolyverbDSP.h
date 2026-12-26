/*
    Holyverb - moteur de reverb stereo a 8 modes (sans dependance JUCE).

    Controles : DECAY, TONE, LEVEL, MODE, PRE-DELAY (short / long), EXPRESSION,
                ON (footswitch), SPILLOVER (les queues continuent apres coupure).

    Le signal sec passe intact : seule la reverb est ajoutee.
    Le calcul se fait par trames de 32 echantillons (la reverb sort 0,7 ms plus tard, le sec sans aucun retard) :
    le rendu est identique quelle que soit la taille de bloc du DAW.
*/
#pragma once

#include <vector>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include "RealSpaces.h"

#if (defined (__SSE2__) || defined (_M_X64)) && ! defined (HV_NO_SSE)
 #include <emmintrin.h>
 #define HV_SSE 1
#endif
#if defined (_MSC_VER) && ! defined (__clang__)
 #define HV_INLINE __forceinline
#else
 #define HV_INLINE inline __attribute__ ((always_inline))
#endif

namespace holyverb
{

constexpr float kPi    = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;
constexpr int   kFrame = 32;          // echantillons par trame

inline float clampf (float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
inline float dbToGain (float db) { return std::pow (10.0f, db * 0.05f); }

//==============================================================================
// 4 flottants traites ensemble (SSE2 sur PC et Mac Intel, vecteurs du compilateur sur Apple Silicon)
#if HV_SSE
struct F4
{
    __m128 v;
    F4() = default;
    HV_INLINE F4 (__m128 x) : v (x) {}
    HV_INLINE F4 (float x) : v (_mm_set1_ps (x)) {}
    static HV_INLINE F4 load (const float* p) { return _mm_loadu_ps (p); }
    HV_INLINE void store (float* p) const     { _mm_storeu_ps (p, v); }
};
HV_INLINE F4 operator+ (F4 a, F4 b) { return _mm_add_ps (a.v, b.v); }
HV_INLINE F4 operator- (F4 a, F4 b) { return _mm_sub_ps (a.v, b.v); }
HV_INLINE F4 operator* (F4 a, F4 b) { return _mm_mul_ps (a.v, b.v); }
HV_INLINE F4 ramp4 (float a, float d) { return _mm_setr_ps (a, a + d, a + 2.0f * d, a + 3.0f * d); }
HV_INLINE void transpose4 (F4& a, F4& b, F4& c, F4& d) { _MM_TRANSPOSE4_PS (a.v, b.v, c.v, d.v); }
HV_INLINE F4 rsqrtSeed (F4 x) { return _mm_castsi128_ps (_mm_sub_epi32 (_mm_set1_epi32 (0x5f375a86), _mm_srli_epi32 (_mm_castps_si128 (x.v), 1))); }
#else
typedef float V4sf __attribute__ ((vector_size (16)));
typedef uint32_t V4ui __attribute__ ((vector_size (16)));
struct F4
{
    V4sf v;
    F4() = default;
    HV_INLINE F4 (V4sf x) : v (x) {}
    HV_INLINE F4 (float x) : v { x, x, x, x } {}
    static HV_INLINE F4 load (const float* p) { V4sf x; std::memcpy (&x, p, 16); return x; }
    HV_INLINE void store (float* p) const     { std::memcpy (p, &v, 16); }
};
HV_INLINE F4 operator+ (F4 a, F4 b) { return a.v + b.v; }
HV_INLINE F4 operator- (F4 a, F4 b) { return a.v - b.v; }
HV_INLINE F4 operator* (F4 a, F4 b) { return a.v * b.v; }
HV_INLINE F4 ramp4 (float a, float d) { return V4sf { a, a + d, a + 2.0f * d, a + 3.0f * d }; }
HV_INLINE void transpose4 (F4& a, F4& b, F4& c, F4& d)
{
    const V4sf t0 = __builtin_shufflevector (a.v, b.v, 0, 4, 1, 5), t1 = __builtin_shufflevector (a.v, b.v, 2, 6, 3, 7);
    const V4sf t2 = __builtin_shufflevector (c.v, d.v, 0, 4, 1, 5), t3 = __builtin_shufflevector (c.v, d.v, 2, 6, 3, 7);
    a = __builtin_shufflevector (t0, t2, 0, 1, 4, 5); b = __builtin_shufflevector (t0, t2, 2, 3, 6, 7);
    c = __builtin_shufflevector (t1, t3, 0, 1, 4, 5); d = __builtin_shufflevector (t1, t3, 2, 3, 6, 7);
}
HV_INLINE F4 rsqrtSeed (F4 x) { const V4ui k = { 0x5f375a86u, 0x5f375a86u, 0x5f375a86u, 0x5f375a86u }; return (V4sf) (k - ((V4ui) x.v >> 1)); }
#endif

// 1 / racine : estimation par les bits puis deux corrections (erreur < 1e-5), identique sur toutes les machines
HV_INLINE F4 rsqrt (F4 x)
{
    F4 y = rsqrtSeed (x);
    const F4 h = x * F4 (0.5f), c (1.5f);
    y = y * (c - h * y * y);
    return y * (c - h * y * y);
}

// tirage pseudo-aleatoire deterministe (geometrie des espaces, toujours identique)
struct Rng
{
    uint32_t s;
    explicit Rng (uint32_t seed) : s (seed * 2654435761u + 0x6d2b79f5u) { if (s == 0) s = 1; for (int i = 0; i < 8; ++i) next(); }
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float uni()  { return (float) (next() >> 8) * (1.0f / 16777216.0f); }
    float sign() { return (next() & 0x10000u) ? 1.0f : -1.0f; }
};

//==============================================================================
// Transformee de Hadamard sur N voies x une trame, par groupes de G voies, normalisee : aucune perte d'energie
template <int N, int G = N>
inline void hadamardFrame (float (*x)[kFrame])
{
    int h = 1;
    for (; h * 4 <= G; h <<= 2)                                   // deux etages a la fois
        for (int i = 0; i < N; i += h * 4)
            for (int j = i; j < i + h; ++j)
            {
                float *p0 = x[j], *p1 = x[j + h], *p2 = x[j + 2 * h], *p3 = x[j + 3 * h];
                for (int k = 0; k < kFrame; k += 4)
                {
                    const F4 a = F4::load (p0 + k), b = F4::load (p1 + k), c = F4::load (p2 + k), d = F4::load (p3 + k);
                    const F4 s0 = a + b, s1 = a - b, s2 = c + d, s3 = c - d;
                    (s0 + s2).store (p0 + k); (s1 + s3).store (p1 + k); (s0 - s2).store (p2 + k); (s1 - s3).store (p3 + k);
                }
            }
    for (; h < G; h <<= 1)
        for (int i = 0; i < N; i += h << 1)
            for (int j = i; j < i + h; ++j)
            {
                float *p0 = x[j], *p1 = x[j + h];
                for (int k = 0; k < kFrame; k += 4)
                {
                    const F4 a = F4::load (p0 + k), b = F4::load (p1 + k);
                    (a + b).store (p0 + k); (a - b).store (p1 + k);
                }
            }
    const F4 g (G == 8 ? 0.35355339f : (G == 16 ? 0.25f : 0.17677670f));
    for (int j = 0; j < N; ++j)
        for (int k = 0; k < kFrame; k += 4) (F4::load (x[j] + k) * g).store (x[j] + k);
}

//==============================================================================
// Ligne a retard : anneau de taille puissance de 2, ecriture par trame, quelques echantillons recopies apres la fin
// pour lire des groupes contigus sans test de bouclage.
class Ring
{
public:
    static constexpr int kGuard = 8;
    static int sizeFor (int maxDelay) { int n = 64; while (n < maxDelay + kFrame + 16) n <<= 1; return n; }
    void attach (float* mem, int size) { b = mem; mask = size - 1; }
    inline void writeFrame (int w, const float* x)
    {
        std::memcpy (b + w, x, sizeof (float) * kFrame);          // w est un multiple de kFrame
        if (w == 0) std::memcpy (b + mask + 1, b, sizeof (float) * kGuard);
    }
    inline float at (int pos) const { return b[pos & mask]; }
    float* b = nullptr;
    int mask = 0;
};

//==============================================================================
// Filtres
struct Svf      // 2e ordre, reglable sans clic (passe-bas, passe-haut)
{
    float g = 0.1f, k = 1.41421356f, a1 = 1, a2 = 0, a3 = 0, s1 = 0, s2 = 0;
    void set (float fc, float fs, float q = 0.70710678f)
    {
        g = std::tan (kPi * clampf (fc, 5.0f, 0.47f * fs) / fs); k = 1.0f / q;
        a1 = 1.0f / (1.0f + g * (g + k)); a2 = g * a1; a3 = g * a2;
    }
    inline void tick (float x, float& lp, float& bp)
    {
        const float v3 = x - s2, v1 = a1 * s1 + a2 * v3, v2 = s2 + a2 * s1 + a3 * v3;
        s1 = 2.0f * v1 - s1; s2 = 2.0f * v2 - s2; lp = v2; bp = v1;
    }
    inline float lowpass (float x)  { float l, b; tick (x, l, b); return l; }
    inline float highpass (float x) { float l, b; tick (x, l, b); return x - k * b - l; }
    void clear() { s1 = s2 = 0; }
};

struct Bell     // cloche ou plateau grave du 2e ordre (couleur fixe d'un mode)
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void setPeak (float fc, float fs, float q, float db)
    {
        const float A = std::pow (10.0f, db / 40.0f), w = kTwoPi * clampf (fc, 10.0f, 0.45f * fs) / fs, c = std::cos (w), al = std::sin (w) / (2.0f * q);
        const float a0 = 1.0f + al / A;
        b0 = (1.0f + al * A) / a0; b1 = -2.0f * c / a0; b2 = (1.0f - al * A) / a0; a1 = b1; a2 = (1.0f - al / A) / a0;
    }
    void setHighShelf (float fc, float fs, float db)
    {
        const float A = std::pow (10.0f, db / 40.0f), w = kTwoPi * clampf (fc, 10.0f, 0.45f * fs) / fs, c = std::cos (w), al = std::sin (w) * 0.70710678f, r = 2.0f * std::sqrt (A) * al;
        const float a0 = (A + 1) - (A - 1) * c + r;
        b0 = A * ((A + 1) + (A - 1) * c + r) / a0; b1 = -2 * A * ((A - 1) + (A + 1) * c) / a0; b2 = A * ((A + 1) + (A - 1) * c - r) / a0;
        a1 = 2 * ((A - 1) - (A + 1) * c) / a0; a2 = ((A + 1) - (A - 1) * c - r) / a0;
    }
    inline float process (float x) { const float y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
    void clear() { z1 = z2 = 0; }
};

//==============================================================================
// Diffuseur 2 x 8 voies (gauche, droite) sans reinjection : 4 etages de retards courts + melange orthogonal.
// 4 096 trajets par cote, aucune resonance (pas de boucle), energie conservee, image stereo de l'entree gardee.
class Diffuser
{
public:
    static constexpr int N = 16, S = 4;
    static int stageSize (float fs, int s) { static const float maxMs[S] = { 13.0f, 30.0f, 62.0f, 114.0f }; return Ring::sizeFor ((int) (maxMs[s] * 0.001f * fs) + 2); }
    static int memoryFor (float fs)        { int n = 0; for (int s = 0; s < S; ++s) n += N * (stageSize (fs, s) + kPad); return n; }

    float* attach (float* mem, float fs)
    {
        for (int s = 0; s < S; ++s) { base[s] = mem; maxSize[s] = stageSize (fs, s); mem += N * (maxSize[s] + kPad); }
        return mem;
    }

    void configure (float fs, const float* stageMs, uint32_t seed)
    {
        Rng r (seed);
        for (int s = 0; s < S; ++s)
        {
            const float D = stageMs[s] * 0.001f * fs;
            const int size = std::min (maxSize[s], Ring::sizeFor ((int) D + 2));
            int perm[N];                                       // un retard par seizieme de l'etage, moitie a gauche, moitie a droite
            for (int i = 0; i < N / 2; ++i) { const int f = r.sign() > 0.0f ? 1 : 0; perm[i] = 2 * i + f; perm[i + N / 2] = 2 * i + 1 - f; }
            for (int c = 0; c < N; c += N / 2) for (int i = N / 2 - 1; i > 0; --i) std::swap (perm[c + i], perm[c + (int) (r.uni() * (float) (i + 1))]);
            for (int i = 0; i < N; ++i)
            {
                ring[s][i].attach (base[s] + i * (maxSize[s] + kPad), size);
                del[s][i] = (int) (D * ((float) perm[i] + r.uni()) / (float) N);
                sgn[s][i] = r.sign();
            }
        }
    }

    // x : 16 voies x trame, en place. tap : sortie apres l'etage 2 (attaque plus nette)
    void process (float (*x)[kFrame], float (*mid)[kFrame], int w)
    {
        for (int s = 0; s < S; ++s)
        {
            for (int i = 0; i < N; ++i)
            {
                Ring& q = ring[s][i];
                const int ww = w & q.mask;
                q.writeFrame (ww, x[i]);
                const int p = (ww - del[s][i]) & q.mask, n1 = std::min (kFrame, q.mask + 1 - p);
                const float g = sgn[s][i];
                float* d = x[i];
                const float* a = q.b + p;
                for (int k = 0; k < n1; ++k) d[k] = a[k] * g;
                for (int k = n1; k < kFrame; ++k) d[k] = q.b[k - n1] * g;
            }
            hadamardFrame<N, N / 2> (x);
            if (s == 1 && mid != nullptr) std::memcpy (mid, x, sizeof (float) * N * kFrame);
        }
    }

private:
    static constexpr int kPad = Ring::kGuard + 72;            // decale les lignes entre elles (cache du processeur)
    float* base[S] {};
    int maxSize[S] {};
    Ring ring[S][N];
    int del[S][N] {};
    float sgn[S][N] {};
};

//==============================================================================
// Champ tardif : 32 lignes a retard bouclees par une matrice orthogonale.
// Chaque ligne perd exactement ce qu'il faut pour tenir la duree demandee dans quatre zones de frequence
// (grave, medium, aigu, air) ; longueurs animees tres lentement et independamment.
struct DecayCurve { float low, mid, high, air, fLow, fHigh, fAir; };        // durees (s) et frequences de transition (Hz)

class LateField
{
public:
    static constexpr int N = 32;
    static int lineSize (float sampleRateHz, float maxMs) { return Ring::sizeFor ((int) (maxMs * 0.001f * sampleRateHz) + 64); }
    static int memoryFor (float sampleRateHz, float maxMs) { return N * (lineSize (sampleRateHz, maxMs) + Ring::kGuard + 72); }

    float* attach (float* mem, float sampleRate, float maxMs) { base = mem; maxSize = lineSize (sampleRate, maxMs); return mem + memoryFor (sampleRate, maxMs); }

    void configure (float sampleRate, float minMs, float maxMs, float maxDepthMs, uint32_t seed)
    {
        fs = sampleRate;
        Rng r (seed);
        const float headroom = maxDepthMs * 0.001f * fs + 4.0f;
        const int size = std::min (maxSize, Ring::sizeFor ((int) (maxMs * 1.02f * 0.001f * fs + 2.0f * headroom)));
        int perm[N]; for (int i = 0; i < N; ++i) perm[i] = i;
        for (int i = N - 1; i > 0; --i) std::swap (perm[i], perm[(int) (r.uni() * (float) (i + 1))]);
        sumLen = 0.0f;
        for (int i = 0; i < N; ++i)
        {
            const float u = ((float) perm[i] + 0.15f + 0.7f * r.uni()) / (float) N;
            const float ms = minMs * std::pow (maxMs / minMs, u);
            len[i] = ms * 0.001f * fs;
            baseInt[i] = (int) len[i];
            sumLen += len[i];
            ring[i].attach (base + i * (maxSize + Ring::kGuard + 72), size);
            inSign[i] = r.sign(); fbSign[i] = r.sign();
            ph1[i] = r.uni(); ph2[i] = r.uni();
            rate1[i] = 0.72f + 0.56f * r.uni(); rate2[i] = 1.55f + 0.9f * r.uni();
            off[i] = 1.0f;
        }
        // sorties : deux motifs de signes orthogonaux (gauche et droite decorrelees)
        int half[N]; for (int i = 0; i < N; ++i) half[i] = i;
        for (int i = N - 1; i > 0; --i) std::swap (half[i], half[(int) (r.uni() * (float) (i + 1))]);
        for (int i = 0; i < N; ++i)
        {
            const float s = r.sign();
            outL[half[i]] = s; outR[half[i]] = i < N / 2 ? s : -s;
        }
        for (int s = 0; s < 3; ++s) for (int i = 0; i < N; ++i) { x1[s][i] = 0.0f; y1[s][i] = 0.0f; }
        modInit = false;
    }

    float meanSeconds() const { return sumLen / (float) N / fs; }

    void setDecay (const DecayCurve& c)
    {
        const float kl = std::tan (kPi * clampf (c.fLow, 20.0f, 0.4f * fs) / fs);
        const float kh = std::tan (kPi * clampf (c.fHigh, 200.0f, 0.45f * fs) / fs);
        const float ka = std::tan (kPi * clampf (c.fAir, 400.0f, 0.46f * fs) / fs);
        const float aLow = 3.0f / std::max (0.03f, c.low), aMid = 3.0f / std::max (0.03f, c.mid);
        const float aHigh = 3.0f / std::max (0.03f, c.high), aAir = 3.0f / std::max (0.03f, c.air);
        constexpr float ln10 = 2.302585093f;
        for (int i = 0; i < N; ++i)
        {
            const float t = len[i] / fs * ln10;
            gMid[i] = std::exp (-aMid * t);
            if (! modInit) gNow[i] = gMid[i];
            shelfLow  (0, i, std::exp (-0.5f * (aLow - aMid) * t), kl);
            shelfHigh (1, i, std::exp (-0.5f * (aHigh - aMid) * t), kh);
            shelfHigh (2, i, std::exp (-0.5f * (aAir - aHigh) * t), ka);
        }
    }

    void setModulation (float depthMs, float rateHz) { depth = depthMs * 0.001f * fs; rate = rateHz * (float) kFrame / fs; }

    // in : 16 voies diffusees ; l, r : sortie stereo
    void process (const float (*in)[kFrame], float gIn, float* l, float* r, int w)
    {
        alignas (32) float x[N][kFrame];

        for (int i = 0; i < N; ++i)
        {
            // position de lecture : glisse lineaire vers la prochaine valeur du mouvement lent
            ph1[i] += rate * rate1[i]; if (ph1[i] >= 1.0f) ph1[i] -= 1.0f;
            ph2[i] += rate * rate2[i]; if (ph2[i] >= 1.0f) ph2[i] -= 1.0f;
            const float next = 1.0f + depth * (1.0f + 0.62f * sinTurn (ph1[i]) + 0.38f * sinTurn (ph2[i]));
            if (! modInit) off[i] = next;
            const float inc = (next - off[i]) * (1.0f / (float) kFrame);
            readFrame (ring[i], w, baseInt[i], off[i], inc, x[i]);
            off[i] = next;
        }
        modInit = true;

        // pertes : 4 lignes x 4 echantillons a la fois
        for (int i = 0; i < N; i += 4)
        {
            F4 g = F4::load (gNow + i);                       // DECAY en mouvement : les pertes glissent d'une trame a l'autre, sans marche
            const F4 dg = (F4::load (gMid + i) - g) * F4 (1.0f / (float) kFrame);
            F4::load (gMid + i).store (gNow + i);
            F4 b0[3], b1[3], a1[3], xs[3], ys[3];
            for (int s = 0; s < 3; ++s)
            {
                b0[s] = F4::load (cb0[s] + i); b1[s] = F4::load (cb1[s] + i); a1[s] = F4::load (ca1[s] + i);
                xs[s] = F4::load (x1[s] + i);  ys[s] = F4::load (y1[s] + i);
            }
            for (int k = 0; k < kFrame; k += 4)
            {
                F4 v[4] = { F4::load (x[i] + k), F4::load (x[i + 1] + k), F4::load (x[i + 2] + k), F4::load (x[i + 3] + k) };
                transpose4 (v[0], v[1], v[2], v[3]);
                for (int q = 0; q < 4; ++q)
                {
                    g = g + dg;
                    F4 u = v[q] * g;
                    for (int s = 0; s < 3; ++s)
                    {
                        const F4 y = b0[s] * u + b1[s] * xs[s] - a1[s] * ys[s];
                        xs[s] = u; ys[s] = y; u = y;
                    }
                    v[q] = u;
                }
                transpose4 (v[0], v[1], v[2], v[3]);
                for (int q = 0; q < 4; ++q) v[q].store (x[i + q] + k);
            }
            for (int s = 0; s < 3; ++s) { xs[s].store (x1[s] + i); ys[s].store (y1[s] + i); }
        }

        // sortie stereo
        for (int k = 0; k < kFrame; k += 4)
        {
            F4 sl (0.0f), sr (0.0f);
            for (int i = 0; i < N; ++i)
            {
                const F4 v = F4::load (x[i] + k);
                sl = sl + v * F4 (outL[i]); sr = sr + v * F4 (outR[i]);
            }
            const F4 g (0.17677670f);
            (sl * g).store (l + k); (sr * g).store (r + k);
        }

        // melange orthogonal, permutation des lignes, entree
        hadamardFrame<N> (x);
        for (int i = 0; i < N; ++i)
        {
            const int j = (i * 11 + 7) & (N - 1);                 // la ligne i recoit la voie j
            const F4 gf (fbSign[i]), gi (inSign[i] * gIn);
            const float* a = x[j]; const float* b = in[i & 15];
            alignas (16) float y[kFrame];
            for (int k = 0; k < kFrame; k += 4) (F4::load (a + k) * gf + F4::load (b + k) * gi).store (y + k);
            ring[i].writeFrame (w & ring[i].mask, y);
        }
    }

    // lecture d'une trame a retard glissant (interpolation cubique) ; retard = base + off, off >= 1
    static inline void readFrame (const Ring& q, int w, int baseDelay, float off, float inc, float* out)
    {
        for (int k = 0; k < kFrame; k += 4)
        {
            const float m0 = off + inc * (float) k, m3 = m0 + 3.0f * inc;
            const int i0 = (int) m0;
            if (i0 == (int) m3)
            {
                const float* p = q.b + ((w + k - baseDelay - i0 - 2) & q.mask);
                const F4 x2 = F4::load (p), x1v = F4::load (p + 1), x0 = F4::load (p + 2), xm = F4::load (p + 3);
                const F4 f = ramp4 (m0 - (float) i0, inc);
                const F4 h (0.5f);
                const F4 c1 = h * (x1v - xm);
                const F4 c2 = xm - F4 (2.5f) * x0 + F4 (2.0f) * x1v - h * x2;
                const F4 c3 = h * (x2 - xm) + F4 (1.5f) * (x0 - x1v);
                (((c3 * f + c2) * f + c1) * f + x0).store (out + k);
            }
            else
                for (int j = 0; j < 4; ++j)
                {
                    const float m = m0 + inc * (float) j;
                    const int i = (int) m; const float f = m - (float) i;
                    const float* p = q.b + ((w + k + j - baseDelay - i - 2) & q.mask);
                    const float x2 = p[0], x1v = p[1], x0 = p[2], xm = p[3];
                    const float c1 = 0.5f * (x1v - xm), c2 = xm - 2.5f * x0 + 2.0f * x1v - 0.5f * x2, c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1v);
                    out[k + j] = ((c3 * f + c2) * f + c1) * f + x0;
                }
        }
    }

    // sinus d'une phase en tours (0..1), erreur < 0,1 % (mouvement lent des lignes)
    static inline float sinTurn (float ph)
    {
        float t = ph - 0.5f;                                      // [-0.5, 0.5[
        t = 16.0f * t * (0.5f - std::fabs (t));                   // parabole
        return -(0.775f * t + 0.225f * t * std::fabs (t));
    }

private:
    void shelfLow (int s, int i, float rootG, float k)
    {
        const float p = k * rootG, q = k / rootG, n = 1.0f / (1.0f + q);
        cb0[s][i] = (1.0f + p) * n; cb1[s][i] = (p - 1.0f) * n; ca1[s][i] = (q - 1.0f) * n;
    }
    void shelfHigh (int s, int i, float rootG, float k)
    {
        const float a = rootG / k, b = 1.0f / (k * rootG), n = 1.0f / (1.0f + b);
        cb0[s][i] = (1.0f + a) * n; cb1[s][i] = (1.0f - a) * n; ca1[s][i] = (1.0f - b) * n;
    }

    float fs = 48000.0f, sumLen = 1.0f, depth = 0.0f, rate = 0.0f;
    float* base = nullptr;
    int maxSize = 64;
    bool modInit = false;
    Ring ring[N];
    int baseInt[N] {};
    alignas (16) float gMid[N] {}, gNow[N] {}, cb0[3][N] {}, cb1[3][N] {}, ca1[3][N] {}, x1[3][N] {}, y1[3][N] {};
    float len[N] {}, off[N] {}, ph1[N] {}, ph2[N] {}, rate1[N] {}, rate2[N] {}, inSign[N] {}, fbSign[N] {}, outL[N] {}, outR[N] {};
};

//==============================================================================
// Petit diffuseur (passe-tout a retard fixe)
class Smear
{
public:
    void prepare (float maxSeconds, float fs) { int n = 64; while (n < (int) (maxSeconds * fs) + 4) n <<= 1; b.assign ((size_t) n, 0.0f); mask = n - 1; w = 0; }
    void clear (float samples) { std::fill (b.begin(), b.end(), 0.0f); w = 0; d = std::min (mask, std::max (1, (int) samples)); }
    inline float process (float x, float g) { const float y = b[(size_t) ((w - d) & mask)], v = x - g * y; b[(size_t) w] = v; w = (w + 1) & mask; return y + g * v; }
    int delay() const { return d; }
private:
    std::vector<float> b; int mask = 0, w = 0, d = 1;
};

//==============================================================================
// Premieres reflexions : motifs stereo calcules pour trois lieux (piece, salle, nef)
struct ErTap { float ms, g; };
struct ErPattern { ErTap l[12], r[12]; };

inline const ErPattern& erPattern (int i)
{
    static const ErPattern p[3] = {
        // piece
        { { { 3.83f, 0.466f }, { 9.12f, -0.498f }, { 11.04f, 0.465f }, { 14.82f, 0.273f }, { 16.39f, -0.274f }, { 21.76f, -0.200f },
            { 22.64f, 0.232f }, { 26.36f, -0.174f }, { 29.37f, 0.098f }, { 33.88f, -0.075f }, { 38.33f, -0.098f }, { 40.70f, 0.142f } },
          { { 3.91f, 0.577f }, { 8.06f, 0.447f }, { 10.13f, 0.440f }, { 15.64f, 0.302f }, { 16.27f, -0.192f }, { 22.18f, 0.132f },
            { 23.98f, 0.199f }, { 28.32f, -0.173f }, { 30.81f, -0.093f }, { 32.85f, 0.095f }, { 37.89f, -0.138f }, { 40.17f, -0.149f } } },
        // salle
        { { { 29.79f, 0.513f }, { 37.31f, 0.360f }, { 44.61f, 0.196f }, { 55.32f, -0.459f }, { 60.04f, -0.214f }, { 75.86f, -0.352f },
            { 79.88f, -0.161f }, { 92.34f, -0.345f }, { 96.59f, -0.141f }, { 106.38f, 0.155f }, { 1.0f, 0.0f }, { 1.0f, 0.0f } },
          { { 27.98f, 0.503f }, { 37.66f, -0.359f }, { 45.00f, -0.197f }, { 54.25f, 0.441f }, { 60.28f, 0.357f }, { 73.55f, 0.215f },
            { 83.79f, -0.307f }, { 86.10f, 0.140f }, { 98.81f, 0.265f }, { 109.15f, -0.161f }, { 1.0f, 0.0f }, { 1.0f, 0.0f } } },
        // nef
        { { { 28.89f, 0.547f }, { 30.69f, -0.218f }, { 52.05f, 0.340f }, { 69.24f, 0.365f }, { 78.98f, 0.366f }, { 95.68f, 0.178f },
            { 107.19f, 0.311f }, { 131.25f, 0.170f }, { 145.10f, -0.220f }, { 164.92f, -0.168f }, { 171.33f, 0.108f }, { 189.02f, -0.157f } },
          { { 25.41f, 0.570f }, { 35.29f, 0.193f }, { 52.28f, 0.345f }, { 67.08f, 0.337f }, { 85.34f, -0.373f }, { 95.97f, 0.180f },
            { 112.55f, -0.324f }, { 120.91f, 0.179f }, { 140.50f, -0.196f }, { 160.80f, 0.171f }, { 179.42f, 0.117f }, { 185.36f, 0.124f } } }
    };
    return p[i];
}

class EarlyReflections
{
public:
    static int memoryFor (float fs) { return 2 * (Ring::sizeFor ((int) (0.2f * fs)) + Ring::kGuard + 72); }
    float* attach (float* mem, float sampleRate)
    {
        fs = sampleRate;
        const int n = Ring::sizeFor ((int) (0.2f * fs));
        for (int c = 0; c < 2; ++c) { ring[c].attach (mem + c * (n + Ring::kGuard + 72), n); for (auto& q : sm[c]) q.prepare (0.02f, fs); }
        return mem + memoryFor (fs);
    }
    void configure (int pattern, float scale, float dampHz)
    {
        const ErPattern& p = erPattern (pattern);
        for (int c = 0; c < 2; ++c)
        {
            for (int i = 0; i < 12; ++i)
            {
                const ErTap& t = c == 0 ? p.l[i] : p.r[i];
                del[c][i] = std::max (1, (int) std::lround (t.ms * scale * 0.001f * fs)); g[c][i] = t.g;
            }
            z[c] = 0.0f;
            // petits diffuseurs : les reflexions s'etalent, aucun echo distinct sur les attaques seches
            static const float ms[3][3] = { { 0.83f, 1.97f, 3.61f }, { 2.29f, 4.93f, 8.17f }, { 3.31f, 7.19f, 12.7f } };
            for (int i = 0; i < 3; ++i) sm[c][i].clear (ms[pattern][i] * scale * (c == 0 ? 1.0f : 1.087f) * 0.001f * fs);
        }
        a = 1.0f - std::exp (-kTwoPi * dampHz / fs);
    }
    void process (const float* inL, const float* inR, float* l, float* r, int w)
    {
        alignas (16) float t[kFrame];
        for (int c = 0; c < 2; ++c)
        {
            const float* a0 = c == 0 ? inL : inR; const float* b0 = c == 0 ? inR : inL;
            for (int k = 0; k < kFrame; k += 4) (F4::load (a0 + k) * F4 (0.75f) + F4::load (b0 + k) * F4 (0.25f)).store (t + k);
            ring[c].writeFrame (w & ring[c].mask, t);
            alignas (16) float near[kFrame], far[kFrame];
            std::memset (near, 0, sizeof (near)); std::memset (far, 0, sizeof (far));
            for (int i = 0; i < 12; ++i)
            {
                float* d = i < 5 ? near : far;                  // les plus lointaines ont perdu une partie de leurs aigus
                const Ring& q = ring[c];
                const int p = (w - del[c][i]) & q.mask, n1 = std::min (kFrame, q.mask + 1 - p);
                const float gg = g[c][i];
                for (int k = 0; k < n1; ++k) d[k] += gg * q.b[p + k];
                for (int k = n1; k < kFrame; ++k) d[k] += gg * q.b[k - n1];
            }
            float* o = c == 0 ? l : r;
            for (int k = 0; k < kFrame; ++k)
            {
                z[c] += a * (far[k] - z[c]);
                float y = near[k] + z[c];
                for (auto& q : sm[c]) y = q.process (y, 0.58f);
                o[k] = y;
            }
        }
    }
private:
    Smear sm[2][3];
    float fs = 48000.0f, a = 0.5f;
    Ring ring[2];
    int del[2][12] {};
    float g[2][12] {}, z[2] {};
};

//==============================================================================
// Transformee de Fourier complexe sur place (parties reelle et imaginaire separees), taille puissance de 2.
// Sens inverse : echanger re et im.
class Fft
{
public:
    void prepare (int size)
    {
        n = size; rev.resize ((size_t) n); c.assign ((size_t) n, 0.0f); s.assign ((size_t) n, 0.0f);
        int bits = 0; while ((1 << bits) < n) ++bits;
        for (int i = 0; i < n; ++i) { int r = 0; for (int b = 0; b < bits; ++b) if (i & (1 << b)) r |= 1 << (bits - 1 - b); rev[(size_t) i] = r; }
        for (int h = 4; h < n; h <<= 1)
            for (int k = 0; k < h; ++k) { const double a = -3.14159265358979323846 * k / h; c[(size_t) (h + k)] = (float) std::cos (a); s[(size_t) (h + k)] = (float) std::sin (a); }
    }
    void run (float* re, float* im) const
    {
        for (int i = 0; i < n; ++i) { const int j = rev[(size_t) i]; if (j > i) { std::swap (re[i], re[j]); std::swap (im[i], im[j]); } }
        for (int i = 0; i < n; i += 4)                                // deux premiers etages
        {
            const float a = re[i] + re[i + 1], b = re[i] - re[i + 1], e = re[i + 2] + re[i + 3], f = re[i + 2] - re[i + 3];
            const float p = im[i] + im[i + 1], q = im[i] - im[i + 1], u = im[i + 2] + im[i + 3], v = im[i + 2] - im[i + 3];
            re[i] = a + e; re[i + 2] = a - e; re[i + 1] = b + v; re[i + 3] = b - v;
            im[i] = p + u; im[i + 2] = p - u; im[i + 1] = q - f; im[i + 3] = q + f;
        }
        for (int h = 4; h < n; h <<= 1)
        {
            const float *cc = c.data() + h, *ss = s.data() + h;
            for (int i = 0; i < n; i += h << 1)
            {
                float *r0 = re + i, *r1 = r0 + h, *i0 = im + i, *i1 = i0 + h;
                for (int k = 0; k < h; k += 4)
                {
                    const F4 w = F4::load (cc + k), z = F4::load (ss + k), a = F4::load (r1 + k), b = F4::load (i1 + k);
                    const F4 tr = a * w - b * z, ti = a * z + b * w, p = F4::load (r0 + k), q = F4::load (i0 + k);
                    (p + tr).store (r0 + k); (q + ti).store (i0 + k); (p - tr).store (r1 + k); (q - ti).store (i1 + k);
                }
            }
        }
    }
    int size() const { return n; }
private:
    int n = 0;
    std::vector<int> rev;
    std::vector<float> c, s;
};

//==============================================================================
// Lieux reels : le debut de reverberation mesure sur place (une eglise, une cage d'escalier),
// ramene a la frequence du DAW et decoupe en partitions : 32 echantillons au debut (aucun retard ajoute), plus longues ensuite.
struct Space
{
    int headParts = 0, tailParts = 0;
    float tRef = 1.0f;                                       // duree naturelle du lieu (s)
    std::vector<float> head, tail;                           // spectres : pour chaque partition, L re, L im, R re, R im
};

class SpaceBank
{
public:
    static constexpr int kHead = 2 * kFrame, kHeadBins = 36; // 33 raies, arrondi a 4
    int block = 256, tailBins = 260;
    Fft fftHead, fftTail;

    void prepare (float fs)
    {
        if (std::fabs (fs - rate) < 0.01f) return;            // deja pret pour cette frequence
        rate = fs;
        block = fs > 120000.0f ? 1024 : (fs > 60000.0f ? 512 : 256);
        tailBins = block + 4;
        fftHead.prepare (kHead); fftTail.prepare (2 * block);
        maxTail = 0;
        for (int i = 0; i < realspaces::count; ++i)
        {
            const realspaces::Data& d = realspaces::data (i);
            Space& s = space[i];
            const int n = (int) std::ceil ((double) d.length * fs / 48000.0);
            std::vector<float> h[2];
            for (int c = 0; c < 2; ++c) h[c] = resample (c == 0 ? d.left : d.right, d.length, n, fs, d.scale);
            s.tRef = d.t60;
            const int headLen = 2 * block;
            s.headParts = std::min (headLen, n + kFrame - 1) / kFrame;
            s.tailParts = std::max (0, (n - headLen + block - 1) / block);
            maxTail = std::max (maxTail, s.tailParts);
            s.head = spectra (fftHead, h, 0, kFrame, s.headParts, kHeadBins);
            s.tail = spectra (fftTail, h, headLen, block, s.tailParts, tailBins);
        }
    }
    int maxTailParts() const { return maxTail; }
    int headPartsMax() const { return 2 * block / kFrame; }
    const Space& get (int i) const { return space[i]; }

    // deux signaux reels en une seule transformee
    static void split (const float* zr, const float* zi, int n, float* o, int bins)
    {
        float *lr = o, *li = o + bins, *rr = o + 2 * bins, *ri = o + 3 * bins;
        for (int k = 0; k <= n / 2; ++k)
        {
            const int m = (n - k) & (n - 1);
            lr[k] = 0.5f * (zr[k] + zr[m]); li[k] = 0.5f * (zi[k] - zi[m]);
            rr[k] = 0.5f * (zi[k] + zi[m]); ri[k] = 0.5f * (zr[m] - zr[k]);
        }
        for (int k = n / 2 + 1; k < bins; ++k) lr[k] = li[k] = rr[k] = ri[k] = 0.0f;
    }
    static void join (const float* y, int bins, int n, float* zr, float* zi)
    {
        const float *lr = y, *li = y + bins, *rr = y + 2 * bins, *ri = y + 3 * bins;
        for (int k = 0; k <= n / 2; ++k)
        {
            const int m = (n - k) & (n - 1);
            const float a = lr[k], b = li[k], c = rr[k], d = ri[k];
            zr[k] = a - d; zi[k] = b + c;
            if (m != k) { zr[m] = a + d; zi[m] = c - b; }
        }
    }

private:
    static std::vector<float> resample (const int16_t* x, int len, int n, float fs, float scale)
    {
        std::vector<float> y ((size_t) n, 0.0f);
        if (std::fabs (fs - 48000.0f) < 0.5f) { for (int i = 0; i < std::min (n, len); ++i) y[(size_t) i] = (float) x[i] * scale; return y; }
        const double r = 48000.0 / (double) fs, fc = std::min (1.0, 1.0 / r) * 0.985, half = 48.0 / fc, beta = 9.0;
        auto bessel = [] (double v) { double s = 1.0, t = 1.0; for (int k = 1; k < 40; ++k) { t *= (v / (2.0 * k)) * (v / (2.0 * k)); s += t; if (t < 1.0e-12 * s) break; } return s; };
        const double i0 = bessel (beta);
        // fenetre x sinus cardinal, tabulee (256 points par echantillon)
        const int res = 256, tn = (int) (half * res) + 3;
        std::vector<double> tab ((size_t) tn);
        for (int i = 0; i < tn; ++i)
        {
            const double t = (double) i / res, q = t / half, a = 3.14159265358979323846 * fc * t;
            tab[(size_t) i] = q >= 1.0 ? 0.0 : fc * (i == 0 ? 1.0 : std::sin (a) / a) * bessel (beta * std::sqrt (1.0 - q * q)) / i0;
        }
        for (int i = 0; i < n; ++i)
        {
            const double t = i * r;
            const int a = std::max (0, (int) std::ceil (t - half)), b = std::min (len - 1, (int) std::floor (t + half));
            double acc = 0.0;
            for (int k = a; k <= b; ++k)
            {
                const double u = std::fabs (t - k) * res; const int j = (int) u; const double f = u - j;
                if (j + 1 < tn) acc += x[k] * (tab[(size_t) j] + f * (tab[(size_t) j + 1] - tab[(size_t) j]));
            }
            y[(size_t) i] = (float) (acc * r * scale);
        }
        return y;
    }
    static std::vector<float> spectra (const Fft& f, const std::vector<float> (&h)[2], int from, int step, int parts, int bins)
    {
        const int n = f.size(), len = (int) h[0].size();
        std::vector<float> out ((size_t) (parts * 4 * bins + 4), 0.0f), re ((size_t) n), im ((size_t) n);
        for (int p = 0; p < parts; ++p)
        {
            std::fill (re.begin(), re.end(), 0.0f); std::fill (im.begin(), im.end(), 0.0f);
            for (int k = 0; k < step; ++k) { const int j = from + p * step + k; if (j < len) { re[(size_t) k] = h[0][(size_t) j] / (float) n; im[(size_t) k] = h[1][(size_t) j] / (float) n; } }
            f.run (re.data(), im.data());
            split (re.data(), im.data(), n, out.data() + p * 4 * bins, bins);
        }
        return out;
    }
    Space space[realspaces::count];
    float rate = 0.0f;
    int maxTail = 0;
};

// Convolution d'une voix avec un lieu. Le travail des longues partitions est reparti sur toutes les trames.
class SpaceField
{
public:
    static int memoryFor (const SpaceBank& b) { return b.headPartsMax() * 4 * SpaceBank::kHeadBins + (b.maxTailParts() + 1) * 4 * b.tailBins + 8 * b.tailBins + 4 * b.block + 2 * b.block + 64; }
    float* attach (float* mem, const SpaceBank* b)
    {
        bank = b; float* p = mem;
        hx = p; p += b->headPartsMax() * 4 * SpaceBank::kHeadBins;
        tx = p; p += (b->maxTailParts() + 1) * 4 * b->tailBins;
        acc = p; p += 8 * b->tailBins;
        hist = p; p += 4 * b->block;
        out = p; p += 2 * b->block;
        zr.assign ((size_t) (2 * b->block), 0.0f); zi.assign ((size_t) (2 * b->block), 0.0f);
        gain.assign ((size_t) (b->headPartsMax() + b->maxTailParts() + 1), 1.0f); gA = gB = gH = gain;
        return mem + memoryFor (*b);
    }
    void configure (int which)                               // la memoire est deja a zero
    {
        sp = &bank->get (which); hPos = tPos = 0; fr = 0; fading = moved = false; first = true;
        std::memset (prev, 0, sizeof (prev));
    }
    // DECAY : l'enveloppe du lieu se resserre ou s'allonge avec la queue
    void setDecay (float t60, float fs)
    {
        const float a = -3.0f * (1.0f / std::max (0.05f, t60) - 1.0f / sp->tRef);
        const int nh = sp->headParts, h0 = bank->headPartsMax();
        for (int p = 0; p < nh; ++p) gain[(size_t) p] = std::pow (10.0f, a * ((float) p + 0.5f) * (float) kFrame / fs);
        for (int p = 0; p < sp->tailParts; ++p) gain[(size_t) (h0 + p)] = std::pow (10.0f, a * (2.0f + (float) p + 0.5f) * (float) bank->block / fs);
        if (first) { gA = gB = gH = gain; first = false; } else moved = true;
    }
    void process (const float* inL, const float* inR, float* outL, float* outR)
    {
        const int B = bank->block, F = B / kFrame, tb = bank->tailBins, h0 = bank->headPartsMax();
        alignas (16) float r[64], i[64], in[2][kFrame];
        for (int k = 0; k < kFrame; k += 4)                       // un quart de l'autre cote, comme dans un vrai lieu
        {
            const F4 a = F4::load (inL + k), b = F4::load (inR + k), d = (b - a) * F4 (0.25f);
            (a + d).store (in[0] + k); (b - d).store (in[1] + k);
        }
        // debut : partitions d'une trame
        std::memcpy (r, prev[0], sizeof (prev[0])); std::memcpy (r + kFrame, in[0], sizeof (in[0]));
        std::memcpy (i, prev[1], sizeof (prev[1])); std::memcpy (i + kFrame, in[1], sizeof (in[1]));
        std::memcpy (prev, in, sizeof (prev));
        bank->fftHead.run (r, i);
        const int nh = sp->headParts, hs = 4 * SpaceBank::kHeadBins;
        SpaceBank::split (r, i, 64, hx + hPos * hs, SpaceBank::kHeadBins);
        alignas (16) float y[4 * SpaceBank::kHeadBins]; std::memset (y, 0, sizeof (y));
        for (int p = 0; p < nh; ++p) { int q = hPos - p; if (q < 0) q += nh; mac (y, hx + q * hs, sp->head.data() + p * hs, SpaceBank::kHeadBins, gain[(size_t) p]); }
        SpaceBank::join (y, SpaceBank::kHeadBins, 64, r, i);
        bank->fftHead.run (i, r);                                  // sens inverse
        std::memcpy (outL, r + kFrame, sizeof (float) * kFrame); std::memcpy (outR, i + kFrame, sizeof (float) * kFrame);
        if (moved)                                                  // DECAY en mouvement : fondu entre l'ancienne enveloppe et la nouvelle
        {
            std::memset (y, 0, sizeof (y));
            for (int p = 0; p < nh; ++p) { int q = hPos - p; if (q < 0) q += nh; mac (y, hx + q * hs, sp->head.data() + p * hs, SpaceBank::kHeadBins, gH[(size_t) p]); }
            SpaceBank::join (y, SpaceBank::kHeadBins, 64, r, i);
            bank->fftHead.run (i, r);
            for (int k = 0; k < kFrame; ++k) { const float m = ((float) k + 0.5f) * (1.0f / (float) kFrame); outL[k] = r[kFrame + k] + m * (outL[k] - r[kFrame + k]); outR[k] = i[kFrame + k] + m * (outR[k] - i[kFrame + k]); }
            for (int p = 0; p < nh; ++p) gH[(size_t) p] = gain[(size_t) p];
            moved = false;
        }
        if (++hPos >= nh) hPos = 0;

        // suite : partitions longues
        const int P = sp->tailParts;
        if (P > 0)
        {
            const int ts = 4 * tb;
            if (fr == 0)
            {
                std::memcpy (zr.data(), hist, sizeof (float) * (size_t) (2 * B)); std::memcpy (zi.data(), hist + 2 * B, sizeof (float) * (size_t) (2 * B));
                bank->fftTail.run (zr.data(), zi.data());
                SpaceBank::split (zr.data(), zi.data(), 2 * B, tx + tPos * ts, tb);
                cur = tPos; if (++tPos >= P) tPos = 0;
                std::memmove (hist, hist + B, sizeof (float) * (size_t) B); std::memmove (hist + 2 * B, hist + 3 * B, sizeof (float) * (size_t) B);
                std::memset (acc, 0, sizeof (float) * (size_t) (2 * ts));
                gA = gB; gB = gain; fading = false;
                for (int p = 0; p < P; ++p) if (std::fabs (gA[(size_t) (h0 + p)] - gB[(size_t) (h0 + p)]) > 1.0e-4f * gB[(size_t) (h0 + p)]) { fading = true; break; }
            }
            for (int k = 0; k < kFrame; ++k) { outL[k] += out[fr * kFrame + k]; outR[k] += out[B + fr * kFrame + k]; }
            std::memcpy (hist + B + fr * kFrame, in[0], sizeof (in[0])); std::memcpy (hist + 3 * B + fr * kFrame, in[1], sizeof (in[1]));
            for (int p = fr * P / F; p < (fr + 1) * P / F; ++p)
            {
                int q = cur - p; if (q < 0) q += P;
                mac (acc, tx + q * ts, sp->tail.data() + p * ts, tb, gB[(size_t) (h0 + p)]);
                if (fading) mac (acc + ts, tx + q * ts, sp->tail.data() + p * ts, tb, gA[(size_t) (h0 + p)]);
            }
            if (++fr >= F)
            {
                fr = 0;
                inverse (acc, tb); std::memcpy (out, zr.data() + B, sizeof (float) * (size_t) B); std::memcpy (out + B, zi.data() + B, sizeof (float) * (size_t) B);
                if (fading)                                          // DECAY en mouvement : fondu entre l'ancienne enveloppe et la nouvelle
                {
                    inverse (acc + ts, tb);
                    for (int k = 0; k < B; ++k) { const float m = ((float) k + 0.5f) / (float) B; out[k] = zr[(size_t) (B + k)] + m * (out[k] - zr[(size_t) (B + k)]); out[B + k] = zi[(size_t) (B + k)] + m * (out[B + k] - zi[(size_t) (B + k)]); }
                }
            }
        }
    }
private:
    void inverse (const float* a, int bins) { SpaceBank::join (a, bins, bank->fftTail.size(), zr.data(), zi.data()); bank->fftTail.run (zi.data(), zr.data()); }
    static inline void mac (float* y, const float* x, const float* h, int bins, float g)
    {
        const F4 gg (g);
        for (int c = 0; c < 2; ++c)
        {
            float *yr = y + 2 * c * bins, *yi = yr + bins;
            const float *xr = x + 2 * c * bins, *xi = xr + bins, *hr = h + 2 * c * bins, *hi = hr + bins;
            for (int k = 0; k < bins; k += 4)
            {
                const F4 a = F4::load (xr + k), b = F4::load (xi + k), p = F4::load (hr + k), q = F4::load (hi + k);
                (F4::load (yr + k) + (a * p - b * q) * gg).store (yr + k);
                (F4::load (yi + k) + (a * q + b * p) * gg).store (yi + k);
            }
        }
    }
    const SpaceBank* bank = nullptr; const Space* sp = nullptr;
    float *hx = nullptr, *tx = nullptr, *acc = nullptr, *hist = nullptr, *out = nullptr;
    std::vector<float> zr, zi, gain, gA, gB, gH;
    float prev[2][kFrame] {};
    int hPos = 0, tPos = 0, cur = 0, fr = 0;
    bool fading = false, moved = false, first = true;
};

//==============================================================================
// Propagation dans une tole : les aigus arrivent avant les graves (attaque « metal » d'une plaque).
class PlateDispersion
{
public:
    static constexpr int M = 36;
    void configure (float fs)
    {
        // trois familles de cellules, retard ~ 1 / racine (frequence)
        static const float fc[3] = { 170.0f, 750.0f, 3000.0f };
        for (int i = 0; i < M; ++i)
        {
            const float f = fc[i < 6 ? 0 : (i < 17 ? 1 : 2)] * (1.0f + 0.13f * (float) ((i * 7) % 5 - 2));
            const float t = std::tan (kPi * std::min (f, 0.45f * fs) / fs);
            a[0][i] = (t - 1.0f) / (t + 1.0f);
            const float t2 = std::tan (kPi * std::min (f * (i & 1 ? 1.09f : 0.93f), 0.45f * fs) / fs);
            a[1][i] = (t2 - 1.0f) / (t2 + 1.0f);
        }
        for (auto& c : s) for (auto& v : c) v = 0.0f;
    }
    void process (float* l, float* r)
    {
        for (int i = 0; i < M; ++i)
        {
            const float al = a[0][i], ar = a[1][i];
            float sl = s[0][i], sr = s[1][i];
            for (int k = 0; k < kFrame; ++k)
            {
                const float xl = l[k], xr = r[k];
                const float yl = al * xl + sl, yr = ar * xr + sr;
                sl = xl - al * yl; sr = xr - ar * yr;
                l[k] = yl; r[k] = yr;
            }
            s[0][i] = sl; s[1][i] = sr;
        }
    }
private:
    float a[2][M] {}, s[2][M] {};
};

//==============================================================================
// Bac a ressorts : 6 ressorts (3 a gauche, 3 a droite). Dans chacun, les graves arrivent d'abord et les frequences
// proches de la coupure trainent derriere : c'est le « boing ». Chaine de cellules dispersives calculee par 4 echantillons.
class SpringTank
{
public:
    static constexpr int J = 6, MaxM = 96, P = 64;
    static int memoryFor (float fs) { return J * (Ring::sizeFor ((int) (0.06f * fs)) + Ring::kGuard + 72); }
    float* attach (float* mem, float sampleRate)
    {
        fs = sampleRate;
        const int n = Ring::sizeFor ((int) (0.06f * fs));
        for (int j = 0; j < J; ++j) { ring[j].attach (mem + j * (n + Ring::kGuard + 72), n); ap1[j].prepare (0.006f, fs); ap2[j].prepare (0.006f, fs); }
        return mem + memoryFor (fs);
    }
    void configure (float cutoffHz, float coef, int cells, const float* delaysMs)
    {
        M = std::min (cells, (int) MaxM); a = coef;
        for (int j = 0; j < J; ++j)
        {
            const float fcj = cutoffHz * (1.0f + 0.035f * (float) ((j * 3) % 4 - 1));
            K[j] = std::max (4, std::min (P - 8, (int) std::lround (fs / (2.0f * fcj))));
            fc[j] = fs / (2.0f * (float) K[j]);
            len[j] = delaysMs[j] * 0.001f * fs;
            for (int s = 0; s < 3; ++s) { lp[j][s].clear(); lp[j][s].set (fc[j] * 0.93f, fs, s == 0 ? 0.5177f : (s == 1 ? 0.7071f : 1.9319f)); }
            hp[j].clear(); hp[j].set (62.0f, fs, 0.6f);
            for (int s = 0; s < MaxM; ++s) for (int k = 0; k < P + 4; ++k) xh[j][s][k] = yh[j][s][k] = 0.0f;
            ph[j] = 0.13f + 0.21f * (float) j; ph2[j] = 0.4f + 0.17f * (float) j; off[j] = 4.0f; init = false;
            ap1[j].clear ((0.00173f + 0.00021f * (float) j) * fs); ap2[j].clear ((0.00411f - 0.00037f * (float) j) * fs);
        }
        pos = 0;
    }
    void setDecay (float t60)
    {
        for (int j = 0; j < J; ++j)
        {
            const float loop = (len[j] + (float) (M * K[j]) * (1.0f - a) / (1.0f + a) + (float) (ap1[j].delay() + ap2[j].delay())) / fs;
            fb[j] = std::min (0.97f, std::pow (10.0f, -3.0f * loop / std::max (0.1f, t60)));
        }
    }
    // in : une excitation par ressort ; out : les ressorts
    void process (const float (*in)[kFrame], float (*out)[kFrame], int w)
    {
        alignas (16) float back[J][kFrame];
        for (int j = 0; j < J; ++j)
        {
            ph[j] += 0.41f * (1.0f + 0.17f * (float) j) * (float) kFrame / fs; if (ph[j] >= 1.0f) ph[j] -= 1.0f;
            ph2[j] += 1.27f * (1.0f - 0.11f * (float) j) * (float) kFrame / fs; if (ph2[j] >= 1.0f) ph2[j] -= 1.0f;
            const float next = 1.0f + 0.00042f * fs * (1.0f + 0.7f * LateField::sinTurn (ph[j]) + 0.3f * LateField::sinTurn (ph2[j]));
            if (! init) off[j] = next;
            LateField::readFrame (ring[j], w, (int) len[j], off[j], (next - off[j]) / (float) kFrame, back[j]);
            off[j] = next;
        }
        init = true;

        for (int k = 0; k < kFrame; k += 4)
        {
            F4 v[J];
            for (int j = 0; j < J; ++j) v[j] = F4::load (in[j] + k) - F4 (fb[j]) * F4::load (back[j] + k);
            const F4 ca (a);
            for (int s = 0; s < M; ++s)
                for (int j = 0; j < J; ++j)
                {
                    float* xs = xh[j][s]; float* ys = yh[j][s];
                    const int r = (pos - K[j]) & (P - 1);
                    const F4 x = v[j];
                    const F4 y = F4::load (xs + r) + ca * (x - F4::load (ys + r));
                    x.store (xs + pos); y.store (ys + pos);
                    if (pos == 0) { x.store (xs + P); y.store (ys + P); }
                    v[j] = y;
                }
            for (int j = 0; j < J; ++j) v[j].store (out[j] + k);
            pos = (pos + 4) & (P - 1);
        }

        for (int j = 0; j < J; ++j)
        {
            alignas (16) float t[kFrame];
            for (int k = 0; k < kFrame; ++k)
            {
                float y = out[j][k];
                y = lp[j][2].lowpass (lp[j][1].lowpass (lp[j][0].lowpass (y)));
                y = hp[j].highpass (y);
                out[j][k] = y;
                t[k] = ap2[j].process (ap1[j].process (y, 0.32f), 0.26f);          // irregularites du fil : le rebond se brouille peu a peu
            }
            ring[j].writeFrame (w & ring[j].mask, t);
        }
    }
private:
    float fs = 48000.0f, a = 0.6f;
    int M = 80, pos = 0;
    int K[J] {};
    float fc[J] {}, len[J] {}, fb[J] {}, ph[J] {}, ph2[J] {}, off[J] {};
    bool init = false;
    Ring ring[J];
    Svf lp[J][3], hp[J];
    Smear ap1[J], ap2[J];
    alignas (16) float xh[J][MaxM][P + 4] {}, yh[J][MaxM][P + 4] {};
};

//==============================================================================
// Octave superieure polyphonique : banc de filtres serres, phase doublee dans chaque bande.
// Pas de decoupage en grains, donc ni battement ni metal dans la queue.
class OctaveUp
{
public:
    static constexpr int B = 64;
    void configure (float hostRate)
    {
        D = std::max (1, (int) std::lround (hostRate / 16000.0f));
        fs = hostRate; fr = fs / (float) D;
        static const float q[4] = { 0.5098f, 0.6013f, 0.9000f, 2.5629f };
        for (int s = 0; s < 4; ++s) { dn[s].clear(); up[s].clear(); dn[s].set (0.30f * fr, fs, q[s]); up[s].set (0.43f * fr, fs, q[s]); }
        const float eLo = erbs (66.0f), eHi = erbs (0.235f * fr);
        float theta = 0.0f, prev = 0.0f;
        for (int i = 0; i < B; ++i)
        {
            const float f = invErbs (eLo + (eHi - eLo) * (float) i / (float) (B - 1));
            const float rad = std::exp (-kTwoPi * 0.326f * 24.7f * (4.37f * f * 0.001f + 1.0f) / fr), th = kTwoPi * f / fr;
            pr[i] = rad * std::cos (th); pi[i] = rad * std::sin (th); g[i] = (1.0f - rad) * (1.0f - rad);
            r1[i] = i1[i] = r2[i] = i2[i] = 0.0f;
            // rotation fixe de chaque bande : deux bandes voisines s'ajoutent toujours en phase
            if (i > 0) { const float fm = std::sqrt (f * prev); theta += 2.0f * (phaseAt (i - 1, fm) - phaseAt (i, fm)); }
            cr[i] = std::cos (theta); ci[i] = -2.0f * std::sin (theta);
            prev = f;
        }
        float sum = 0.0f;                                     // une note tenue ressort au meme niveau, une octave plus haut
        for (int i = 0; i < B; ++i) { float re, im; response (i, 440.0f, re, im); sum += std::sqrt (re * re + im * im); }
        norm = 4.0f / sum;
        count = 0;
    }
    void process (float* x)
    {
        for (int k = 0; k < kFrame; ++k)
        {
            float v = x[k];
            for (int s = 0; s < 4; ++s) v = dn[s].lowpass (v);
            float y = 0.0f;
            if (++count >= D) { count = 0; y = tick (v) * (float) D; }
            for (int s = 0; s < 4; ++s) y = up[s].lowpass (y);
            x[k] = y;
        }
    }
private:
    static float erbs (float f)    { return 21.4f * std::log10 (1.0f + 0.00437f * f); }
    static float invErbs (float e) { return (std::pow (10.0f, e / 21.4f) - 1.0f) / 0.00437f; }
    void response (int i, float f, float& re, float& im) const
    {
        // g / (1 - p z^-1)^2
        const float w = kTwoPi * f / fr, c = std::cos (w), s = -std::sin (w);
        const float a = 1.0f - (pr[i] * c - pi[i] * s), b = -(pr[i] * s + pi[i] * c);
        const float sr = a * a - b * b, si = 2.0f * a * b, d = g[i] / (sr * sr + si * si);
        re = sr * d; im = -si * d;
    }
    float phaseAt (int i, float f) const { float re, im; response (i, f, re, im); return std::atan2 (im, re); }
    inline float tick (float x)
    {
        F4 acc (0.0f);
        const F4 in (x);
        for (int i = 0; i < B; i += 4)
        {
            const F4 a = F4::load (pr + i), b = F4::load (pi + i);
            const F4 u = F4::load (r1 + i), v = F4::load (i1 + i), p = F4::load (r2 + i), q = F4::load (i2 + i);
            const F4 nu = a * u - b * v + in * F4::load (g + i), nv = a * v + b * u;
            const F4 np = a * p - b * q + nu, nq = a * q + b * p + nv;
            nu.store (r1 + i); nv.store (i1 + i); np.store (r2 + i); nq.store (i2 + i);
            const F4 p2 = np * np, q2 = nq * nq;
            acc = acc + ((p2 - q2) * F4::load (cr + i) + np * nq * F4::load (ci + i)) * rsqrt (p2 + q2 + F4 (1.0e-18f));
        }
        alignas (16) float t[4]; acc.store (t);
        return (t[0] + t[1] + t[2] + t[3]) * norm;
    }
    float fs = 48000.0f, fr = 16000.0f, norm = 1.0f;
    int D = 3, count = 0;
    Svf dn[4], up[4];
    alignas (16) float pr[B] {}, pi[B] {}, g[B] {}, cr[B] {}, ci[B] {}, r1[B] {}, i1[B] {}, r2[B] {}, i2[B] {};
};

//==============================================================================
// Ligne a retard modulee, une voix (ensemble du mode MOD, ondulation du mode LOFI)
class ModTap
{
public:
    void prepare (float maxMs, float fs) { const int n = Ring::sizeFor ((int) (maxMs * 0.001f * fs) + 8); mem.assign ((size_t) (n + Ring::kGuard), 0.0f); r.attach (mem.data(), n); }
    void clear() { std::fill (mem.begin(), mem.end(), 0.0f); }
    void write (const float* x, int w) { r.writeFrame (w & r.mask, x); }
    Ring r;
private:
    std::vector<float> mem;
};

//==============================================================================
// CHURCH : la nef. Quatre diffuseurs en serie, puis huit longues lignes bouclees (80 a 172 ms) qui bougent tres lentement :
// la reverb se leve derriere la note, sur toute la largeur, et garde sa lumiere jusqu'au bout de la queue.
class NaveTank
{
public:
    static constexpr int N = 8, D = 4;
    static int lineSize (float sampleRate) { return Ring::sizeFor ((int) (4127.0f * kSize * sampleRate / 48000.0f + 0.0008f * sampleRate) + 16); }
    static int diffSize (float sampleRate) { return Ring::sizeFor ((int) (379.0f * kDiff * sampleRate / 48000.0f) + 8); }
    static int memoryFor (float sampleRate) { return N * (lineSize (sampleRate) + kPad) + D * (diffSize (sampleRate) + kPad); }

    void attach (float* mem, float sampleRate)
    {
        fs = sampleRate;
        static const float line[N] = { 1931, 2213, 2539, 2851, 3163, 3491, 3803, 4127 }, diff[D] = { 142, 107, 379, 277 };
        for (int i = 0; i < N; ++i) { ring[i].attach (mem, lineSize (fs)); mem += lineSize (fs) + kPad; const double l = (double) line[i] * kSize * fs / 48000.0; len[i] = (float) l; base[i] = (int) l - 1; rest[i] = (float) (l - base[i]); }
        for (int i = 0; i < D; ++i) { dRing[i].attach (mem, diffSize (fs)); mem += diffSize (fs) + kPad; dLen[i] = (int) std::lround (diff[i] * kDiff * fs / 48000.0f); }
    }
    void configure()                                         // la memoire est deja a zero
    {
        static const double mul[N] = { 1.0, 1.13, 0.87, 1.27, 0.79, 1.41, 0.93, 1.07 };
        for (int i = 0; i < N; ++i)
        {
            inc[i] = (double) kTwoPi * 0.3 * mul[i] / fs;
            ph[i] = 0.8 * i + inc[i] * (kFrame + 1);         // la trame compte deja pour 0,7 ms
            off[i] = offset (i); z[i] = 0.0f;
        }
        first = true;
    }
    // t60 : duree des graves (s) ; hf : duree tout en haut du spectre / duree des graves
    void setDecay (float t60, float hf)
    {
        for (int i = 0; i < N; ++i)
        {
            const float a = -3.0f * len[i] / (fs * t60), g0 = std::pow (10.0f, a), g1 = std::pow (10.0f, a / hf);
            pole[i] = (g0 - g1) / (g0 + g1); gain[i] = g0 * (1.0f - pole[i]);
        }
        if (first) { std::memcpy (g, gain, sizeof (g)); std::memcpy (q, pole, sizeof (q)); first = false; }
    }
    void process (const float* in, float* outL, float* outR, int w)
    {
        alignas (32) float x[kFrame], v[N][kFrame];
        std::memcpy (x, in, sizeof (x));
        for (int s = 0; s < D; ++s)
        {
            Ring& r = dRing[s]; const int ww = w & r.mask;
            alignas (16) float u[kFrame];
            for (int k = 0; k < kFrame; ++k) { const float d = r.at (ww + k - dLen[s]); u[k] = x[k] + 0.75f * d; x[k] = d - 0.75f * u[k]; }
            r.writeFrame (ww, u);
        }
        constexpr float step = 1.0f / (float) kFrame;
        for (int i = 0; i < N; ++i)
        {
            ph[i] += inc[i] * kFrame; if (ph[i] > (double) kTwoPi) ph[i] -= (double) kTwoPi;
            const float next = offset (i);
            LateField::readFrame (ring[i], w, base[i], off[i], (next - off[i]) * step, v[i]);
            off[i] = next;
            const float dg = (gain[i] - g[i]) * step, dq = (pole[i] - q[i]) * step;
            float a = g[i], b = q[i], y = z[i];
            for (int k = 0; k < kFrame; ++k) { a += dg; b += dq; y = a * v[i][k] + b * y; v[i][k] = y; }
            z[i] = y; g[i] = gain[i]; q[i] = pole[i];
        }
        for (int k = 0; k < kFrame; ++k)
        {
            const float a = v[0][k] - v[3][k] + v[4][k] - v[7][k], b = v[1][k] - v[2][k] + v[5][k] - v[6][k];
            outL[k] = 0.35f * (a - b); outR[k] = 0.35f * (a + b);
        }
        hadamardFrame<N> (v);
        static const float sign[N] = { 0.5f, -0.5f, 0.5f, 0.5f, -0.5f, 0.5f, -0.5f, -0.5f };
        for (int i = 0; i < N; ++i)
        {
            for (int k = 0; k < kFrame; ++k) v[i][k] += sign[i] * x[k];
            ring[i].writeFrame (w & ring[i].mask, v[i]);
        }
    }
private:
    static constexpr float kSize = 2.0f, kDiff = 1.8f;
    static constexpr int kPad = Ring::kGuard + 72;
    float offset (int i) const { return rest[i] + 0.00035f * fs * (1.0f + (float) std::sin (ph[i])); }
    float fs = 48000.0f;
    Ring ring[N], dRing[D];
    int base[N] {}, dLen[D] {};
    float len[N] {}, rest[N] {}, off[N] {}, z[N] {}, gain[N] {}, pole[N] {}, g[N] {}, q[N] {};
    double ph[N] {}, inc[N] {};
    bool first = true;
};

//==============================================================================
enum class Mode : int { Room = 0, Hall, Spring, Plate, Church, Lofi, Mod, Shimmer, Count };

inline const char* modeName (int m)
{
    static const char* names[] = { "ROOM", "HALL", "SPRING", "PLATE", "CHURCH", "LOFI", "MOD", "SHIMMER" };
    return names[std::clamp (m, 0, 7)];
}

struct Params
{
    float decay = 0.5f;       // 0..1
    float tone = 0.5f;        // 0..1
    float level = 0.5f;       // 0..1
    int   mode = 1;           // 0..7
    bool  preLong = false;    // mini-switch pre-delai
    float expression = 0.0f;  // 0..1 (pedale d'expression)
    bool  on = true;          // footswitch
    bool  spillover = true;   // queues conservees a la coupure
};

struct ModeSpec { float preShortMs, preLongMs, tMin, tMax; };

inline const ModeSpec& modeSpec (int m)
{
    static const ModeSpec specs[8] = {
        //  pre S  pre L   Tmin  Tmax
        {   2.0f,  40.0f, 0.25f,  2.2f }, // Room
        {  10.0f,  80.0f, 0.80f,  6.0f }, // Hall
        {   0.0f,  50.0f, 0.60f,  4.5f }, // Spring
        {   5.0f,  70.0f, 0.60f,  7.0f }, // Plate
        {  25.0f, 120.0f, 2.50f, 12.0f }, // Church
        {   8.0f,  60.0f, 0.60f,  6.0f }, // Lofi
        {  12.0f,  80.0f, 0.80f,  8.0f }, // Mod
        {  15.0f,  90.0f, 1.50f, 15.0f }, // Shimmer
    };
    return specs[std::clamp (m, 0, 7)];
}

// Caractere sonore de chaque mode
struct ModeTuning
{
    float lineMin, lineMax; uint32_t seed;               // longueurs des lignes (ms)
    float diff[4];                                       // etages de diffusion (ms)
    float dbEr, dbMid, dbDiff, dbLate;                   // reflexions, attaque, montee, queue
    int   er; float erScale, erDamp;
    float low, fLow;                                     // duree des graves / medium
    float hiDark, hiBright, fHigh;                       // duree des aigus / medium (TONE 0 -> 1)
    float airDark, airBright, fAir;                      // duree de l'air / medium
    float modMs, modHz;                                  // mouvement lent des lignes
    float hpHz, bellHz, bellQ, bellDb, shelfHz, shelfDb; // couleur
    float toneLo, toneHi;                                // coupure de TONE (Hz)
    float gainDb, comp;                                  // niveau, compensation du niveau avec DECAY
    int   real = -1; float dbReal = -90.0f;              // lieu reel (debut de reverberation), niveau
    float tHi = 0.0f, tAir = 0.0f;                       // absorption propre aux aigus et a l'air (s) : la meme quelle que soit la duree
    float lowRise = 0.0f;                                // les graves s'allongent avec la duree (plaque)
};

inline const ModeTuning& modeTuning (int m)
{
    static const ModeTuning t[8] = {
        // lignes (ms), germe, { diffusion (ms) }, reflexions, attaque, montee, queue (dB), motif, echelle, coupure des reflexions, grave, f grave,
        // aigu TONE 0, aigu TONE 1, f aigu, air TONE 0, air TONE 1, f air, mouvement (ms, Hz), passe-haut, cloche (Hz, Q, dB), plateau (Hz, dB), TONE 0, TONE 1 (Hz), niveau (dB), compensation,
        // lieu reel (0 eglise, 1 cage d'escalier), son niveau (dB), absorption des aigus et de l'air (s), graves qui s'allongent
        {  7.5f,  74.0f, 24, {  2.3f,  6.1f, 15.7f,  38.0f },  -3.0f,  -6.0f, -3.0f, 0.0f, 0, 1.0f, 6500.0f, 0.90f, 250.0f, 0.50f, 2.00f, 1800.0f, 0.50f, 2.00f, 13600.0f, 0.28f, 0.70f,  85.0f, 320.0f, 0.8f, -2.0f, 5000.0f, -1.2f, 2500.0f, 18000.0f, -5.0f,  0.08f,  1,   1.5f, 30.0f,  0.50f }, // Room
        { 27.0f, 110.0f,  8, {  7.0f, 17.0f, 33.0f,  58.0f }, -10.0f, -11.0f, -1.5f, 0.0f, 1, 1.0f, 5200.0f, 1.03f, 250.0f, 0.50f, 2.00f, 5200.0f, 0.50f, 2.00f, 15000.0f, 0.32f, 0.45f,  85.0f, 300.0f, 0.7f, -2.0f, 9000.0f,  0.0f, 2550.0f, 18000.0f, -3.9f,  0.05f,  0,   0.0f, 2.32f, 0.383f }, // Hall
        { 10.0f,  40.0f, 31, {  1.0f,  2.0f,  4.0f,   8.0f },   0.0f,   0.0f,  0.0f, 0.0f, 0, 1.0f, 5000.0f, 1.00f, 200.0f, 0.50f, 0.90f, 3500.0f, 0.30f, 0.60f,  9000.0f, 0.10f, 0.50f, 105.0f, 420.0f, 0.8f, -0.5f, 2600.0f,  0.0f, 1500.0f,  9000.0f, -5.1f,  0.05f }, // Spring
        { 20.0f, 112.0f,  3, {  1.9f,  5.9f, 10.3f,  27.5f }, -60.0f,  -7.0f, -2.1f, 0.0f, 0, 1.0f, 9000.0f, 1.03f, 250.0f, 0.50f, 2.00f, 2870.0f, 0.50f, 2.00f, 15000.0f, 0.28f, 0.55f, 100.0f, 350.0f, 0.7f, -2.0f, 8000.0f,  1.5f, 2700.0f, 19000.0f, -2.9f, -0.04f, -1, -90.0f, 2.68f, 0.389f, 0.25f }, // Plate
        { 80.0f, 172.0f,  0, {  4.5f,  6.0f, 11.6f,  15.9f },   0.0f,   0.0f,  0.0f, 0.0f, 0, 1.0f, 4000.0f, 1.00f, 200.0f, 0.18f, 0.60f, 3500.0f, 0.18f, 0.60f,  9000.0f, 0.35f, 0.30f,  70.0f, 280.0f, 0.7f,  0.0f, 9000.0f,  0.0f, 1400.0f, 16800.0f, 3.287f, 0.0f }, // Church (NaveTank : seuls le passe-haut, TONE, la duree des aigus et le niveau servent)
        { 17.0f,  75.0f, 23, {  5.0f, 11.0f, 23.0f,  41.0f },  -6.0f,  -6.0f,  0.0f, 0.0f, 0, 1.4f, 3000.0f, 0.95f, 250.0f, 0.45f, 0.85f, 3000.0f, 0.30f, 0.60f,  7000.0f, 0.90f, 0.70f, 180.0f, 700.0f, 0.6f,  1.5f, 6000.0f,  0.0f, 2000.0f,  9000.0f, -2.3f,  0.05f }, // Lofi
        { 27.0f, 112.0f, 14, {  7.0f, 16.0f, 31.0f,  52.0f }, -10.0f,  -9.0f,  0.0f, 0.0f, 1, 0.9f, 5200.0f, 1.02f, 200.0f, 0.42f, 0.88f, 4200.0f, 0.18f, 0.52f, 10000.0f, 0.75f, 0.62f,  95.0f, 300.0f, 0.7f, -2.0f, 9000.0f,  0.5f, 2550.0f, 18000.0f, -3.7f,  0.05f }, // Mod
        { 38.0f, 140.0f,  1, {  9.0f, 21.0f, 43.0f,  79.0f }, -60.0f, -14.0f,  0.0f, 0.0f, 1, 1.0f, 5200.0f, 0.95f, 220.0f, 0.42f, 0.88f, 4500.0f, 0.18f, 0.50f, 10500.0f, 0.55f, 0.40f, 110.0f, 300.0f, 0.7f, -2.0f, 9000.0f,  1.0f, 2700.0f, 18000.0f, -5.9f,  0.05f }, // Shimmer
    };
    return t[std::clamp (m, 0, 7)];
}

//==============================================================================
// Une voix = un mode complet (entree stereo -> reverb stereo). Le moteur en possede deux : quand on change de mode,
// l'ancienne finit de resonner pendant que la nouvelle demarre.
class Voice
{
public:
    void prepare (float sampleRate, const SpaceBank& bank)
    {
        fs = sampleRate;
        const int space = std::max (Diffuser::memoryFor (fs) + LateField::memoryFor (fs, 166.0f), NaveTank::memoryFor (fs));      // jamais les deux a la fois
        const size_t n = (size_t) (space + EarlyReflections::memoryFor (fs) + SpringTank::memoryFor (fs) + SpaceField::memoryFor (bank));
        mem.assign (n + 32, 0.0f);
        float* p = mem.data();
        p += (16 - ((reinterpret_cast<uintptr_t> (p) / sizeof (float)) & 15)) & 15;
        nave.attach (p, fs);
        late.attach (diffuser.attach (p, fs), fs, 166.0f);
        p = er.attach (p + space, fs);
        p = spring.attach (p, fs);
        p += (16 - ((reinterpret_cast<uintptr_t> (p) / sizeof (float)) & 15)) & 15;
        field.attach (p, &bank);
        for (auto& t : ens) t.prepare (30.0f, fs);
        for (auto& c : splash) for (auto& q : c) q.prepare (0.026f, fs);
        cleanPos = mem.size(); awake = false;
    }

    // effacement : complet tout de suite, ou reparti sur plusieurs trames pendant le sommeil
    bool isClean() const { return cleanPos >= mem.size(); }
    void cleanSome (size_t maxFloats)
    {
        const size_t n = std::min (maxFloats, mem.size() - cleanPos);
        std::memset (mem.data() + cleanPos, 0, n * sizeof (float)); cleanPos += n;
    }

    void start (int newMode)
    {
        if (! isClean()) cleanSome (mem.size());
        cleanPos = 0;                                        // la memoire va etre utilisee : a effacer avant le prochain depart
        mode = newMode; awake = true; w = 0; quiet = 0;
        const auto& t = modeTuning (mode);
        if (mode == (int) Mode::Church)
        {
            nave.configure();
            for (int c = 0; c < 2; ++c) { hpIn[c].clear(); hpIn[c].set (t.hpHz, fs); tone[c].clear(); }
            real = false; lastDecay = lastTone = lastExpr = gainNow = -1.0f;
            return;
        }
        diffuser.configure (fs, t.diff, t.seed * 7u + 5u);
        late.configure (fs, t.lineMin, t.lineMax, t.modMs * 2.6f, t.seed);
        er.configure (t.er, t.erScale, t.erDamp);
        if (t.real >= 0) field.configure (t.real);
        if (mode == (int) Mode::Plate) disp.configure (fs);
        if (mode == (int) Mode::Spring) { static const float d[6] = { 29.3f, 36.1f, 43.4f, 31.2f, 38.3f, 41.6f }; spring.configure (4300.0f, 0.62f, 88, d); }
        if (mode == (int) Mode::Shimmer) octave.configure (fs);
        for (auto& e : ens) e.clear();
        for (int c = 0; c < 2; ++c)
        {
            hpIn[c].clear(); hpIn[c].set (t.hpHz, fs, 0.62f);
            bell[c].clear(); bell[c].setPeak (t.bellHz, fs, t.bellQ, t.bellDb);
            shelf[c].clear(); shelf[c].setHighShelf (t.shelfHz, fs, t.shelfDb);
            tone[c].clear();
            spHp[c][0].clear(); spHp[c][0].set (4300.0f, fs, 0.5412f); spHp[c][1].clear(); spHp[c][1].set (4300.0f, fs, 1.3066f);
            splash[c][0].clear ((c == 0 ? 0.0031f : 0.0037f) * fs); splash[c][1].clear ((c == 0 ? 0.0089f : 0.0097f) * fs); splash[c][2].clear ((c == 0 ? 0.0213f : 0.0233f) * fs);
            lofiIn[c].clear(); lofiIn[c].set (4300.0f, fs, 0.6f);
            lofiOut[c].clear(); lofiOut[c].set (5200.0f, fs, 0.6f);
            hold0[c] = hold1[c] = 0.0f;
        }
        shHp.clear(); shHp.set (130.0f, fs, 0.6f); shLp.clear();
        sideLow = 0.0f; sideK = 1.0f - std::exp (-kTwoPi * 140.0f / fs);
        std::memset (fbMono, 0, sizeof (fbMono));
        Rng r (t.seed + 1000u); for (float& s : signL) s = r.sign();
        for (float& s : signR) s = r.sign();
        for (int i = 0; i < 4; ++i) lfo[i] = 0.25f * (float) i;
        rs = Rng (99u); wowA = wowB = 0.0f; env = 0.0f; holdPh = 0.0f;
        lastDecay = lastTone = lastExpr = gainNow = -1.0f;
        real = t.real >= 0; gEr = dbToGain (real ? t.dbReal : t.dbEr); gMid = dbToGain (t.dbMid); gDiff = dbToGain (t.dbDiff); gLate = dbToGain (t.dbLate);
    }

    void sleep() { awake = false; cleanPos = 0; }

    // coefficients selon DECAY, TONE, EXPRESSION (deja lisses)
    void update (float decay, float toneK, float expr)
    {
        if (std::fabs (decay - lastDecay) < 1.0e-5f && std::fabs (toneK - lastTone) < 1.0e-5f && std::fabs (expr - lastExpr) < 1.0e-5f) return;
        lastDecay = decay; lastTone = toneK; lastExpr = expr;
        const auto& t = modeTuning (mode); const auto& s = modeSpec (mode);
        const float e = clampf (expr, 0.0f, 1.0f), k = clampf (toneK, 0.0f, 1.0f);
        float t60 = s.tMin * std::pow (s.tMax / s.tMin, clampf (decay, 0.0f, 1.0f));
        float mod = 1.0f; ensDepth = 1.0f; shimmer = 0.0f;
        switch ((Mode) mode)
        {
            case Mode::Church: case Mode::Lofi: t60 += e * (20.0f - t60); break;
            case Mode::Mod:     mod = 1.0f + 1.0f * e; ensDepth = 1.0f + 1.4f * e; t60 += e * (s.tMax * 1.6f - t60); break;
            case Mode::Shimmer: t60 += e * (20.0f - t60); break;
            case Mode::Room: case Mode::Hall: case Mode::Spring: case Mode::Plate: case Mode::Count: default: break;     // ici l'expression agit sur le niveau
        }
        if (mode == (int) Mode::Church)
        {
            nave.setDecay (t60, t.hiDark + (t.hiBright - t.hiDark) * k);
            gain = dbToGain (t.gainDb);
            for (auto& f : tone) f.set (t.toneLo * std::pow (t.toneHi / t.toneLo, k), fs);
            return;
        }
        const float hi = t.hiDark * std::pow (t.hiBright / t.hiDark, k), air = t.airDark * std::pow (t.airBright / t.airDark, k);
        // l'air d'une grande salle absorbe les aigus au meme rythme quelle que soit la duree : rapport plus faible quand la queue s'allonge
        const float ref = std::sqrt (s.tMin * s.tMax), stretch = std::pow (ref / t60, 0.35f);
        float tH, tA;
        if (t.tHi > 0.0f)                                      // lieux reels : les murs, puis l'air, qui eteint les aigus au meme rythme dans tous les lieux
        {
            const float u = std::pow (2.0f, 1.0f - 2.0f * k);
            tH = 1.0f / (1.0f / (t60 * std::min (1.0f, hi)) + u / t.tHi); tA = 1.0f / (1.0f / (t60 * std::min (1.0f, air)) + u / t.tAir);
        }
        else { const float hiR = std::min (1.0f, hi * stretch); tH = t60 * hiR; tA = t60 * std::min (0.9f * hiR + 0.05f, air * stretch); }
        const float lowR = t.low * clampf (1.0f + t.lowRise * std::log2 (t60 / 2.6f), 0.78f, 1.2f);
        late.setDecay ({ t60 * lowR, t60, tH, tA, t.fLow, t.fHigh, t.fAir });
        if (t.real >= 0) field.setDecay (t60, fs);
        late.setModulation (t.modMs * mod, t.modHz);
        if (mode == (int) Mode::Spring) spring.setDecay (t60);
        const float g = std::pow (10.0f, -3.0f * late.meanSeconds() / t60);
        if (mode == (int) Mode::Shimmer) shimmer = (0.55f + 0.30f * e) * 1.41421356f * std::sqrt (std::max (1.0e-4f, 1.0f - g * g)) / gLate;
        if (mode == (int) Mode::Shimmer) shLp.set (2600.0f + 4400.0f * k, fs, 0.5f);          // chaque octave de plus est plus douce que la precedente
        gain = dbToGain (t.gainDb) * std::pow (ref / t60, t.comp);
        const float fc = t.toneLo * std::pow (t.toneHi / t.toneLo, k);
        for (auto& f : tone) f.set (fc, fs, 0.62f);
    }

    // inL, inR : entree deja retardee ; outL, outR : reverb seule
    void process (const float* inL, const float* inR, float* outL, float* outR)
    {
        const int m = mode;
        float pin = 0.0f;
        for (int k = 0; k < kFrame; ++k) pin = std::max (pin, std::fabs (inL[k]) + std::fabs (inR[k]));
        if (pin < 1.0e-6f && silentFor (0.6f))                // rien a faire : le plugin ne consomme presque plus rien
        {
            std::memset (outL, 0, sizeof (float) * kFrame); std::memset (outR, 0, sizeof (float) * kFrame);
            return;
        }
        if (m == (int) Mode::Church) processNave (inL, inR, outL, outR);
        else processOther (inL, inR, outL, outR);
        w += kFrame; if (w >= (1 << 24)) w = 0;

        // endormissement : plus rien en entree ni en sortie depuis une demi-seconde
        float pk = pin;
        bool ok = true;
        for (int k = 0; k < kFrame; ++k) { const float a = std::fabs (outL[k]) + std::fabs (outR[k]); if (! (a < 1.0e6f)) ok = false; pk = std::max (pk, a); }
        quiet = pk < 1.0e-6f ? std::min (quiet + kFrame, 1 << 28) : 0;
        if (! ok) broken = true;
    }

    bool silentFor (float seconds) const { return (float) quiet > seconds * fs; }
    int  getMode() const { return mode; }
    bool awake = false, broken = false;

private:
    void processNave (const float* inL, const float* inR, float* outL, float* outR)
    {
        alignas (16) float x[kFrame];
        for (int k = 0; k < kFrame; ++k) x[k] = 0.5f * (inL[k] + inR[k]);
        nave.process (x, outL, outR, w);
        if (gainNow < 0.0f) gainNow = gain;
        const float dg = (gain - gainNow) * (1.0f / (float) kFrame);
        for (int k = 0; k < kFrame; ++k)
        {
            gainNow += dg;
            outL[k] = tone[0].lowpass (hpIn[0].highpass (outL[k])) * gainNow;
            outR[k] = tone[1].lowpass (hpIn[1].highpass (outR[k])) * gainNow;
        }
        gainNow = gain;
    }

    void processOther (const float* inL, const float* inR, float* outL, float* outR)
    {
        const int m = mode;
        alignas (32) float xl[kFrame], xr[kFrame];
        for (int k = 0; k < kFrame; ++k) { xl[k] = hpIn[0].highpass (inL[k]); xr[k] = hpIn[1].highpass (inR[k]); }

        if (m == (int) Mode::Spring) processSpring (xl, xr, outL, outR);
        else processSpace (xl, xr, outL, outR);

        if (gainNow < 0.0f) gainNow = gain;
        const float dg = (gain - gainNow) * (1.0f / (float) kFrame);
        for (int k = 0; k < kFrame; ++k)
        {
            gainNow += dg;
            outL[k] = tone[0].lowpass (shelf[0].process (bell[0].process (outL[k]))) * gainNow;
            outR[k] = tone[1].lowpass (shelf[1].process (bell[1].process (outR[k]))) * gainNow;
        }
        gainNow = gain;
        // les graves se recentrent sous 140 Hz : assise nette, reverb large au-dessus
        for (int k = 0; k < kFrame; ++k) { const float mid = 0.5f * (outL[k] + outR[k]); float side = 0.5f * (outL[k] - outR[k]); sideLow += sideK * (side - sideLow); side -= sideLow; outL[k] = mid + side; outR[k] = mid - side; }
    }

    void processSpace (float* xl, float* xr, float* outL, float* outR)
    {
        const int m = mode;
        if (m == (int) Mode::Lofi)
            for (int c = 0; c < 2; ++c) { float* x = c == 0 ? xl : xr; for (int k = 0; k < kFrame; ++k) { const float v = lofiIn[c].lowpass (x[k]) * 1.8f; x[k] = v / (1.0f + std::fabs (v) * 0.35f) * (1.0f / 1.8f); } }

        alignas (32) float eL[kFrame], eR[kFrame];
        if (real) field.process (xl, xr, eL, eR);
        else er.process (xl, xr, eL, eR, w & 0xffffff);

        if (m == (int) Mode::Plate) disp.process (xl, xr);
        if (m == (int) Mode::Shimmer)
        {
            octave.process (fbMono);
            for (int k = 0; k < kFrame; ++k) { const float v = fbMono[k] * shimmer; xl[k] += v; xr[k] += v; }
        }

        alignas (32) float x[16][kFrame], mid[16][kFrame];
        for (int k = 0; k < kFrame; k += 4)
        {
            const F4 a = F4::load (xl + k), b = F4::load (xr + k), g (0.35355339f), c (0.25f);
            const F4 d = (b - a) * c, l = (a + d) * g, r = (b - d) * g;       // un quart de l'autre cote, comme dans un vrai lieu
            for (int i = 0; i < 8; ++i) { l.store (x[i] + k); r.store (x[i + 8] + k); }
        }
        diffuser.process (x, mid, w);

        alignas (32) float lL[kFrame], lR[kFrame];
        late.process (x, 0.70710678f, lL, lR, w);

        const F4 gE (gEr), gM (gMid), gD (gDiff), gT (gLate * 4.0f);
        if (real)                                             // le lieu fait l'attaque, le champ tardif prend le relais
        {
            for (int k = 0; k < kFrame; k += 4)
            {
                (F4::load (eL + k) * gE + F4::load (lL + k) * gT).store (outL + k);
                (F4::load (eR + k) * gE + F4::load (lR + k) * gT).store (outR + k);
            }
        }
        else for (int k = 0; k < kFrame; k += 4)
        {
            F4 ml (0.0f), mr (0.0f), dl (0.0f), dr (0.0f);
            for (int i = 0; i < 8; ++i)
            {
                const F4 sl (signL[i]), sr (signR[i]);
                ml = ml + F4::load (mid[i] + k) * sl; dl = dl + F4::load (x[i] + k) * sl;
                mr = mr + F4::load (mid[i + 8] + k) * sr; dr = dr + F4::load (x[i + 8] + k) * sr;
            }
            (F4::load (eL + k) * gE + ml * gM + dl * gD + F4::load (lL + k) * gT).store (outL + k);
            (F4::load (eR + k) * gE + mr * gM + dr * gD + F4::load (lR + k) * gT).store (outR + k);
        }

        if (m == (int) Mode::Shimmer)
            for (int k = 0; k < kFrame; ++k) { const float v = shHp.highpass (0.5f * (outL[k] + outR[k])); fbMono[k] = shLp.lowpass (1.5f * std::tanh (v * (1.0f / 1.5f))); }
        if (m == (int) Mode::Mod)  processEnsemble (outL, outR);
        if (m == (int) Mode::Lofi) processLofi (outL, outR);
    }

    // MOD : ensemble stereo a trois voix par cote, constant quelle que soit la duree de la queue
    void processEnsemble (float* l, float* r)
    {
        ens[0].write (l, w); ens[1].write (r, w);
        alignas (16) float t[kFrame];
        alignas (16) float al[kFrame], ar[kFrame];
        for (int k = 0; k < kFrame; ++k) { al[k] = 0.62f * l[k]; ar[k] = 0.62f * r[k]; }
        const float step = (float) kFrame / fs;
        lfo[0] += 0.53f * step; if (lfo[0] >= 1.0f) lfo[0] -= 1.0f;
        lfo[1] += 0.31f * step; if (lfo[1] >= 1.0f) lfo[1] -= 1.0f;
        for (int c = 0; c < 2; ++c)
            for (int v = 0; v < 3; ++v)
            {
                float p1 = lfo[0] + (float) v / 3.0f + (c == 0 ? 0.0f : 0.17f); p1 -= std::floor (p1);
                float p2 = lfo[1] + (float) v * 0.29f + (c == 0 ? 0.0f : 0.41f); p2 -= std::floor (p2);
                const float ms = 7.0f + 2.6f * (float) v + ensDepth * (1.35f * LateField::sinTurn (p1) + 0.75f * LateField::sinTurn (p2));
                const float next = std::max (0.8f, ms) * 0.001f * fs;
                float& cur = ensPos[c][v];
                if (cur <= 0.0f) cur = next;
                LateField::readFrame (ens[(c + (v == 1 ? 1 : 0)) & 1].r, w, 0, cur, (next - cur) / (float) kFrame, t);
                cur = next;
                float* d = c == 0 ? al : ar;
                const float g = v == 1 ? -0.44f : 0.44f;
                for (int k = 0; k < kFrame; ++k) d[k] += g * t[k];
            }
        std::memcpy (l, al, sizeof (al)); std::memcpy (r, ar, sizeof (ar));
    }

    // LOFI : ondulation de bande, puis echantillonnage a 12 kHz et conversion courte (le grain suit le niveau, silence propre)
    void processLofi (float* l, float* r)
    {
        ens[0].write (l, w); ens[1].write (r, w);
        const float step = (float) kFrame / fs;
        wowPh += 0.85f * step;
        if (wowPh >= 1.0f) { wowPh -= 1.0f; wowA = wowB; wowB = rs.uni() * 2.0f - 1.0f; }
        lfo[0] += 0.46f * step; if (lfo[0] >= 1.0f) lfo[0] -= 1.0f;
        lfo[1] += 6.1f * step;  if (lfo[1] >= 1.0f) lfo[1] -= 1.0f;
        const float sm = 0.5f - 0.5f * std::cos (kPi * wowPh), rnd = wowA + (wowB - wowA) * sm;
        for (int c = 0; c < 2; ++c)
        {
            const float ms = 6.0f + 1.5f * rnd + 0.9f * LateField::sinTurn (lfo[0]) + 0.045f * LateField::sinTurn (lfo[1]) + 0.3f * (float) c;
            const float next = ms * 0.001f * fs;
            float& cur = ensPos[c][0];
            if (cur <= 0.0f) cur = next;
            LateField::readFrame (ens[c].r, w, 0, cur, (next - cur) / (float) kFrame, c == 0 ? l : r);
            cur = next;
        }
        const float inc = std::min (1.0f, 12000.0f / fs);
        const float atk = 1.0f - std::exp (-1.0f / (0.004f * fs)), rel = 1.0f - std::exp (-1.0f / (0.18f * fs));
        for (int k = 0; k < kFrame; ++k)
        {
            const float a = std::max (std::fabs (l[k]), std::fabs (r[k]));
            env += (a > env ? atk : rel) * (a - env);
            holdPh += inc;
            if (holdPh >= 1.0f)
            {
                holdPh -= 1.0f;
                const float q = std::max (env, 1.0e-7f) * (1.0f / 72.0f);
                hold0[0] = hold1[0]; hold0[1] = hold1[1];
                hold1[0] = q * std::floor (l[k] / q + 0.5f); hold1[1] = q * std::floor (r[k] / q + 0.5f);
            }
            l[k] = lofiOut[0].lowpass (hold0[0] + (hold1[0] - hold0[0]) * holdPh);
            r[k] = lofiOut[1].lowpass (hold0[1] + (hold1[1] - hold0[1]) * holdPh);
        }
    }

    void processSpring (const float* xl, const float* xr, float* outL, float* outR)
    {
        alignas (16) float in[6][kFrame], out[6][kFrame];
        for (int k = 0; k < kFrame; ++k)
        {
            const float a = 1.6f * xl[k], b = 1.6f * xr[k];
            const float dl = a / (1.0f + 0.30f * std::fabs (a)) * (1.0f / 1.6f), dr = b / (1.0f + 0.30f * std::fabs (b)) * (1.0f / 1.6f);
            in[0][k] = dl; in[1][k] = -0.9f * dl; in[2][k] = 0.8f * dl; in[3][k] = dr; in[4][k] = -0.9f * dr; in[5][k] = 0.8f * dr;
        }
        spring.process (in, out, w);
        for (int k = 0; k < kFrame; ++k)
        {
            const float l = out[0][k] + 0.95f * out[1][k] + 0.9f * out[2][k], r = out[3][k] + 0.95f * out[4][k] + 0.9f * out[5][k];
            // au-dessus de la coupure des ressorts : un eclat bref sur l'attaque
            float hl = spHp[0][1].highpass (spHp[0][0].highpass (in[0][k])), hr = spHp[1][1].highpass (spHp[1][0].highpass (in[3][k]));
            for (int i = 0; i < 3; ++i) { hl = splash[0][i].process (hl, 0.62f); hr = splash[1][i].process (hr, 0.62f); }
            outL[k] = l + 0.40f * r + 0.26f * hl; outR[k] = r + 0.40f * l + 0.26f * hr;
        }
    }

    float fs = 48000.0f;
    int mode = 1, w = 0, quiet = 0;
    std::vector<float> mem;
    size_t cleanPos = 0;

    Diffuser diffuser; LateField late; NaveTank nave; EarlyReflections er; PlateDispersion disp; SpringTank spring; OctaveUp octave; SpaceField field;
    ModTap ens[2];
    Svf hpIn[2], tone[2], shHp, shLp, lofiIn[2], lofiOut[2], spHp[2][2];
    Smear splash[2][3];
    Bell bell[2], shelf[2];
    float sideLow = 0, sideK = 0.02f;
    bool real = false;
    float fbMono[kFrame] {}, signL[8] {}, signR[8] {};
    float gEr = 0, gMid = 0, gDiff = 0, gLate = 1, gain = 1, gainNow = -1, shimmer = 0, ensDepth = 1;
    float lastDecay = -1, lastTone = -1, lastExpr = -1;
    float lfo[4] {}, ensPos[2][3] {}, wowPh = 0, wowA = 0, wowB = 0, env = 0, holdPh = 0, hold0[2] {}, hold1[2] {};
    Rng rs { 99u };
};

//==============================================================================
class Engine
{
public:
    void prepare (double sampleRate)
    {
        fs = (float) sampleRate;
        bank.prepare (fs);
        for (auto& v : voices) v.prepare (fs, bank);
        const int n = Ring::sizeFor ((int) (0.125f * fs) + 8);
        for (int c = 0; c < 2; ++c) { preMem[c].assign ((size_t) (n + Ring::kGuard), 0.0f); pre[c].attach (preMem[c].data(), n); }
        w = 0; pos = 0;
        std::memset (inBuf, 0, sizeof (inBuf)); std::memset (outBuf, 0, sizeof (outBuf));
        const float frames = fs / (float) kFrame;
        smooth = 1.0f - std::exp (-1.0f / (0.045f * frames));
        gate = 1.0f / (0.012f * frames);
        tapStep = 1.0f / (0.035f * frames);
        levelSmooth = 1.0f - std::exp (-1.0f / (0.015f * frames));
        meterRel = std::pow (0.9995f, 48000.0f / fs);
        decayS = target.decay; toneS = target.tone; exprS = target.expression;
        inGain = target.on ? 1.0f : 0.0f; outGain = 1.0f;
        cur = 0; killOther = parked = false;
        for (int i = 0; i < 2; ++i) { vIn[i] = vOut[i] = vLevel[i] = 0.0f; hold[i] = 0; }
        begin (0, target.mode); vIn[0] = 1.0f;
        meter = 0.0f;
    }

    void reset() { prepare ((double) fs); }
    void setParams (const Params& p) { target = p; }
    float getMeter() const { return meter; }      // enveloppe de la reverb (LED)
    int   getActiveMode() const { return voices[cur].getMode(); }

    // Traitement stereo en place. Mono : passer le meme pointeur pour L et R.
    void process (float* L, float* R, int numSamples)
    {
        const bool mono = (L == R);
        for (int n = 0; n < numSamples; ++n)
        {
            const float dl = L[n], dr = mono ? dl : R[n];
            inBuf[0][pos] = dl; inBuf[1][pos] = dr;
            const float wl = outBuf[0][pos], wr = outBuf[1][pos];
            const float e = 0.5f * (std::fabs (wl) + std::fabs (wr));
            meter = e > meter ? e : meter * meterRel;
            L[n] = dl + (mono ? 0.5f * (wl + wr) : wl);
            if (! mono) R[n] = dr + wr;
            if (++pos == kFrame) { pos = 0; frame(); }
        }
    }

private:
    float preDelay (int m) const
    {
        const auto& s = modeSpec (m);
        return std::max (0.0f, (target.preLong ? s.preLongMs : s.preShortMs) * 0.001f * fs - (float) kFrame);   // la trame compte deja pour 0,7 ms
    }
    // LEVEL : 0 -> muet, 0.5 -> -6 dB, 1 -> +6 dB ; l'expression monte le niveau dans Room, Hall, Spring et Plate
    float levelFor (int m) const
    {
        float l = clampf (target.level, 0.0f, 1.0f);
        if (m == (int) Mode::Room || m == (int) Mode::Hall || m == (int) Mode::Spring || m == (int) Mode::Plate) l += clampf (exprS, 0.0f, 1.0f) * (1.0f - l);
        return 2.0f * l * l;
    }
    static float toward (float v, float t, float step) { return v < t ? std::min (t, v + step) : std::max (t, v - step); }

    void frame()
    {
        decayS += smooth * (target.decay - decayS); toneS += smooth * (target.tone - toneS); exprS += smooth * (target.expression - exprS);

        const float o0 = outGain; outGain = toward (outGain, (target.on || target.spillover) ? 1.0f : 0.0f, gate);
        const float g0 = inGain;  inGain  = toward (inGain, target.on ? 1.0f : 0.0f, gate);

        // TAILS sur CUT : une fois le fondu termine, tout s'arrete et la memoire se vide en douceur
        if (! parked && o0 <= 0.0f && outGain <= 0.0f)
        {
            for (auto& v : voices) v.sleep();
            for (auto& p : preMem) std::fill (p.begin(), p.end(), 0.0f);
            parked = true;
        }
        if (parked)
        {
            if (! target.on)
            {
                for (auto& v : voices) if (! v.isClean()) v.cleanSome (16384);
                std::memset (outBuf, 0, sizeof (outBuf));
                return;
            }
            parked = false; outGain = 1.0f; killOther = false;
            begin (cur, target.mode); vIn[cur] = 1.0f; hold[cur] = 0;
        }
        else if (target.mode != voices[cur].getMode())
        {
            // changement de mode : la voix libre prend le nouveau mode, l'ancienne garde ses reglages et s'eteint naturellement
            const int other = 1 - cur;
            if (voices[other].awake) killOther = true;                     // encore une queue plus ancienne : fondu rapide avant de reprendre sa voix
            else
            {
                oldTap = tapB; hold[cur] = (int) tapB;                     // les notes deja jouees finissent dans l'ancienne reverb
                killOther = false; cur = other;
                begin (cur, target.mode); vIn[cur] = 0.0f; hold[cur] = (int) tapB;
            }
        }
        const int old = 1 - cur;

        // entree : footswitch puis pre-delai
        const float dg = (inGain - g0) / (float) kFrame;
        alignas (16) float x[2][kFrame];
        for (int c = 0; c < 2; ++c)
        {
            for (int k = 0; k < kFrame; ++k) x[c][k] = inBuf[c][k] * (g0 + dg * (float) (k + 1));
            pre[c].writeFrame (w & pre[c].mask, x[c]);
        }

        alignas (16) float sum[2][kFrame]; std::memset (sum, 0, sizeof (sum));

        // voix active
        {
            const float want = preDelay (voices[cur].getMode());
            if (tapMix >= 1.0f && std::fabs (want - tapB) > 0.5f) { tapA = tapB; tapB = want; tapMix = 0.0f; }     // SHORT <-> LONG : fondu enchaine, sans glissement de hauteur
            const float m0 = tapMix; tapMix = std::min (1.0f, tapMix + tapStep);
            readPre (tapA, tapB, m0, tapMix, x);
            gateFrame (cur, 1.0f, x);
            voices[cur].update (decayS, toneS, exprS);
            const float l0 = vLevel[cur];
            vLevel[cur] += levelSmooth * (levelFor (voices[cur].getMode()) - l0);
            runVoice (cur, x, l0, vLevel[cur], 1.0f, 1.0f, sum);
        }

        // ancienne voix : plus d'entree, la queue continue (ou s'efface vite si TAILS est sur CUT)
        if (voices[old].awake)
        {
            if (vIn[old] > 0.0f) { readPre (oldTap, oldTap, 1.0f, 1.0f, x); gateFrame (old, 0.0f, x); } else std::memset (x, 0, sizeof (x));
            const float v0 = vOut[old];
            if (killOther || ! target.spillover) vOut[old] = toward (vOut[old], 0.0f, gate * 0.6f);
            runVoice (old, x, vLevel[old], vLevel[old], v0, vOut[old], sum);
            if (vOut[old] <= 0.0f || voices[old].silentFor (0.3f)) voices[old].sleep();
        }
        else if (! voices[old].isClean()) voices[old].cleanSome (16384);

        const float dOut = (outGain - o0) / (float) kFrame;
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < kFrame; ++k)
                outBuf[c][k] = softLimit (sum[c][k] * (o0 + dOut * (float) (k + 1)));

        w += kFrame; if (w >= (1 << 24)) w = 0;
    }

    void begin (int i, int m)
    {
        voices[i].start (m);
        decayS = target.decay; toneS = target.tone; exprS = target.expression;
        vOut[i] = 1.0f; vLevel[i] = levelFor (m);
        tapA = tapB = preDelay (m); tapMix = 1.0f;
    }

    // ouverture / fermeture de l'entree d'une voix (fondu de 12 ms, apres son pre-delai)
    void gateFrame (int i, float to, float (*x)[kFrame])
    {
        const float a = vIn[i];
        if (hold[i] > 0) hold[i] -= kFrame; else vIn[i] = toward (a, to, gate);
        if (a >= 1.0f && vIn[i] >= 1.0f) return;
        const float d = (vIn[i] - a) / (float) kFrame;
        for (int c = 0; c < 2; ++c) for (int k = 0; k < kFrame; ++k) x[c][k] *= a + d * (float) (k + 1);
    }

    void runVoice (int i, float (*x)[kFrame], float l0, float l1, float v0, float v1, float (*sum)[kFrame])
    {
        alignas (16) float y[2][kFrame];
        voices[i].process (x[0], x[1], y[0], y[1]);
        if (voices[i].broken) { voices[i].broken = false; const int m = voices[i].getMode(); voices[i].sleep(); voices[i].start (m); voices[i].update (decayS, toneS, exprS); return; }
        const float a = l0 * v0, d = (l1 * v1 - a) / (float) kFrame;
        for (int c = 0; c < 2; ++c) for (int k = 0; k < kFrame; ++k) sum[c][k] += y[c][k] * (a + d * (float) (k + 1));
    }

    void readPre (float dA, float dB, float m0, float m1, float (*x)[kFrame]) const
    {
        const int a = (int) dA, b = (int) dB;
        const float d = (m1 - m0) / (float) kFrame;
        for (int c = 0; c < 2; ++c)
        {
            const Ring& q = pre[c];
            for (int k = 0; k < kFrame; ++k)
            {
                const float vb = q.at (w + k - b);
                if (m0 >= 1.0f) { x[c][k] = vb; continue; }
                const float m = m0 + d * (float) (k + 1), va = q.at (w + k - a);
                x[c][k] = va * std::cos (m * kPi * 0.5f) + vb * std::sin (m * kPi * 0.5f);
            }
        }
    }

    // Lineaire jusqu'a 1, puis compression douce (crete max 2)
    static inline float softLimit (float x)
    {
        const float a = std::fabs (x);
        return a <= 1.0f ? x : std::copysign (1.0f + std::tanh (a - 1.0f), x);
    }

    float fs = 48000.0f;
    Params target;
    SpaceBank bank;
    Voice voices[2];
    int cur = 0, w = 0, pos = 0;
    std::vector<float> preMem[2];
    Ring pre[2];
    float inBuf[2][kFrame] {}, outBuf[2][kFrame] {};
    float smooth = 0.02f, gate = 0.05f, tapStep = 0.02f, levelSmooth = 0.05f, meterRel = 0.9995f;
    float decayS = 0.5f, toneS = 0.5f, exprS = 0.0f, inGain = 1.0f, outGain = 1.0f;
    float vIn[2] {}, vOut[2] {}, vLevel[2] {};
    float tapA = 0, tapB = 0, tapMix = 1, oldTap = 0, meter = 0;
    int  hold[2] {};
    bool killOther = false, parked = false;
};

} // namespace holyverb
