#include "SpectrachordVoice.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <bit>
#include <mutex>
#include <unordered_map>

namespace aiora {
namespace {
constexpr float kPi=3.14159265358979323846f;
constexpr float kTwoPi=6.28318530717958647692f;
constexpr double kEtTwoPi=6.283185307179586476925286766559;
double wrapEtPhase(double p) noexcept {
    // ET branches run at less than twice the base rate. PM offset is
    // bounded, so at most two subtractions/additions are required.
    while(p>=kEtTwoPi)p-=kEtTwoPi;
    while(p<0.0)p+=kEtTwoPi;
    return p;
}
constexpr float kEps=1.0e-6f;
constexpr float kWaveInteractionMaxIndex=4.0f;
float noiseCell(uint32_t cell,uint32_t seed) noexcept {
    uint32_t x=cell^seed;
    x^=x>>16;x*=0x7feb352du;
    x^=x>>15;x*=0x846ca68bu;x^=x>>16;
    return static_cast<float>(x>>8)*(2.0f/16777216.0f)-1.0f;
}
float wrapPhase(float p) noexcept {
    // All call sites change phase by less than one full cycle per sample.
    // Avoid an expensive fmod in the real-time audio callback.
    if(p>=kTwoPi)p-=kTwoPi;
    if(p<0.0f)p+=kTwoPi;
    return p;
}
float secondsToSamples(float seconds,float sr) noexcept { return std::max(1.0f,seconds*sr); }

// Iterative inverse FFT: build one oscillator cycle from the 128-partial
// magnitude/phase spectrum. This only executes when a voice starts, never
// in the per-sample oscillator loop. No allocations or plan creation.
void inverseFft(std::array<std::complex<float>,kWaveTableSamples>& values) noexcept {
    constexpr size_t N=kWaveTableSamples;
    for(size_t i=1,j=0;i<N;++i){
        size_t bit=N>>1;
        for(;j&bit;bit>>=1)j^=bit;
        j^=bit;
        if(i<j)std::swap(values[i],values[j]);
    }
    for(size_t span=2;span<=N;span<<=1){
        const float angle=kTwoPi/static_cast<float>(span);
        const std::complex<float> rotation(std::cos(angle),std::sin(angle));
        for(size_t start=0;start<N;start+=span){
            std::complex<float> step(1.0f,0.0f);
            for(size_t j=0;j<span/2;++j){
                const auto a=values[start+j];
                const auto b=values[start+j+span/2]*step;
                values[start+j]=a+b;
                values[start+j+span/2]=a-b;
                step*=rotation;
            }
        }
    }
}

void buildSpectralTables(SpectralWaveTables& tables,
    const HarmonicBank& amplitudes,const HarmonicBank& phases) noexcept {
    std::array<float,kSynthHarmonics> amp{},phase{};
    extrapolateHarmonics(amplitudes,phases,amp,phase);
    float normalization=0.0f;
    for(float value:amp)normalization+=std::fabs(value);
    normalization=std::max(1.0f,normalization);
    constexpr size_t N=kWaveTableSamples;
    constexpr float halfN=static_cast<float>(N)*0.5f;
    constexpr float invN=1.0f/static_cast<float>(N);
    for(size_t level=0;level<kWaveTableLevels;++level){
        std::array<std::complex<float>,N> spectrum{};
        const size_t limit=kSynthHarmonics>>level;
        for(size_t n=1;n<=limit;++n){
            const float amount=amp[n-1]/normalization;
            if(amount<=0.0f)continue;
            const float angle=kTwoPi*phase[n-1];
            const std::complex<float> value(
                halfN*amount*std::sin(angle),
                -halfN*amount*std::cos(angle));
            spectrum[n]=value;
            spectrum[N-n]=std::conj(value);
        }
        inverseFft(spectrum);
        for(size_t sample=0;sample<N;++sample)
            tables[level][sample]=spectrum[sample].real()*invN;
    }
}
// Build ET banks from the exact same expanded amplitudes, phases and
// normalization as Natural. Partials that quantize to one bin are added
// as complex coefficients (including cancellation), never averaged.
SharedTemperedBank buildTemperedBank(const HarmonicBank& amplitudes,
                                    const HarmonicBank& phases){
    std::array<float,kSynthHarmonics> amp{},phase{};
    extrapolateHarmonics(amplitudes,phases,amp,phase);
    float normalization=0.0f;
    for(float value:amp)normalization+=std::fabs(value);
    normalization=std::max(1.0f,normalization);
    constexpr size_t N=kWaveTableSamples;
    constexpr float halfN=static_cast<float>(N)*0.5f;
    constexpr float invN=1.0f/static_cast<float>(N);
    std::array<std::array<std::complex<float>,kWaveTableLevels>,kEtPitchClasses> bins{};
    auto bank=std::make_shared<TemperedSpectralBank>();
    for(size_t i=0;i<kSynthHarmonics;++i){
        const float amount=amp[i]/normalization;
        if(amount<=0.0f)continue;
        const unsigned semitones=kEtPartialSemitones[i];
        const unsigned pc=semitones%12,octave=semitones/12;
        const float angle=kTwoPi*phase[i];
        bins[pc][octave]+=std::complex<float>(
            halfN*amount*std::sin(angle),-halfN*amount*std::cos(angle));
        bank->mask|=static_cast<uint16_t>(1u<<pc);
    }
    for(size_t pc=0;pc<kEtPitchClasses;++pc){
        if(!(bank->mask&(1u<<pc)))continue;
        auto tables=std::make_shared<SpectralWaveTables>();
        for(size_t level=0;level<kWaveTableLevels;++level){
            std::array<std::complex<float>,N> spectrum{};
            const size_t limit=kSynthHarmonics>>level;
            for(size_t octave=0;octave<kWaveTableLevels;++octave){
                const size_t n=size_t{1}<<octave;
                if(n>limit)break;
                spectrum[n]=bins[pc][octave];
                spectrum[N-n]=std::conj(spectrum[n]);
            }
            inverseFft(spectrum);
            for(size_t sample=0;sample<N;++sample)
                (*tables)[level][sample]=spectrum[sample].real()*invN;
        }
        bank->branches[pc]=std::move(tables);
    }
    return bank;
}
// Cache tables by *actual* authored amplitudes and phases, rather than by
// patch name or note. This preserves exact morph-bank and preset semantics.
struct SpectralKey {
    std::array<uint32_t,kEditableHarmonics*2> bits{};
    bool operator==(const SpectralKey&) const noexcept = default;
};
struct SpectralKeyHash {
    size_t operator()(const SpectralKey& key) const noexcept {
        size_t h=static_cast<size_t>(1469598103934665603ull);
        for(uint32_t b:key.bits){
            h^=static_cast<size_t>(b);
            h*=static_cast<size_t>(1099511628211ull);
        }
        return h;
    }
};
struct TableCache {
    std::mutex mutex;
    std::unordered_map<SpectralKey,SharedSpectralBank,SpectralKeyHash> banks{};
};
TableCache& tableCache(){
    static TableCache cache;
    return cache;
}
SharedSpectralBank cachedSpectralBank(const HarmonicBank& amplitudes,
                                     const HarmonicBank& phases){
    SpectralKey key;
    for(size_t i=0;i<kEditableHarmonics;++i){
        key.bits[i]=std::bit_cast<uint32_t>(amplitudes[i]);
        key.bits[i+kEditableHarmonics]=std::bit_cast<uint32_t>(phases[i]);
    }
    auto& cache=tableCache();
    std::scoped_lock lock(cache.mutex);
    if(const auto it=cache.banks.find(key);it!=cache.banks.end())
        return it->second;
    // Keep several MB of tables available across note releases. The last
    // owner of a playing voice's bank must not disappear on the audio thread:
    // only evict cache-only entries, with use_count() == 1.
    constexpr size_t kCachedBankLimit=192;
    if(cache.banks.size()>=kCachedBankLimit){
        for(auto it=cache.banks.begin();
            it!=cache.banks.end()&&cache.banks.size()>=kCachedBankLimit;){
            if(it->second.use_count()==1)it=cache.banks.erase(it);
            else ++it;
        }
    }
    auto writable=std::make_shared<SpectralWaveTables>();
    buildSpectralTables(*writable,amplitudes,phases);
    const SharedSpectralBank prepared=writable;
    cache.banks.emplace(std::move(key),prepared);
    return prepared;
}
SharedTemperedBank cachedTemperedBank(const HarmonicBank& amplitudes,
                                      const HarmonicBank& phases){
    SpectralKey key;
    for(size_t i=0;i<kEditableHarmonics;++i){
        key.bits[i]=std::bit_cast<uint32_t>(amplitudes[i]);
        key.bits[i+kEditableHarmonics]=std::bit_cast<uint32_t>(phases[i]);
    }
    // Separate cache: identical coefficients in Natural and ET are not
    // interchangeable. Retain ownership off the audio thread.
    static std::mutex mutex;
    static std::unordered_map<SpectralKey,SharedTemperedBank,SpectralKeyHash> banks;
    std::scoped_lock lock(mutex);
    if(const auto it=banks.find(key);it!=banks.end())return it->second;
    constexpr size_t limit=32;
    if(banks.size()>=limit){
        for(auto it=banks.begin();it!=banks.end()&&banks.size()>=limit;){
            if(it->second.use_count()==1)it=banks.erase(it);
            else ++it;
        }
    }
    auto bank=buildTemperedBank(amplitudes,phases);
    banks.emplace(std::move(key),bank);
    return bank;
}
SharedTemperedBank preparedTemperedBank(Wave wave,const HarmonicBank& amplitudes,
                                      const HarmonicBank& phases,bool customAuthored){
    if(isTextureWave(wave))return {};
    return cachedTemperedBank(
        wave==Wave::Custom&&customAuthored?amplitudes:presetWaveHarmonics(wave),
        wave==Wave::Custom&&customAuthored?phases:presetWavePhases(wave));
}
SharedSpectralBank preparedTonalBank(Wave wave,
                                    const HarmonicBank& amplitudes,
                                    const HarmonicBank& phases,
                                    bool customAuthored){
    if(isTextureWave(wave))return {};
    return cachedSpectralBank(
        wave==Wave::Custom&&customAuthored?amplitudes:presetWaveHarmonics(wave),
        wave==Wave::Custom&&customAuthored?phases:presetWavePhases(wave));
}
}

void prepareDspPatchWaveforms(DspPatch& patch){
    for(size_t i=0;i<patch.ops.size();++i){
        const auto& op=patch.ops[i];
        if(!op.enabled)continue;
        auto& primary=patch.spectralBanks.primary[i];
        auto& alternate=patch.spectralBanks.alternate[i];
        auto& primaryEt=patch.spectralBanks.primaryEt[i];
        auto& alternateEt=patch.spectralBanks.alternateEt[i];
        primary.reset();alternate.reset();primaryEt.reset();alternateEt.reset();
        if(op.equalTempered)
            primaryEt=preparedTemperedBank(op.wave,op.harm,op.harmPhase,op.hasHarm);
        else
            primary=preparedTonalBank(op.wave,op.harm,op.harmPhase,op.hasHarm);
        const Wave alt=effectiveWaveMorph(op);
        const bool sameProfile=alt==op.wave&&!(alt==Wave::Custom&&op.hasHarmMute);
        if(sameProfile&&op.equalTempered==op.equalTemperedMorph){
            alternate=primary;alternateEt=primaryEt;
        }else{
            // If Wave 2 follows Wave 1's shape, retain its coefficients
            // even when only the temperament differs.
            const auto& amplitudes=sameProfile?op.harm:op.harmMute;
            const auto& phases=sameProfile?op.harmPhase:op.harmMutePhase;
            const bool authored=sameProfile?op.hasHarm:op.hasHarmMute;
            if(op.equalTemperedMorph)
                alternateEt=preparedTemperedBank(alt,amplitudes,phases,authored);
            else
                alternate=preparedTonalBank(alt,amplitudes,phases,authored);
        }
    }
}

// Morphing a filter type means CROSSFADE, not running two effects
// serially or summing two full-volume outputs.
std::array<float,3> evolvingShapeWeights(
    const std::array<FilterShape,kMaxOperatorPoints>& shapes,
    const std::array<float,kMaxOperatorPoints>& transitions,
    const OperatorPoint* points,int count,float position) noexcept {
    std::array<float,3> weights{};
    if(count<1){weights[1]=1;return weights;}
    const auto shapeIndex=[&](int i){
        return std::clamp(static_cast<int>(shapes[static_cast<size_t>(i)]),0,2);
    };
    if(position<=points[0].time){
        weights[shapeIndex(0)]=1;return weights;
    }
    for(int i=1;i<count;++i){
        if(position<=points[i].time){
            const int a=shapeIndex(i-1),b=shapeIndex(i);
            if(a==b){weights[a]=1;return weights;}
            const float begin=points[i-1].time+
                (points[i].time-points[i-1].time)*
                std::clamp(transitions[static_cast<size_t>(i)],0.0f,.95f);
            const float f=std::clamp((position-begin)/
                std::max(.000001f,points[i].time-begin),0.0f,1.0f);
            weights[a]=1-f;weights[b]=f;return weights;
        }
    }
    weights[shapeIndex(count-1)]=1;return weights;
}
float evolvingFrequency(float norm) noexcept {
    return 40.0f*std::pow(450.0f,std::clamp(norm,0.0f,1.0f));
}
// Moving segment search retains the exact original interpolation formula.
// Only monotonic envelope time positions reach this function; the visible
// B/V/M curves use an equivalent separate forward cursor below.
float movingEnvelopeValue(const OperatorPoint* points,size_t count,float x,
                          float fallback,uint8_t& cursor) noexcept {
    if(!count)return fallback;
    if(x<=points[0].time)return points[0].value;
    while(cursor<count&&x>points[cursor].time)++cursor;
    if(cursor>=count)return points[count-1].value;
    const auto& a=points[cursor-1];
    const auto& b=points[cursor];
    const float t=std::clamp((x-a.time)/
        std::max(.000001f,b.time-a.time),0.0f,1.0f);
    return curveSegment(t,a.value,b.value,b.midpoint,b.handleActive,b.handleValue);
}

void SpectrachordVoice::PointEnvState::reset(const OperatorCurve& c,bool retainFinal) noexcept {
    curve=c;age=0;releaseAge=0;releaseStart=0;value=0;releasing=false;done=false;
    attackSegment=1;releaseSegment=1;
    holdLast=retainFinal;
}
void SpectrachordVoice::PointEnvState::noteOff() noexcept {
    // Note-off always begins release, whether sustain is infinite
    // or the timeline is still advancing toward its timed release gate.
    if(releasing||done||!curve.enabled||!curve.count)return;
    releaseStart=value;releaseAge=0;releasing=true;
    releaseSegment=1;
}
float SpectrachordVoice::PointEnvState::next(float sr) noexcept {
    if(done||!curve.enabled||!curve.count)
        return holdLast&&curve.count?curve.points[curve.count-1].value:0.0f;
    const auto* pts=curve.points.data();
    const int last=static_cast<int>(curve.count)-1;
    const int pivot=std::clamp(static_cast<int>(curve.releaseIndex),0,last);
    const float dt=1.0f/std::max(8000.0f,sr);
    // Infinite sustain pauses the timeline at the S marker. Dynamic
    // sustain follows the authored shape up to R, then automatically
    // enters the very same release used by an early note-off.
    if(!releasing&&!curve.sustain&&age>=pts[pivot].time){
        value=operatorCurveValue(pts,curve.count,pts[pivot].time,0);
        noteOff();
    }
    if(releasing){
        const float total=pts[last].time-pts[pivot].time;
        if(total<=0||releaseAge>=total){
            done=true;value=holdLast?pts[last].value:0;
            return value;
        }
        // Evaluate the complete authored release curve (including X
        // handles and intermediate points), then smoothly offset it
        // from its authored start to this note's actual release value.
        // The offset fades to zero at the terminal point: early
        // note-off cannot jump toward a later node's absolute value.
        const float authoredTime=pts[pivot].time+releaseAge;
        const float authored=movingEnvelopeValue(pts+pivot,
            static_cast<size_t>(last-pivot+1),authoredTime,pts[pivot].value,
            releaseSegment);
        const float remaining=1.0f-releaseAge/total;
        value=authored+(releaseStart-pts[pivot].value)*remaining;
        releaseAge+=dt;
    }else{
        value=movingEnvelopeValue(pts,curve.count,
            std::min(age,pts[pivot].time),0,attackSegment);
        age+=dt;
    }
    return value;
}
void SpectrachordVoice::Biquad::configureLowpass(
    float freq,float q,float sr) noexcept {
    freq=std::clamp(freq,20.0f,sr*.45f);
    q=std::max(.05f,q);
    const float w0=kTwoPi*freq/sr;
    const float c=std::cos(w0),sn=std::sin(w0),alpha=sn/(2*q);
    const float inv=1.0f/(1+alpha);
    b0=(1-c)*.5f*inv;b1=(1-c)*inv;b2=b0;
    a1=-2*c*inv;a2=(1-alpha)*inv;
}
void SpectrachordVoice::Biquad::configurePeak(float freq,float q,float gainDb,float sr) noexcept {
    // RBJ Audio EQ Cookbook peaking EQ, with a0 normalization.
    freq=std::clamp(freq,20.0f,sr*.45f);
    q=std::clamp(q,.3f,12.0f);
    const float a=std::pow(10.0f,std::clamp(gainDb,-18.0f,18.0f)/40.0f);
    const float w0=kTwoPi*freq/sr,c=std::cos(w0),alpha=std::sin(w0)/(2.0f*q);
    const float na0=1.0f+alpha/a,inv=1.0f/na0;
    b0=(1.0f+alpha*a)*inv;
    b1=(-2.0f*c)*inv;
    b2=(1.0f-alpha*a)*inv;
    a1=(-2.0f*c)*inv;
    a2=(1.0f-alpha/a)*inv;
}
// RBJ bell/low-shelf/high-shelf filters. Q means bell bandwidth for Bell,
// or slope for the two shelving types. All three paths use the same sampled
// input and are crossfaded with normalized weights; they never cascade.
void SpectrachordVoice::Biquad::configureEvolving(
    FilterShape shape,const EvolvingFilterMath& common) noexcept {
    // Same sample, same parameters: reuse identical RBJ mathematical terms.
    const float A=common.amplitude,c=common.cosine;
    float nb0=1,nb1=0,nb2=0,na0=1,na1=0,na2=0;
    if(shape==FilterShape::Bell){
        const float alpha=common.bellAlpha;
        nb0=1+alpha*A;nb1=-2*c;nb2=1-alpha*A;
        na0=1+alpha/A;na1=-2*c;na2=1-alpha/A;
    }else{
        const float root=common.shelfRoot;
        if(shape==FilterShape::LowShelf){
            nb0=A*((A+1)-(A-1)*c+root);
            nb1=2*A*((A-1)-(A+1)*c);
            nb2=A*((A+1)-(A-1)*c-root);
            na0=(A+1)+(A-1)*c+root;
            na1=-2*((A-1)+(A+1)*c);
            na2=(A+1)+(A-1)*c-root;
        }else{
            nb0=A*((A+1)+(A-1)*c+root);
            nb1=-2*A*((A-1)+(A+1)*c);
            nb2=A*((A+1)+(A-1)*c-root);
            na0=(A+1)-(A-1)*c+root;
            na1=2*((A-1)-(A+1)*c);
            na2=(A+1)-(A-1)*c-root;
        }
    }
    const float inv=1.0f/std::max(1e-9f,na0);
    b0=nb0*inv;b1=nb1*inv;b2=nb2*inv;
    a1=na1*inv;a2=na2*inv;
}
float SpectrachordVoice::Biquad::process(float x) noexcept {const float y=b0*x+z1;z1=b1*x-a1*y+z2;z2=b2*x-a2*y;return y;}

float SpectrachordVoice::midiHz(float midi) noexcept {return 440*std::pow(2.0f,(midi-69)/12.0f);}
float SpectrachordVoice::clamp01(float v) noexcept {return std::clamp(v,0.0f,1.0f);}
float SpectrachordVoice::curveValue(const DspCurve& c,float step,float fallback) noexcept {
    if(c.count==0)return fallback;
    if(c.count==1||step<=c.points[0].step)return c.points[0].value;
    const auto* end=c.points+c.count;
    const auto* b=std::lower_bound(c.points+1,end,step,
        [](const DspCurvePoint& p,float t){return p.step<t;});
    if(b==end)return c.points[c.count-1].value;
    const auto& a=*(b-1);
    const float k=(step-a.step)/std::max(1.0e-6f,b->step-a.step);
    return curveSegment(k,a.value,b->value,b->midpoint,b->handleActive,b->handleValue);
}
float SpectrachordVoice::curveValueForward(
    const DspCurve& c,float step,float fallback,size_t& cursor) noexcept {
    if(c.count==0)return fallback;
    if(c.count==1||step<=c.points[0].step)return c.points[0].value;
    // Samples in a voice have increasing step positions, even across a
    // release. Avoid re-searching earlier points, but interpolate each sample.
    while(cursor<c.count&&step>c.points[cursor].step)++cursor;
    if(cursor>=c.count)return c.points[c.count-1].value;
    const auto& a=c.points[cursor-1];
    const auto& b=c.points[cursor];
    const float k=(step-a.step)/std::max(1.0e-6f,b.step-a.step);
    return curveSegment(k,a.value,b.value,b.midpoint,b.handleActive,b.handleValue);
}
float SpectrachordVoice::cachedResponse(
    const OperatorResponse& curve,float input,ResponseCache& cache) noexcept {
    // Compare the complete 32-bit float input, not a quantized B/V/M value.
    // Any change, however small, is reevaluated on the current sample.
    const uint32_t bits=std::bit_cast<uint32_t>(input);
    if(cache.valid&&cache.inputBits==bits)return cache.output;
    const float value=operatorCurveValue(curve.points.data(),curve.count,input,input);
    cache={bits,value,true};
    return value;
}
float SpectrachordVoice::curveMean(const DspCurve& c,float fallback) noexcept {
    if(c.count==0)return fallback;float sum=0;for(size_t i=0;i<c.count;++i)sum+=c.points[i].value;return sum/static_cast<float>(c.count);
}
void SpectrachordVoice::prepare(float sr) noexcept {
    sampleRate_=std::max(8000.0f,sr);
    // Refresh these constants if Android reopens the audio stream with a
    // different sample rate while a voice still exists.
    fourMsSmoothing_=1.0f-std::exp(-1.0f/(sampleRate_*.004f));
    peakSmoothing_=std::min(1.0f,1.0f/(sampleRate_*.004f));
}

void SpectrachordVoice::start(int32_t id,const DspPatch& patch,int midi,float pressure,uint64_t gateSamples,float samplesPerStep,const VoiceAutomation& automation) noexcept {
    id_=id;patch_=patch;midi_=midi;
    // Patch tuning and audio sample rate stay fixed for this voice. These
    // expensive constants can be prepared once without caching live B/V/M.
    fourMsSmoothing_=1.0f-std::exp(-1.0f/(sampleRate_*.004f));
    peakSmoothing_=std::min(1.0f,1.0f/(sampleRate_*.004f));
    for(size_t i=0;i<patch_.ops.size();++i){
        const auto& operatorPatch=patch_.ops[i];
        fixedSemitoneScale_[i]=std::pow(2.0f,operatorPatch.semitoneOffset/12.0f);
        fixedDetuneScale_[i]=std::pow(2.0f,operatorPatch.detuneCents/1200.0f);
        fixedMorphRatio_[i]=std::clamp(operatorPatch.waveMorphRatio,0.125f,16.0f);
    }
    keyMapValue_=normalizedKeyMap(midi,patch.keyMapLow,patch.keyMapHigh);
    velocity_=clamp01(pressure);liveGain_=1.0f;active_=true;automation_=automation;
    gateSamples_=gateSamples;autoRelease_=gateSamples>0;elapsedSamples_=0;samplesPerStep_=std::max(1.0f,samplesPerStep);
    // M is always supplied; an unedited line is explicitly M=0, never
    // a request to bypass an operator or FX modulation route.
    modActive_=true;velocityCurveActive_=automation_.velocity.count>0;
    bendSegment_=velocitySegment_=modSegment_=1;
    opResponseCache_={};
    pairResponseCache_={};
    filterResponseCache_={};
    ampResponseCache_={};
    modValue_=curveValue(automation_.mod,0,0);
    masterAmpTimeline_.reset(patch_.masterAmpCurve,false);
    fixedUnison_=clamp01(patch_.unison);
    if(patch_.unisonCurve.enabled&&patch_.unisonCurve.count>=2){
        unisonTimeline_.reset(patch_.unisonCurve,true);
        unisonSmoothed_=std::clamp(patch_.unisonCurve.points[0].value,0.0f,1.0f);
    }else unisonSmoothed_=fixedUnison_;
    rng_^=static_cast<uint32_t>(id*747796405u+midi*2891336453u);
    noiseSeed_=rng_?rng_:0x91e10da5u;
    phase_={};morphPhase_={};noiseCursor_={};lastOp_={};lfoPhase_=0;lfoAge_=0;peak_.reset();peakReady_=false;
    // Tables were generated once off the audio callback during patch
    // preparation. Here only per-note phase state is initialized.
    for(size_t i=0;i<kOperatorCount;++i){
        const auto& o=patch_.ops[i];
        if(!o.enabled||!o.randomPhase||o.randomPhaseDegrees<=0.0f||
           isTextureWave(o.wave))continue;
        if(rng_==0)rng_=0x91e10da5u;
        for(int u=0;u<2;++u){
            rng_^=rng_<<13;rng_^=rng_>>17;rng_^=rng_<<5;
            // +/-degrees about the previous zero-phase start. Wrap negatives
            // into [0,2pi), preserving a shared base phase for custom partials.
            const float unit=static_cast<float>(rng_>>8)/16777216.0f;
            float angle=(unit*2.0f-1.0f)*
                (std::clamp(o.randomPhaseDegrees,0.0f,180.0f)*
                 (kTwoPi/360.0f));
            if(angle<0.0f)angle+=kTwoPi;
            phase_[i][u]=angle;
        }
    }
    morphPhase_=phase_;
    etPhase_={};etMorphPhase_={};
    for(size_t i=0;i<kOperatorCount;++i){
        if(!patch_.spectralBanks.primaryEt[i]&&!patch_.spectralBanks.alternateEt[i])continue;
        for(int u=0;u<2;++u)for(size_t pc=0;pc<kEtPitchClasses;++pc){
            const double phase=wrapEtPhase(static_cast<double>(phase_[i][u])*kEtClassRatios[pc]);
            etPhase_[i][u][pc]=phase;
            etMorphPhase_[i][u][pc]=phase;
        }
    }
    constantQShape_=-1;
    if(patch_.filter.evolving.configured){
        // Two Q lanes with one unchanged shape do not require a per-sample
        // time search for their *shape*. Their Q numeric values and every
        // B/V/M expression route still update on every sample.
        const auto& lanes=patch_.filter.evolving.lanes;
        if(lanes[2].curve.count>0&&lanes[5].curve.count>0){
            const auto candidate=lanes[2].shape[0];
            bool same=true;
            for(const int laneIndex:{2,5}){
                for(size_t i=0;i<lanes[laneIndex].curve.count;++i)
                    if(lanes[laneIndex].shape[i]!=candidate)same=false;
            }
            if(same)constantQShape_=static_cast<int>(candidate);
        }
        for(int k=0;k<6;++k)
            filterTimeline_[k].reset(patch_.filter.evolving.lanes[k].curve,true);
        for(auto& b:evolvingFilterBiquads_)b.reset();
        for(auto& bank:slopeLowpasses_)for(auto& b:bank)b.reset();
        slopeGainSmoothed_.fill(1.0f);slopeGainTarget_.fill(1.0f);
        slopeUpdateCounter_=0;
        filterFrequencySmoothed_=evolvingFrequency(patch_.filter.evolving.lanes[0].curve.points[0].value);
        filterGainSmoothed_=(patch_.filter.evolving.lanes[1].curve.points[0].value*2-1)*24;
        filterQSmoothed_=patch_.filter.evolving.lanes[2].curve.points[0].value;
        filterShapeSmoothed_={0,1,0};
    }
    // Every operator can select Hiss. Its pitch-responsive noise filter
    // has independent state; ordinary Noise always remains raw white noise.
    for(auto& pair:hissState_)pair.fill(0.0f);
    textureState_={};
    for(size_t i=0;i<kOperatorCount;++i){
        opVolume_[i].reset(patch_.ops[i].volumeCurve);
        opPitch_[i].reset(patch_.ops[i].pitchCurve);
        opMorphVolume_[i].reset(patch_.ops[i].volumeMorphCurve);
        opMorphPitch_[i].reset(patch_.ops[i].pitchMorphCurve);
    }
}
void SpectrachordVoice::release() noexcept {
    if(!active_)return;
    autoRelease_=false;
    for(size_t i=0;i<kOperatorCount;++i){
        opVolume_[i].noteOff();opPitch_[i].noteOff();
        opMorphVolume_[i].noteOff();opMorphPitch_[i].noteOff();
    }
    if(patch_.filter.evolving.configured)
        for(auto& env:filterTimeline_)env.noteOff();
    if(patch_.unisonCurve.enabled&&patch_.unisonCurve.count>=2)
        unisonTimeline_.noteOff();
    if(patch_.masterAmpCurve.enabled&&patch_.masterAmpCurve.count>=2)
        masterAmpTimeline_.noteOff();
}
void SpectrachordVoice::kill() noexcept {active_=false;id_=-1;autoRelease_=false;}

float SpectrachordVoice::noise() noexcept {uint32_t x=rng_;x^=x<<13;x^=x>>17;x^=x<<5;rng_=x;return static_cast<float>(x)/2147483648.0f-1.0f;}
float SpectrachordVoice::hissSample(size_t index,int unisonVoice,float pitchHz) noexcept {
    // Lowpass-shaped white noise: pitch, ratio, semitone, bend and detune
    // set the spectral bandwidth. It works on ANY patch, not cymbals only.
    // The coefficient is algebraic for cheap, continuous pitch response.
    const float cutoff=std::clamp(pitchHz*8.5f,100.0f,sampleRate_*0.42f);
    const float omega=kTwoPi*cutoff;
    const float alpha=omega/(omega+sampleRate_);
    float& filtered=hissState_[index][static_cast<size_t>(unisonVoice)];
    filtered+=alpha*(noise()-filtered);
    return filtered;
}
float SpectrachordVoice::textureSample(
    Wave wave,const TextureParams& params,bool pitched,size_t index,
    int unisonVoice,bool alternate,float pitchHz,float oscillatorPhase,
    float phaseOffset,bool modulatedCarrier,float nominalFrequency) noexcept {
    // Every texture is evaluated by its existing procedural generator.
    // Only the FM/PM carrier path provides alternate frequency/phase inputs.
    const float base=pitched?pitchHz:
        ((modulatedCarrier||alternate)?115.0f*pitchHz/
            std::max(1.0f,nominalFrequency):115.0f);
    const auto timeNoise=[&]()->float {
        auto& cursor=noiseCursor_[index][static_cast<size_t>(unisonVoice)]
                                 [alternate?1u:0u];
        const float factor=pitched?8.5f:16.0f;
        const double t=cursor+static_cast<double>(phaseOffset/kTwoPi*factor);
        const double integer=std::floor(t);
        const uint32_t cell=static_cast<uint32_t>(static_cast<int64_t>(integer));
        float q=static_cast<float>(t-integer);
        q=q*q*(3.0f-2.0f*q);
        const uint32_t seed=noiseSeed_^static_cast<uint32_t>(
            (index+1)*0x9e3779b9u+(unisonVoice+1)*0x85ebca6bu+
            (alternate?0xc2b2ae35u:0u));
        const float a=noiseCell(cell,seed),b=noiseCell(cell+1u,seed);
        cursor+=static_cast<double>(base)*factor/sampleRate_;
        return a+(b-a)*q;
    };
    if(wave==Wave::Hiss||wave==Wave::Noise){
        if(!modulatedCarrier){
            if(pitched||wave==Wave::Hiss)return hissSample(index,unisonVoice,pitchHz);
            return noise(); // bit-identical CF/RM historical Noise path
        }
        const float sample=timeNoise();
        if(!pitched&&wave!=Wave::Hiss)return sample;
        const float cutoff=std::clamp(std::fabs(pitchHz)*8.5f,
                                     100.0f,sampleRate_*0.42f);
        const float omega=kTwoPi*cutoff;
        const float alpha=omega/(omega+sampleRate_);
        float& filtered=hissState_[index][static_cast<size_t>(unisonVoice)];
        filtered+=alpha*(sample-filtered);
        return filtered;
    }
    auto& state=textureState_[index][static_cast<size_t>(unisonVoice)]
                              [alternate?1u:0u];
    const bool custom=wave==Wave::TextureCustom;
    const float density=custom?params.density:0.55f;
    const float size=custom?params.size:0.38f;
    const float color=custom?params.color:0.60f;
    const float resonance=custom?params.resonance:0.5f;
    const float chaos=custom?params.chaos:0.45f;
    const int source=custom?static_cast<int>(params.source):
        (wave==Wave::Grain?1:wave==Wave::Rasp?3:2);
    const float rate=modulatedCarrier?
        std::clamp(base*(0.18f+density*2.0f),
                   -sampleRate_*0.35f,sampleRate_*0.35f):
        std::clamp(base*(0.18f+density*2.0f),5.0f,sampleRate_*0.35f);
    const float pmCycles=phaseOffset/kTwoPi;
    const float pmDelta=modulatedCarrier?pmCycles-state.pmPrevious:0.0f;
    state.pmPrevious=modulatedCarrier?pmCycles:0.0f;
    const float r=source==0&&modulatedCarrier?timeNoise():noise();
    if(source==0){ // colored stochastic excitation
        const float alpha=std::clamp(
            (pitched?std::fabs(base)*(1.0f+color*7.5f):
                120.0f+color*18000.0f)/sampleRate_,0.002f,.48f);
        state.filtered+=alpha*(r-state.filtered);
        return state.filtered*1.8f;
    }
    if(source==1){ // sample-and-hold grains, with adjustable smoothing
        const float grainHz=modulatedCarrier?
            std::clamp(rate*(0.5f+4.0f*(1.0f-size)),
                -sampleRate_*.40f,sampleRate_*.40f):
            std::clamp(rate*(0.5f+4.0f*(1.0f-size)),
                4.0f,sampleRate_*.40f);
        state.phase+=grainHz/sampleRate_+pmDelta;
        if(state.phase>=1.0f||state.phase<0.0f){
            state.phase-=std::floor(state.phase);
            state.held=noise();
        }
        const float smoothing=0.002f+(1.0f-chaos)*size*.35f;
        state.filtered+=smoothing*(state.held-state.filtered);
        return state.held*(1.0f-size*.68f)+state.filtered*size*.68f;
    }
    if(source==2){ // impulse-driven metallic resonators
        state.phase+=rate/sampleRate_+pmDelta;
        if(state.phase>=1.0f||state.phase<0.0f){
            state.phase-=std::floor(state.phase);
            state.ring+=(0.45f+chaos*.55f)*r;
        }
        const float ringHz=modulatedCarrier?
            std::clamp(base*(1.0f+resonance*.6f),
                -sampleRate_*.37f,sampleRate_*.37f):
            std::clamp(base*(1.0f+resonance*.6f),
                1.0f,sampleRate_*.37f);
        const float decay=1.0f-(0.00035f+0.012f*(1.0f-size));
        state.ring=std::clamp(state.ring*decay,-1.0f,1.0f);
        state.color+=ringHz*kTwoPi/sampleRate_;
        if(state.color>=kTwoPi)state.color-=kTwoPi;
        if(state.color<0.0f)state.color+=kTwoPi;
        const float angle=state.color+phaseOffset;
        const float metal=std::sin(angle)+
            .47f*std::sin(angle*1.41421356f)+
            .24f*std::sin(angle*2.7182818f);
        return state.ring*metal*.57f;
    }
    // Stick/slip friction: coherent oscillator with random abrasion.
    const float frictionPhase=pitched?oscillatorPhase:
        (state.phase+=rate/sampleRate_*kTwoPi);
    if(!pitched)state.phase=wrapPhase(state.phase);
    const float angle=frictionPhase+phaseOffset;
    const float edge=std::sin(angle+
        chaos*.8f*r+resonance*.5f*std::sin(angle*3.0f));
    state.filtered+=(.03f+size*.18f)*(r-state.filtered);
    return std::clamp(edge*(.7f+.3f*resonance)+
                      state.filtered*chaos*.55f,-1.0f,1.0f);
}
float SpectrachordVoice::waveSample(
    Wave wave,const SpectralWaveTables& tables,float phase,float frequency) noexcept {
    if(wave==Wave::Noise)return noise();
    // Pick the highest available harmonic-resolution table whose highest
    // partial remains below Nyquist at the actual post-FM frequency.
    const float permitted=(sampleRate_*0.48f)/std::max(0.001f,std::fabs(frequency));
    if(permitted<1.0f)return 0.0f;
    size_t level=0;
    while(level+1<kWaveTableLevels&&
          static_cast<float>(kSynthHarmonics>>level)>permitted)
        ++level;
    const auto& cycle=tables[level];
    const float position=phase*(static_cast<float>(kWaveTableSamples)/kTwoPi);
    const size_t index=std::min(static_cast<size_t>(position),kWaveTableSamples-1);
    const float fraction=std::clamp(position-static_cast<float>(index),0.0f,1.0f);
    const float a=cycle[index],b=cycle[(index+1)&(kWaveTableSamples-1)];
    return a+(b-a)*fraction;
}

float SpectrachordVoice::temperedSample(const TemperedSpectralBank& bank,
    const EtPhases& phases,float frequency,float phaseOffset) noexcept {
    float sum=0.0f;
    unsigned mask=bank.mask;
    while(mask){
        const unsigned pc=std::countr_zero(mask);
        mask&=mask-1;
        const double ratio=kEtClassRatios[pc];
        const double angle=phaseOffset==0.0f?phases[pc]:
            wrapEtPhase(phases[pc]+static_cast<double>(phaseOffset)*ratio);
        sum+=waveSample(Wave::Custom,*bank.branches[pc],
            static_cast<float>(angle),static_cast<float>(frequency*ratio));
    }
    return sum;
}
void SpectrachordVoice::advanceEtPhases(EtPhases& phases,uint16_t activeMask,
    double delta) noexcept {
    unsigned mask=activeMask;
    while(mask){
        const unsigned pc=std::countr_zero(mask);
        mask&=mask-1;
        phases[pc]=wrapEtPhase(phases[pc]+delta*kEtClassRatios[pc]);
    }
}

float SpectrachordVoice::render() noexcept {
    if(!active_)return 0;
    if(autoRelease_&&elapsedSamples_>=gateSamples_)release();
    const float step=static_cast<float>(elapsedSamples_)/samplesPerStep_;
    if(modActive_)modValue_=clamp01(curveValueForward(automation_.mod,step,modValue_,modSegment_));
    const float bend=curveValueForward(automation_.bend,step,0,bendSegment_);
    const float velNow=velocityCurveActive_?clamp01(curveValueForward(automation_.velocity,step,velocity_,velocitySegment_)):1.0f;
    const float velocityGain=velocityCurveActive_?velNow*velNow:1.0f;
    const DspPatch&P=patch_;const float pressure=velocity_;
    const float m=modValue_;
    const float expressionV=velocityCurveActive_?velNow:velocity_;
    // Preserve phase/time advance while avoiding sine when no LFO reaches
    // any DSP destination. An active pitch, amp or filter LFO stays full-rate.
    const float lfo=(P.lfo.target==LfoTarget::None||P.lfo.amount<=0.0f)
        ?0.0f:std::sin(lfoPhase_);
    lfoPhase_+=kTwoPi*std::max(0.05f,P.lfo.rate)/sampleRate_;
    if(lfoPhase_>=kTwoPi)lfoPhase_-=kTwoPi;
    lfoAge_+=1/sampleRate_;const float lfoFade=P.lfo.attack<=0?1:std::min(1.0f,lfoAge_/P.lfo.attack);const float lfoVel=(1-P.lfo.velocitySensitivity)+P.lfo.velocitySensitivity*pressure;
    const float lfoAmount=std::max(0.0f,P.lfo.amount)*lfoFade*lfoVel;const float pitchLfoCents=P.lfo.target==LfoTarget::Pitch?lfo*lfoAmount*60:0;

    const bool dynamicUnison=P.unisonCurve.enabled&&P.unisonCurve.count>=2;
    const float unisonTarget=dynamicUnison?
        clamp01(unisonTimeline_.next(sampleRate_)):clamp01(fixedUnison_);
    const float smoothing=fourMsSmoothing_;
    unisonSmoothed_+=(unisonTarget-unisonSmoothed_)*smoothing;
    const float baseMidi=static_cast<float>(midi_)+P.octave*12+bend;
    // B is evaluated each sample. Share only this sample's played-note
    // frequency across operators whose current pitch envelope equals zero.
    float commonBaseHz=0.0f;
    bool commonBaseHzReady=false;
    const auto playedNoteHz=[&]()->float {
        if(!commonBaseHzReady){
            commonBaseHz=midiHz(baseMidi);
            commonBaseHzReady=true;
        }
        return commonBaseHz;
    };
    const float unison=clamp01(unisonSmoothed_);
    const int uniCount=unison>0.0001f?2:1;
    // A brief beater-driven membrane sweep settles at the unchanged note fundamental.
    const float maxHz=sampleRate_*0.49f;
    float sum=0.0f;
    std::array<float,kOperatorPairs> pairMorph{};
    for(size_t pair=0;pair<kOperatorPairs;++pair){
        if(P.pairs[pair].mix)continue;
        const auto& route=P.pairs[pair].mod;
        const auto& c=route.response;
        const float input=clamp01(c.source==2?keyMapValue_:(c.source==1?m:expressionV));
        pairMorph[pair]=route.enabled?
            clamp01(c.enabled&&c.count>=2?
                cachedResponse(c,input,pairResponseCache_[pair]):input):
            clamp01(P.pairs[pair].morph);
    }
    for(size_t i=0;i<kOperatorCount;++i){
        const auto&op=P.ops[i];if(!op.enabled)continue;
        const float primaryVol=opVolume_[i].next(sampleRate_);
        const float primaryPitch=op.pitchCurve.enabled&&op.pitchCurve.count>1
            ?opPitch_[i].next(sampleRate_):0.0f;
        // All four envelope timelines advance independently. A change to M
        // never retriggers either envelope; only the mix at this instant moves.
        const float secondaryVol=op.volumeMorphCurve.enabled&&op.volumeMorphCurve.count>1
            ?opMorphVolume_[i].next(sampleRate_):primaryVol;
        const float secondaryPitch=op.pitchMorphCurve.enabled&&op.pitchMorphCurve.count>1
            ?opMorphPitch_[i].next(sampleRate_):primaryPitch;
        std::array<float,5> totals{};
        std::array<int,5> counts{};
        if(op.modChannelsConfigured){
            for(size_t channelIndex=0;channelIndex<op.modChannels.size();++channelIndex){
                const auto& channel=op.modChannels[channelIndex];
                if(!channel.enabled)continue;
                const int dest=static_cast<int>(channel.destination);
                if(dest<0||dest>=5)continue;
                const auto& c=channel.response;
                const float input=c.source==2?keyMapValue_:(c.source==1?m:expressionV);
                const float output=c.enabled&&c.count>=2?
                    cachedResponse(c,clamp01(input),opResponseCache_[i][channelIndex]):clamp01(input);
                totals[static_cast<size_t>(dest)]+=clamp01(output);
                ++counts[static_cast<size_t>(dest)];
            }
        }
        // Averaging prevents multiple channels on one destination from
        // multiplying its intensity; destinations with no route are neutral.
        const auto routed=[&](int dest,float neutral){
            return counts[dest]>0?totals[dest]/static_cast<float>(counts[dest]):neutral;
        };
        const float response=routed(0,1.0f);
        const float pitchDepth=routed(1,1.0f);
        const float volMorph=clamp01(routed(2,0.0f));
        const float pitchMorph=clamp01(routed(3,0.0f));
        // The fifth, visible operator destination owns waveform morphing.
        // The retired patch-level MORPH1..6 routes remain stored but no
        // longer change waveform content invisibly.
        const float waveMorph=clamp01(routed(4,0.0f));
        const float env=primaryVol+(secondaryVol-primaryVol)*volMorph;
        const float pitchEnv=(primaryPitch+(secondaryPitch-primaryPitch)*pitchMorph)*pitchDepth;
        const float level=op.level*env*response;
        if(level<=0.000001f)continue;
        const float semitoneScale=fixedSemitoneScale_[i];
        // The former six-by-six FM cross-routing has been removed.
        // All operator phase evolution now follows its authored pitch curve.
        // Bend remains unrestricted except for physical oscillator limits.
        const float unboundedBase=
            (pitchEnv==0.0f?playedNoteHz():midiHz(baseMidi+pitchEnv))*
            op.ratio*semitoneScale;
        const float baseF=std::isfinite(unboundedBase)
            ?std::clamp(unboundedBase,0.001f,maxHz):maxHz;
        float opSum=0;
        for(int u=0;u<uniCount;++u){
            const float uniCents=u?unison*12:0;
            const float cents=op.detuneCents+uniCents+pitchLfoCents;
            // Voice 0 has no unison offset. With pitch LFO disabled its
            // detune factor is fixed, regardless of real-time B/V/M movement.
            // The dynamic path is unchanged for pitch-LFO or second-unison.
            const float detuneFactor=(u==0&&P.lfo.target!=LfoTarget::Pitch)
                ?fixedDetuneScale_[i]:std::pow(2.0f,cents/1200.0f);
            const float unboundedHz=baseF*detuneFactor;
            const float f=std::isfinite(unboundedHz)
                ?std::clamp(unboundedHz,0.001f,maxHz):maxHz;
            float& ph=phase_[i][u];
            float& altPhase=morphPhase_[i][u];
            const float altRatio=fixedMorphRatio_[i];
            const float altFrequency=std::clamp(f*altRatio,0.001f,maxHz);
            const Wave alternate=effectiveWaveMorph(op);
            const auto& secondaryParams=op.waveMorphConfigured?
                op.textureMorph:op.texture;
            const bool secondaryPitched=op.waveMorphConfigured?
                op.textureMorphPitched:op.texturePitched;
            const auto bankSample=[&](Wave wave,
                const SharedSpectralBank& tables,const TextureParams& params,
                bool pitched,bool alternateBank,float frequency,float phase,
                float phaseOffset=0.0f,bool modulatedCarrier=false)->float {
                if(isTextureWave(wave))
                    return textureSample(wave,params,pitched,i,u,alternateBank,
                        frequency,phase,phaseOffset,modulatedCarrier,f);
                return tables?waveSample(wave,*tables,
                    phaseOffset==0.0f?phase:wrapPhase(phase+phaseOffset),
                    frequency):0.0f;
            };
            const auto& primaryEt=P.spectralBanks.primaryEt[i];
            const auto& alternateEt=P.spectralBanks.alternateEt[i];
            const auto primary=[&](float hz,float offset,bool modulation)->float {
                if(primaryEt)return temperedSample(*primaryEt,etPhase_[i][u],hz,offset);
                return bankSample(op.wave,P.spectralBanks.primary[i],
                    op.texture,op.texturePitched,false,hz,ph,offset,modulation);
            };
            const auto secondary=[&](float hz,float phase)->float {
                if(alternateEt)return temperedSample(*alternateEt,
                    altRatio==1.0f?etPhase_[i][u]:etMorphPhase_[i][u],hz);
                return bankSample(alternate,P.spectralBanks.alternate[i],
                    secondaryParams,secondaryPitched,true,hz,phase);
            };
            const auto secondaryPhase=altRatio==1.0f?ph:altPhase;
            float sample=0.0f;
            float phaseFrequency=f;
            switch(op.waveInteraction){
                case WaveInteraction::CF:{
                    // Exactly preserve the historical linear crossfade at
                    // the default 1:1 ratio, including legacy noise PRNG.
                    sample=primary(f,0.0f,false);
                    if(waveMorph>0.0f){
                        const bool distinct=alternate!=op.wave||
                            (alternate==Wave::Custom&&op.hasHarmMute)||
                            (isTextureWave(alternate)&&
                             (op.textureMorphPitched!=op.texturePitched||
                              alternate==Wave::TextureCustom))||
                            altRatio!=1.0f||primaryEt!=alternateEt;
                        if(distinct){
                            const float other=secondary(altFrequency,secondaryPhase);
                            sample+=(other-sample)*waveMorph;
                        }
                    }
                    break;
                }
                case WaveInteraction::RM:{
                    sample=primary(f,0.0f,false);
                    if(waveMorph>0.0f){
                        const float mod=std::clamp(
                            secondary(altFrequency,secondaryPhase),-1.0f,1.0f);
                        sample*=1.0f-waveMorph+waveMorph*mod;
                    }
                    break;
                }
                case WaveInteraction::FM:
                case WaveInteraction::PM:{
                    // Wave 2 is evaluated using its existing formula at its
                    // own oscillator ratio. Its sample is substituted directly
                    // into the carrier's frequency or phase equation.
                    float modulation=0.0f;
                    if(waveMorph>0.0f){
                        modulation=std::clamp(
                            secondary(altFrequency,secondaryPhase),-1.0f,1.0f);
                    }
                    if(op.waveInteraction==WaveInteraction::FM){
                        const float deviation=kWaveInteractionMaxIndex*
                            altFrequency*waveMorph*modulation;
                        // Signed instantaneous frequency is legitimate FM;
                        // a negative value reverses phase accumulation.
                        phaseFrequency=std::clamp(f+deviation,-maxHz,maxHz);
                        sample=primary(phaseFrequency,0.0f,waveMorph>0.0f);
                    }else{
                        const float offset=kWaveInteractionMaxIndex*
                            waveMorph*modulation;
                        sample=primary(f,offset,waveMorph>0.0f);
                    }
                    break;
                }
            }
            opSum+=dynamicUnison&&u==1?sample*unison:sample;
            ph=wrapPhase(ph+kTwoPi*phaseFrequency/sampleRate_);
            // Keep Wave 2 phase continuous even at zero morph depth.
            altPhase=wrapPhase(altPhase+kTwoPi*altFrequency/sampleRate_);
            if(primaryEt||alternateEt){
                // Both banks follow the original phase/ratio semantics,
                // including signed FM frequency and unity-ratio sharing.
                const uint16_t mainMask=static_cast<uint16_t>(
                    (primaryEt?primaryEt->mask:0)|
                    (alternateEt&&altRatio==1.0f?alternateEt->mask:0));
                advanceEtPhases(etPhase_[i][u],mainMask,
                    kEtTwoPi*static_cast<double>(phaseFrequency)/sampleRate_);
                if(alternateEt&&altRatio!=1.0f)
                    advanceEtPhases(etMorphPhase_[i][u],alternateEt->mask,
                        kEtTwoPi*static_cast<double>(altFrequency)/sampleRate_);
            }
        }
        // A localized 1 ms smoothstep removes the potential discontinuity
        // of a random nonzero phase at note-on. Existing operators retain
        // bit-identical onset behavior and their authored envelope shapes.
        if(op.randomPhase&&op.randomPhaseDegrees>0.0f&&
           !isTextureWave(op.wave)){
            const float t=std::clamp(
                static_cast<float>(elapsedSamples_)/
                std::max(1.0f,sampleRate_*.001f),0.0f,1.0f);
            opSum*=t*t*(3.0f-2.0f*t);
        }
        const size_t pair=i%kOperatorPairs;
        const float pairGain=P.pairs[pair].mix?1.0f:
            (i<kOperatorPairs?1.0f-pairMorph[pair]:pairMorph[pair]);
        sum+=opSum/(dynamicUnison?1.0f+unison:static_cast<float>(uniCount))*level*pairGain;
    }
    // A separate, optional bell EQ runs once per voice, BEFORE the primary
    // subtractive filter. Pitch tracking uses the known MIDI fundamental,
    // including pitch bend; no audio pitch detection is necessary.
    if(P.peak.enabled&&!P.filter.evolving.configured){
        const float center=P.peak.followNote
            ?playedNoteHz()*std::clamp(P.peak.ratio,.5f,8.0f)
            :P.peak.frequency;
        const float targetCenter=std::clamp(center,20.0f,sampleRate_*.45f);
        const float targetQ=std::clamp(P.peak.q,.3f,12.0f);
        const float targetGain=std::clamp(P.peak.gainDb,-18.0f,18.0f);
        if(!peakReady_){
            peakCenterSmoothed_=targetCenter;peakQSmoothed_=targetQ;
            peakGainSmoothed_=targetGain;peakReady_=true;
        }else{
            // Four-millisecond coefficient motion avoids zipper noise when
            // M or a live pitch bend moves the resonant center.
            const float t=peakSmoothing_;
            peakCenterSmoothed_+=(targetCenter-peakCenterSmoothed_)*t;
            peakQSmoothed_+=(targetQ-peakQSmoothed_)*t;
            peakGainSmoothed_+=(targetGain-peakGainSmoothed_)*t;
        }
        peak_.configurePeak(peakCenterSmoothed_,peakQSmoothed_,peakGainSmoothed_,sampleRate_);
        sum=peak_.process(sum);
    }
    float filtered=0;
    if(P.filter.evolving.configured){
        const auto& model=P.filter.evolving;
        std::array<float,6> timeline{};
        for(int i=0;i<6;++i)timeline[i]=clamp01(filterTimeline_[i].next(sampleRate_));
        std::array<float,6> modTotal{};
        std::array<int,6> modCount{};
        std::array<float,3> qDirectWeights{};
        for(size_t routeIndex=0;routeIndex<model.mods.size();++routeIndex){
            const auto& route=model.mods[routeIndex];
            if(!route.enabled||route.destination>=6)continue;
            const float input=clamp01(route.response.source==2?keyMapValue_:
                (route.response.source==1?m:expressionV));
            const auto& response=route.response;
            const float value=clamp01(response.enabled&&response.count>=2?
                cachedResponse(response,input,filterResponseCache_[routeIndex]):input);
            modTotal[route.destination]+=value;
            ++modCount[route.destination];
            if(route.destination==2){
                const auto w=evolvingShapeWeights(route.shape,route.transition,
                    response.points.data(),response.count,input);
                for(int s=0;s<3;++s)qDirectWeights[s]+=w[s];
            }
        }
        const auto modded=[&](int dest,float fallback){
            return modCount[dest]?clamp01(modTotal[dest]/modCount[dest]):fallback;
        };
        const float freqNorm=modded(0,timeline[0]+
            (timeline[3]-timeline[0])*modded(3,0));
        const float gainNorm=modded(1,timeline[1]+
            (timeline[4]-timeline[1])*modded(4,0));
        const float qNorm=modded(2,timeline[2]+
            (timeline[5]-timeline[2])*modded(5,0));
        std::array<float,3> weights{};
        if(modCount[2]>0){
            for(int s=0;s<3;++s)weights[s]=qDirectWeights[s]/modCount[2];
        }else if(constantQShape_>=0){
            // Preserve the original morph arithmetic even for two identical
            // shapes: (1-morph)+morph may round differently from literal 1.
            const float morph=modded(5,0);
            weights[static_cast<size_t>(constantQShape_)]=
                1.0f*(1-morph)+1.0f*morph;
        }else{
            const auto readQ=[&](int index){
                const auto& lane=model.lanes[index];
                const auto& state=filterTimeline_[index];
                const auto& curve=lane.curve;
                const float position=state.releasing?
                    curve.points[curve.releaseIndex].time+state.releaseAge:
                    std::min(state.age,curve.points[curve.releaseIndex].time);
                return evolvingShapeWeights(lane.shape,lane.transition,
                    curve.points.data(),curve.count,position);
            };
            const auto primary=readQ(2),alt=readQ(5);
            const float morph=modded(5,0);
            for(int s=0;s<3;++s)
                weights[s]=primary[s]*(1-morph)+alt[s]*morph;
        }
        const float smoothing=fourMsSmoothing_;
        // Smoothing prevents live V/M jumps from clicking and also
        // brings dormant filter paths into transitions continuously.
        // Key Track owns the frequency destination, including its morph
        // and V/M routes, and follows the oscillator's bent MIDI note.
        const float targetHz=model.keyTrack?
            playedNoteHz():evolvingFrequency(freqNorm);
        filterFrequencySmoothed_+=(targetHz-
            filterFrequencySmoothed_)*smoothing;
        filterGainSmoothed_+=((gainNorm*2-1)*24-filterGainSmoothed_)*smoothing;
        filterQSmoothed_+=(qNorm-filterQSmoothed_)*smoothing;
        float weightSum=0;
        for(int s=0;s<3;++s){
            filterShapeSmoothed_[s]+=(weights[s]-filterShapeSmoothed_[s])*smoothing;
            weightSum+=filterShapeSmoothed_[s];
        }
        const float freq=std::clamp(filterFrequencySmoothed_+
            (!model.keyTrack&&P.lfo.target==LfoTarget::Filter?
                lfo*lfoAmount*3000:0.0f),
            20.0f,sampleRate_*.45f);
        // Every sample still updates all three full-rate biquads. Only
        // mathematics identical between their coefficient formulas is shared.
        const float sharedFreq=std::clamp(freq,20.0f,sampleRate_*.45f);
        const float sharedGain=std::clamp(filterGainSmoothed_,-24.0f,24.0f);
        const float sharedW=kTwoPi*sharedFreq/sampleRate_;
        const float A=std::pow(10.0f,sharedGain/40.0f);
        const float c=std::cos(sharedW),sn=std::sin(sharedW);
        const float smoothedQNorm=std::clamp(filterQSmoothed_,0.0f,1.0f);
        const float Q=.3f*std::pow(40.0f,smoothedQNorm);
        const float bellAlpha=sn/(2.0f*Q);
        const float S=.15f+.85f*smoothedQNorm;
        const float shelfAlpha=sn*.5f*
            std::sqrt(std::max(.0001f,(A+1/A)*(1/S-1)+2));
        const float shelfRoot=2*std::sqrt(A)*shelfAlpha;
        const EvolvingFilterMath filterMath{A,c,bellAlpha,shelfRoot};
        float customWeight=0.0f;
        for(int s=0;s<3;++s){
            const float weight=filterShapeSmoothed_[s]/
                std::max(.00001f,weightSum);
            evolvingFilterBiquads_[s].configureEvolving(
                static_cast<FilterShape>(s),filterMath);
            const float out=evolvingFilterBiquads_[s].process(sum);
            // Weighted alternatives, never effects connected in series.
            if(model.slopes[s].enabled)customWeight+=weight;
            else filtered+=out*weight;
        }
        const bool profilesEnabled=model.slopes[0].enabled||
            model.slopes[1].enabled||model.slopes[2].enabled;
        if(profilesEnabled){
            // Eight octave-spaced fourth-order lowpasses produce nine
            // complementary logarithmic bands. A weighted band sum gives
            // an actual magnitude-shaping DSP response; unity weights
            // telescope precisely back to the original dry input.
            // Coefficients and magnitude targets refresh every 32 samples,
            // while the gains themselves smooth every sample.
            if((slopeUpdateCounter_++ & 31u)==0){
                constexpr float edges[8]={-3.5f,-2.5f,-1.5f,-.5f,
                                            .5f,1.5f,2.5f,3.5f};
                for(int i=0;i<8;++i){
                    const float cutoff=std::clamp(
                        freq*std::exp2(edges[i]),20.0f,sampleRate_*.45f);
                    for(auto& b:slopeLowpasses_[i])
                        b.configureLowpass(cutoff,.70710678f,sampleRate_);
                }
                const float gainDb=filterGainSmoothed_;
                const float depth=std::clamp(std::fabs(gainDb)/24.0f,0.0f,1.0f);
                const float bandwidth=1.65f-1.25f*filterQSmoothed_;
                for(int i=0;i<9;++i){
                    const float octaves=static_cast<float>(i)-4.0f;
                    const float position=std::clamp(
                        .5f+octaves/(8.0f*bandwidth),0.0f,1.0f);
                    float weightedMagnitude=0,normalizedWeight=0;
                    for(int s=0;s<3;++s){
                        if(!model.slopes[s].enabled)continue;
                        const auto& curve=model.slopes[s].profile;
                        const float value=std::clamp(operatorCurveValue(
                            curve.points.data(),curve.count,position,1.0f),
                            0.0f,1.0f);
                        const float mask=1.0f-value;
                        const float target=gainDb<0?
                            1.0f-depth*mask:
                            1.0f+depth*(15.84893f-1.0f)*mask;
                        const float weight=std::max(0.0f,filterShapeSmoothed_[s]);
                        weightedMagnitude+=weight*target;
                        normalizedWeight+=weight;
                    }
                    slopeGainTarget_[i]=normalizedWeight>1e-6f?
                        weightedMagnitude/normalizedWeight:1.0f;
                }
            }
            float lowpass[8]{};
            for(int i=0;i<8;++i){
                lowpass[i]=sum;
                for(auto& b:slopeLowpasses_[i])lowpass[i]=b.process(lowpass[i]);
            }
            const float gainSlew=fourMsSmoothing_;
            for(int i=0;i<9;++i)
                slopeGainSmoothed_[i]+=(slopeGainTarget_[i]-
                    slopeGainSmoothed_[i])*gainSlew;
            float custom=sum*slopeGainSmoothed_[8];
            for(int i=0;i<8;++i)
                custom+=lowpass[i]*(slopeGainSmoothed_[i]-
                    slopeGainSmoothed_[i+1]);
            filtered+=custom*customWeight;
        }
    }
    bool anyOperatorAlive=false;
    for(size_t i=0;i<kOperatorCount;++i){
        if(!P.ops[i].enabled||P.ops[i].level<=0)continue;
        const bool primaryCustom=P.ops[i].volumeCurve.enabled&&P.ops[i].volumeCurve.count>1;
        const bool altCustom=P.ops[i].volumeMorphCurve.enabled&&P.ops[i].volumeMorphCurve.count>1;
        anyOperatorAlive|=!opVolume_[i].done||
            (altCustom&&!opMorphVolume_[i].done);
    }
    const float master=clamp01(masterAmpTimeline_.next(sampleRate_));
    if(masterAmpTimeline_.done||!anyOperatorAlive){active_=false;return 0;}
    float ampMod=1.0f,modSum=0.0f;
    int modCount=0;
    for(size_t routeIndex=0;routeIndex<P.ampMods.size();++routeIndex){
        const auto& route=P.ampMods[routeIndex];
        if(!route.enabled||route.count<2)continue;
        const float input=route.source==2?keyMapValue_:
            (route.source==1?m:expressionV);
        modSum+=clamp01(cachedResponse(
            route,clamp01(input),ampResponseCache_[routeIndex]));
        ++modCount;
    }
    if(modCount>0)ampMod=modSum/static_cast<float>(modCount);
    const float gain=P.lfo.target==LfoTarget::Amp?
        std::max(0.0f,1+lfo*lfoAmount*0.5f):1.0f;
    ++elapsedSamples_;
    return filtered*master*ampMod*gain*P.volume*velocityGain*liveGain_;
}

} // namespace aiora
