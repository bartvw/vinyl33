// Vinyl 33 - an MPC Sample Knob FX by uniqid
//
// A worn-record effect.
//
// Chain (both channels get the same treatment):
//   input -> compressor (power detector whose speed follows the level, plus a
//            peak path; one gain for both channels; gain curve per Press setting)
//         -> wow/flutter (modulated delay: triangle wow + 10 Hz flutter)
//         -> fixed tone (low shelf +1.7 dB @349 Hz, low-pass 21.4 kHz + 10.7 kHz)
//         -> + hiss (FIR-coloured noise, level follows the record's rotation)
//         -> + crackle (random clicks, damped 1.2 kHz pulse)
//         -> level
//
// Parameter 0 is "Level" on purpose: the MPC nudges parameter 0 when it
// prepares the plugin, and a brief level change is harmless.

#include "mpc_plugin.h"
#include "HissFir.h"
#include "PressCurves.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

enum ParamIndex
{
    kLevel = 0,  // dB
    kComp,       // 0..100
    kNoise,      // 0..100
    kWowFlut,    // 0..100
    kPeakMeter,  // read-only meter: output peak / CLIP (value set by the plugin)
    kCompMeter,  // read-only meter: compressor gain in dB (value set by the plugin)
    kNumParams
};

constexpr int    kMaxChannels = 2;
constexpr double kPi          = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// Tuning
// ---------------------------------------------------------------------------
// Compressor: curves and detector timing are in PressCurves.h.
// Coefficient tables over detector level: kCoefLo .. kCoefLo + kCoefN * kCoefStep dB.
constexpr float kCoefLo = -160.0f, kCoefStep = 0.25f;
constexpr int   kCoefN  = 721;
// After a reset the detector starts as if it had just heard a moderate
// level (power, dB), not silence: audio that resumes mid-stream (the MPC
// suspends and resumes on a double stop) must not get the full silence
// gain (up to +36 dB) before the detector catches up.
constexpr float kResetLevelDb = -20.0f;

constexpr double kWowHz        = 0.561;
constexpr double kWowBase      = 0.000407121;  // peak speed deviation at Warp 0
constexpr double kWowK2        = 0.04959474;   // ... plus this times knob^2
constexpr double kFlutterHz    = 10.0;
constexpr double kFlutterRatio = 0.10942692712977224;

constexpr float  kHissAmpAtMax    = 0.000721f;      // 10^(-62.83/20)
constexpr float  kHissRotDepth    = 0.18f;
constexpr float  kCrackleRateAtMax = 7.3f;          // clicks per second at Dust 100
constexpr float  kCrackleRateExp  = 1.4f;
constexpr float  kCrackleLoDb     = -45.0f;
constexpr float  kCrackleHiDb     = -14.0f;
constexpr float  kCrackleAmpExp   = 0.25f;
constexpr double kClickTauSec     = 13.05 / 48000.0;
constexpr double kClickHz         = 1231.0;
constexpr double kClickPhase      = 0.436;
constexpr float  kNoiseArmLevel   = 3.2e-5f;        // ~-90 dBFS: input above this turns the noise on

constexpr double kShelfHz = 349.0, kShelfDb = 1.69, kShelfSlope = 0.70;
constexpr double kLp2Hz = 21350.0, kLp2Q = 0.886, kLp1Hz = 10716.0;

// ---------------------------------------------------------------------------
struct Biquad
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;

    void set(double B0, double B1, double B2, double A0, double A1, double A2)
    {
        b0 = (float)(B0 / A0); b1 = (float)(B1 / A0); b2 = (float)(B2 / A0);
        a1 = (float)(A1 / A0); a2 = (float)(A2 / A0);
    }
    float process(float x)
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() { z1 = z2 = 0; }

    void lowShelf(double rate, double f0, double gdb, double S)
    {
        const double A = std::pow(10.0, gdb / 40.0), w = 2 * kPi * f0 / rate, c = std::cos(w);
        const double al = std::sin(w) / 2 * std::sqrt((A + 1 / A) * (1 / S - 1) + 2);
        const double sa = 2 * std::sqrt(A) * al;
        set(A * ((A + 1) - (A - 1) * c + sa), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sa),
            (A + 1) + (A - 1) * c + sa, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sa);
    }
    void lowPass2(double rate, double f0, double Q)
    {
        f0 = std::fmin(f0, 0.45 * rate);
        const double w = 2 * kPi * f0 / rate, al = std::sin(w) / (2 * Q), c = std::cos(w);
        set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al);
    }
    void lowPass1(double rate, double fc)
    {
        fc = std::fmin(fc, 0.45 * rate);
        const double K = std::tan(kPi * fc / rate);
        set(K / (1 + K), K / (1 + K), 0, 1, (K - 1) / (1 + K), 0);
    }
};

// Small, fast random numbers (xorshift32).
struct Rng
{
    uint32_t s = 0x2545F491u;
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float uniform() { return (float)(next() >> 8) * (1.0f / 16777216.0f); }   // [0,1)
    // Sum of 4 uniforms at unit variance: Gaussian enough once the FIR has smoothed it.
    float gauss() { return (uniform() + uniform() + uniform() + uniform() - 2.0f) * 1.7320508f; }
};

// Integral over [0, ph) of a triangle wave (period 1, range -1..1, -1 at
// phase 0). Zero mean, range -0.125..+0.125.
inline double triangleIntegral(double ph)
{
    return ph < 0.5 ? 2 * ph * ph - ph : 3 * ph - 2 * ph * ph - 1.0;
}

} // namespace

class Vinyl33 : public mpc::Plugin
{
public:
    Vinyl33() : mpc::Plugin(makeInfo())
    {
        addParam(mpc::floatParam("level", "Level", -24.0f, 12.0f, 0.0f, "dB", 1));
        addParam(mpc::floatParam("comp", "Press", 0.0f, 100.0f, 50.0f, "", 0));
        addParam(mpc::floatParam("noise", "Dust", 0.0f, 100.0f, 50.0f, "", 0));
        addParam(mpc::floatParam("wowflut", "Warp", 0.0f, 100.0f, 50.0f, "", 0));
        // Read-only meters. The DSP ignores their values; the plugin moves
        // them itself so the knob shows the reading (see updateMeters()).
        addParam(mpc::floatParam("peakmeter", "Peak", 0.0f, 1.0f, 0.0f, "", 2));
        addParam(mpc::floatParam("compmeter", "Lift", 0.0f, 1.0f, 0.0f, "", 2));

        addProgram("Default",  {0.0f, 50.0f, 50.0f, 50.0f, 0.0f, 0.0f});
        addProgram("Clean",    {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f});
        addProgram("Worn Out", {0.0f, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f});
    }

    void prepare(double sampleRate, int maxBlockSize) override
    {
        (void)maxBlockSize;
        rate_ = sampleRate;

        // Detector coefficients per level: 1 - exp(-1 / (t(L) * rate)).
        attCoef_.assign(kCoefN, 0.0f);
        relCoef_.assign(kCoefN, 0.0f);
        auto tc = [](double L, double ref, double slope) {
            const double t = ref * std::pow(2.0, -(L + 40.0) / slope);
            return std::fmin(kDetMaxMs, std::fmax(kDetMinMs, t));
        };
        for (int i = 0; i < kCoefN; ++i)
        {
            const double L = kCoefLo + i * kCoefStep;
            attCoef_[(size_t)i] = (float)(1.0 - std::exp(-1.0 / (tc(L, kDetAttackRefMs, kDetAttackSlope) * 1e-3 * rate_)));
            relCoef_[(size_t)i] = (float)(1.0 - std::exp(-1.0 / (tc(L, kDetReleaseRefMs, kDetReleaseSlope) * 1e-3 * rate_)));
        }
        fastCoef_ = (float)(1.0 - std::exp(-1.0 / (kDetFastMs * 1e-3 * rate_)));
        peakAtt_  = (float)(1.0 - std::exp(-1.0 / (kPeakAttackMs * 1e-3 * rate_)));
        peakRel_  = (float)(1.0 - std::exp(-1.0 / (kPeakReleaseMs * 1e-3 * rate_)));
        inFadeStep_ = (float)(1.0 / (0.005 * rate_));   // 5 ms fade-in after a reset
        noiseGateStep_ = (float)(1.0 / (0.05 * rate_)); // 50 ms noise fade-in once armed

        // Wow delay: fixed centre at half the largest excursion, so turning
        // Warp never makes the delay jump.
        const double maxDev = kWowBase + kWowK2;
        const double maxExc = maxDev / kWowHz / 4.0 * rate_
                            + 2.0 * kFlutterRatio * maxDev / (2 * kPi * kFlutterHz) * rate_;
        wowCentre_ = maxExc / 2 + 4;
        int size = 1;
        while (size < (int)(maxExc + wowCentre_ + 16)) size <<= 1;
        delayMask_ = size - 1;
        for (auto& d : delay_) d.assign((size_t)size, 0.0f);
        setLatency((int)std::lround(wowCentre_));

        for (int ch = 0; ch < kMaxChannels; ++ch)
        {
            shelf_[ch].lowShelf(rate_, kShelfHz, kShelfDb, kShelfSlope);
            lp2_[ch].lowPass2(rate_, kLp2Hz, kLp2Q);
            lp1_[ch].lowPass1(rate_, kLp1Hz);
        }

        hissTaps_ = (std::fabs(rate_ - 44100.0) < std::fabs(rate_ - 48000.0)) ? kHissFir44100 : kHissFir48000;
        hissBuf_.assign(2 * kHissTaps, 0.0f);

        // Click pulse: damped cosine, normalized to peak 1, 2 ms long.
        const int klen = (int)(0.002 * rate_) + 1;
        kernel_.assign((size_t)klen, 0.0f);
        float km = 0;
        for (int n = 0; n < klen; ++n)
        {
            const double t = n / rate_;
            kernel_[(size_t)n] = (float)(std::exp(-t / kClickTauSec) * std::cos(2 * kPi * kClickHz * t + kClickPhase));
            km = std::fmax(km, std::fabs(kernel_[(size_t)n]));
        }
        for (float& v : kernel_) v /= km;
        pending_.assign((size_t)klen, 0.0f);

        reset();
    }

    void reset() override
    {
        wp_ = 0; hp_ = 0; cp_ = 0; wowPh_ = 0; flutPh_ = 0;
        curveFor_ = -1.0f;
        updateCurve(get(kComp));
        detPow_  = std::pow(10.0f, kResetLevelDb * 0.1f);   // see kResetLevelDb
        fastPow_ = 0.0f;
        peakPow_ = 0.0f;
        gainDb_  = lookup(kResetLevelDb);
        inFade_ = 0.0f;                                // fade the delay input in again
        noiseArmed_ = false;                           // silent until audio comes through
        noiseGate_ = 0.0f;
        levelHold_ = (int)(0.05 * rate_);              // ignore the parameter-0 nudge
        for (auto& d : delay_) std::fill(d.begin(), d.end(), 0.0f);
        for (int ch = 0; ch < kMaxChannels; ++ch) { shelf_[ch].reset(); lp2_[ch].reset(); lp1_[ch].reset(); }
        std::fill(hissBuf_.begin(), hissBuf_.end(), 0.0f);
        std::fill(pending_.begin(), pending_.end(), 0.0f);
        wowDev_ = wowTarget(get(kWowFlut));
        peakDb_ = -120.0f; clipHold_ = 0.0f; gainMeter_ = 0.0f; meterTimer_ = 0.0f;
        level_  = dbToGain(get(kLevel));
        noise_  = get(kNoise) * 0.01f;
    }

    void process(mpc::ProcessContext& ctx) override
    {
        const int n   = ctx.numFrames;
        const int nch = mpc::clamp(ctx.numOutputs, 0, kMaxChannels);
        if (delay_[0].empty() || nch == 0) return;

        updateCurve(get(kComp));
        // The host nudges parameter 0 (Level) to 1.0 or 0.0 and back right
        // after every prepare; hold Level still for 50 ms after a reset so a
        // nudge can't swell or dip the output.
        const float  levelT = levelHold_ > 0 ? level_ : dbToGain(get(kLevel));
        levelHold_ = levelHold_ > n ? levelHold_ - n : 0;
        const double wowT   = wowTarget(get(kWowFlut));
        const float  noiseT = get(kNoise) * 0.01f;
        const float  smooth = 1.0f - (float)std::exp(-1.0 / (0.02 * rate_));   // 20 ms knob smoothing
        const double wowInc = kWowHz / rate_, flutInc = kFlutterHz / rate_;
        const int    kl     = (int)kernel_.size();

        float blockPeak = 0.0f;
        float gainSum   = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            float in[kMaxChannels] = {0, 0};
            for (int ch = 0; ch < nch; ++ch)
            {
                const bool has = ctx.inputs && ch < ctx.numInputs && ctx.inputs[ch];
                in[ch] = has ? ctx.inputs[ch][i] : (ch > 0 ? in[0] : 0.0f);   // mono in -> both
            }

            level_  += smooth * (levelT - level_);
            noise_  += smooth * (noiseT - noise_);
            wowDev_ += (double)smooth * (wowT - wowDev_);

            // --- compressor: one detector for both channels, on (L+R)/2
            float a = 0;
            for (int ch = 0; ch < nch; ++ch) a += std::fabs(in[ch]);
            a /= (float)nch;
            if (!noiseArmed_ && a > kNoiseArmLevel) noiseArmed_ = true;
            const float mid = nch > 1 ? 0.5f * (in[0] + in[1]) : in[0];
            const float q   = mid * mid;
            fastPow_ += fastCoef_ * (q - fastPow_);
            // rising: speed set by the fast envelope's level; falling: by its own
            const float kd = q > detPow_ ? coefAt(attCoef_, fastPow_) : coefAt(relCoef_, detPow_);
            detPow_ += kd * (q - detPow_);
            peakPow_ += (q > peakPow_ ? peakAtt_ : peakRel_) * (q - peakPow_);
            const float lev = std::fmax(powDb(detPow_), powDb(peakPow_) + kPeakOffsetDb);
            gainDb_ = lookup(lev);
            const float g = dbToGain(gainDb_);
            gainSum += gainDb_;

            // --- wow/flutter: delay from the phases, so it can never drift
            const double wf  = 2 * kPi * kFlutterHz;
            const double dly = wowCentre_
                             - wowDev_ / kWowHz * rate_ * triangleIntegral(wowPh_)
                             + kFlutterRatio * wowDev_ / wf * rate_ * std::cos(2 * kPi * flutPh_);
            const double rp = (double)wp_ - dly;
            const int    ri = (int)std::floor(rp);
            const float  fr = (float)(rp - ri);

            // --- noise (mono, added to both channels)
            float noise = 0;
            if (noise_ > 1e-4f)
            {
                const float r = rng_.gauss();
                hissBuf_[(size_t)hp_] = r;
                hissBuf_[(size_t)(hp_ + kHissTaps)] = r;
                // newest sample at hp_+kHissTaps, oldest at hp_+1
                const float* h = &hissBuf_[(size_t)hp_ + 1];
                float acc = 0;
                for (int k = 0; k < kHissTaps; ++k) acc += hissTaps_[k] * h[kHissTaps - 1 - k];
                const float rot = 1.0f + kHissRotDepth * (float)std::sin(2 * kPi * (wowPh_ + 0.25));
                noise += kHissAmpAtMax * noise_ * rot * acc;

                const float rateNow = kCrackleRateAtMax * std::pow(noise_, kCrackleRateExp);
                if (rng_.uniform() < rateNow / (float)rate_)
                {
                    const float dB = kCrackleLoDb + (kCrackleHiDb - kCrackleLoDb) * rng_.uniform()
                                   + 20.0f * kCrackleAmpExp * std::log10(noise_);
                    float amp = dbToGain(dB);
                    if (rng_.next() & 1u) amp = -amp;
                    for (int k = 0; k < kl; ++k) pending_[(size_t)((cp_ + k) % kl)] += amp * kernel_[(size_t)k];
                }
            }
            if (++hp_ == kHissTaps) hp_ = 0;
            noise += pending_[(size_t)cp_];
            pending_[(size_t)cp_] = 0;
            // After a reset (a double stop on the MPC) the noise stays off
            // until sound comes through again, then fades in over 50 ms.
            if (noiseArmed_) noiseGate_ = std::fmin(1.0f, noiseGate_ + noiseGateStep_);
            noise *= noiseGate_;
            if (++cp_ == kl) cp_ = 0;

            for (int ch = 0; ch < nch; ++ch)
            {
                std::vector<float>& d = delay_[ch];
                d[(size_t)wp_] = in[ch] * g * inFade_;
                const float xm1 = d[(size_t)((ri - 1) & delayMask_)], x0 = d[(size_t)(ri & delayMask_)];
                const float x1  = d[(size_t)((ri + 1) & delayMask_)], x2 = d[(size_t)((ri + 2) & delayMask_)];
                const float c1 = 0.5f * (x1 - xm1);
                const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
                const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
                float y = ((c3 * fr + c2) * fr + c1) * fr + x0;
                y = lp1_[ch].process(lp2_[ch].process(shelf_[ch].process(y)));
                const float o = (y + noise) * level_;
                ctx.outputs[ch][i] = o;
                blockPeak = std::fmax(blockPeak, std::fabs(o));
            }
            wp_ = (wp_ + 1) & delayMask_;
            if (inFade_ < 1.0f) inFade_ = std::fmin(1.0f, inFade_ + inFadeStep_);
            wowPh_ += wowInc;   if (wowPh_ >= 1.0) wowPh_ -= 1.0;
            flutPh_ += flutInc; if (flutPh_ >= 1.0) flutPh_ -= 1.0;
        }
        updateMeters(n, blockPeak, n > 0 ? gainSum / (float)n : gainDb_);
    }

    // Meter text, asked for by the host (any thread): reads only atomics.
    bool formatValue(int index, float plainValue, std::string& out) override
    {
        (void)plainValue;
        char buf[16];
        if (index == kPeakMeter)
        {
            if (clipShown_.load(std::memory_order_relaxed)) { out = "CLIP"; return true; }
            const float db = peakDbShown_.load(std::memory_order_relaxed);
            if (db <= -60.0f) out = "-inf";
            else { std::snprintf(buf, sizeof buf, "%.1fdB", db); out = buf; }
            return true;
        }
        if (index == kCompMeter)
        {
            std::snprintf(buf, sizeof buf, "%+.0fdB", gainShown_.load(std::memory_order_relaxed));
            out = buf;
            return true;
        }
        return false;
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "Vinyl 33";
        info.vendor       = "uniqid";      // must match plugin.json "manufacturer"
        info.uniqueId     = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);
        info.version      = 1400;
        info.isInstrument = false;
        info.numInputs    = 2;
        info.numOutputs   = 2;
        info.tailSamples  = 1;
        return info;
    }
    static constexpr char kUid[5] = "SHwa";

    static float dbToGain(float dB) { return std::pow(10.0f, dB * 0.05f); }

    // Meters: peak with a 20 dB/s fall, CLIP held for 2 s after any output
    // sample over full scale, compressor gain smoothed over ~150 ms. About 4
    // times a second, if the shown text would change, the meter parameters
    // are moved to match and the host is told (TEST: whether the MPC Sample
    // redraws the knob on its own; the text is always fresh when the host
    // asks for it, e.g. while the knob is touched).
    void updateMeters(int n, float blockPeak, float blockGainDb)
    {
        const float sec = (float)n / (float)rate_;
        if (blockPeak > 1.0f) clipHold_ = 2.0f;
        else clipHold_ = std::fmax(0.0f, clipHold_ - sec);
        const float pdb = blockPeak > 1e-6f ? 20.0f * std::log10(blockPeak) : -120.0f;
        peakDb_ = std::fmax(pdb, peakDb_ - 20.0f * sec);
        const float k = 1.0f - std::exp(-sec / 0.15f);
        gainMeter_ += k * (blockGainDb - gainMeter_);

        meterTimer_ += sec;
        if (meterTimer_ < 0.25f) return;
        meterTimer_ = 0.0f;

        const bool  clip  = clipHold_ > 0.0f;
        const float pShow = std::round(std::fmax(peakDb_, -60.0f) * 10.0f) / 10.0f;
        const float gShow = std::round(gainMeter_) + 0.0f;   // + 0.0f turns -0 into 0
        const bool  peakChanged = clip != clipShown_.load(std::memory_order_relaxed)
                               || pShow != peakDbShown_.load(std::memory_order_relaxed);
        const bool  gainChanged = gShow != gainShown_.load(std::memory_order_relaxed);
        clipShown_.store(clip, std::memory_order_relaxed);
        peakDbShown_.store(pShow, std::memory_order_relaxed);
        gainShown_.store(gShow, std::memory_order_relaxed);
        if (peakChanged)
        {
            setNormalised(kPeakMeter, clip ? 1.0f : mpc::clamp((pShow + 60.0f) / 66.0f, 0.0f, 1.0f));
            notifyHostParameterChanged(kPeakMeter);
        }
        if (gainChanged)
        {
            setNormalised(kCompMeter, mpc::clamp((gShow + 24.0f) / 64.0f, 0.0f, 1.0f));
            notifyHostParameterChanged(kCompMeter);
        }
    }
    static float powDb(float p) { return 10.0f * std::log10(p + 1e-30f); }
    static float coefAt(const std::vector<float>& t, float p)
    {
        const int i = (int)((powDb(p) - kCoefLo) / kCoefStep + 0.5f);
        return t[(size_t)mpc::clamp(i, 0, kCoefN - 1)];
    }
    static double wowTarget(float knob)
    {
        const double k = knob * 0.01;
        return kWowBase + kWowK2 * k * k;
    }

    // Gain curve for the current Press value: blend of the two nearest curves.
    void updateCurve(float comp)
    {
        if (comp == curveFor_) return;
        curveFor_ = comp;
        comp = mpc::clamp(comp, 0.0f, 100.0f);
        int j = 0;
        while (j < kPressPoints - 2 && comp > kPressKnob[j + 1]) ++j;
        const float t = (comp - kPressKnob[j]) / (kPressKnob[j + 1] - kPressKnob[j]);
        for (int i = 0; i < kPressLevels; ++i)
            curve_[i] = (1 - t) * kPressGain[j][i] + t * kPressGain[j + 1][i];
    }
    float lookup(float x) const
    {
        const float f = (x - kPressLevel0) / kPressLevelStep;
        if (f <= 0.0f) return curve_[0];
        if (f >= (float)(kPressLevels - 1))
            return curve_[kPressLevels - 1] + (curve_[kPressLevels - 1] - curve_[kPressLevels - 2]) * (f - (kPressLevels - 1));
        const int   i = (int)f;
        const float u = f - (float)i;
        return curve_[i] + u * (curve_[i + 1] - curve_[i]);
    }

    double rate_ = 44100.0;
    std::vector<float> attCoef_, relCoef_;
    float  fastCoef_ = 0, peakAtt_ = 0, peakRel_ = 0;
    float  detPow_ = 0, fastPow_ = 0, peakPow_ = 0, gainDb_ = 0;
    float  curve_[kPressLevels] = {};
    float  curveFor_ = -1.0f;

    std::vector<float> delay_[kMaxChannels];
    int    delayMask_ = 0, wp_ = 0;
    double wowCentre_ = 0, wowDev_ = 0, wowPh_ = 0, flutPh_ = 0;

    Biquad shelf_[kMaxChannels], lp2_[kMaxChannels], lp1_[kMaxChannels];

    const float*       hissTaps_ = kHissFir48000;
    std::vector<float> hissBuf_;
    int                hp_ = 0;
    std::vector<float> kernel_, pending_;
    int                cp_ = 0;
    Rng                rng_;

    float level_ = 1, noise_ = 0;
    float peakDb_ = -120.0f, clipHold_ = 0.0f, gainMeter_ = 0.0f, meterTimer_ = 0.0f;
    std::atomic<bool>  clipShown_{false};
    std::atomic<float> peakDbShown_{-60.0f};
    std::atomic<float> gainShown_{0.0f};
    float inFade_ = 1, inFadeStep_ = 0.01f;
    bool  noiseArmed_ = false;
    float noiseGate_ = 0, noiseGateStep_ = 0.001f;
    int   levelHold_ = 0;
};

MPC_PLUGIN_ENTRY(Vinyl33)
