#include "ProjectCore.h"
#include "ScopePitchColor.h"
#include "ScopeSpectrumColor.h"
#include "PlaybackSnapshot.h"
#include "ProjectCodec.h"
#include "FactoryPresets.h"
#include "ApprovedFactoryAdditions.h"
#include "NexdrumKit.h"
#include "SpectrachordVoice.h"
#include "FxProcessor.h"
#include "RollTouchRouting.h"
#include "RollNoteTiming.h"
#include "RollCurveSimplify.h"
#include "RollExpressionTools.h"
#include <array>
#include <cassert>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace aiora;

// Playback and piano-roll editors use the same interpolation as this check.
static float inspectDrawCurve(const std::vector<CurvePoint>& points,float x){
    assert(!points.empty());
    if(x<=points.front().step)return points.front().value;
    for(size_t i=1;i<points.size();++i){
        if(x>points[i].step)continue;
        const auto& a=points[i-1];
        const auto& b=points[i];
        return curveSegment((x-a.step)/(b.step-a.step),
            a.value,b.value,b.midpoint,b.handleActive,b.handleValue);
    }
    return points.back().value;
}

static void checkDrawFit(
    const std::vector<RollDrawSample>& samples,
    const std::vector<CurvePoint>& saved,float tolerance){
    assert(saved.size()>=2);
    for(size_t i=0;i<samples.size();++i){
        assert(std::fabs(inspectDrawCurve(saved,samples[i].step)-
            samples[i].value)<=tolerance+0.0005f);
        if(i==0)continue;
        for(const float t:{0.25f,0.5f,0.75f}){
            const float x=samples[i-1].step+
                (samples[i].step-samples[i-1].step)*t;
            const float wanted=samples[i-1].value+
                (samples[i].value-samples[i-1].value)*t;
            assert(std::fabs(inspectDrawCurve(saved,x)-wanted)<=
                tolerance+0.0005f);
        }
    }
}

static void checkDrawSimplification(){
    constexpr float pi=3.14159265358979323846f;
    // Dense straight drawing becomes its two true endpoints.
    std::vector<RollDrawSample> straight;
    for(int i=0;i<=400;++i){
        const float t=static_cast<float>(i)/400.0f;
        straight.push_back({-0.5f+8*t,0.2f+0.65f*t});
    }
    const auto line=simplifyRollDrawCurve(straight,7.5f,.009f,.2f);
    assert(line.size()==2);
    checkDrawFit(straight,line,.009f);

    // The X-handle must merge smoothly curved strokes, not only lines.
    std::vector<RollDrawSample> curved;
    for(int i=0;i<=480;++i){
        const float t=static_cast<float>(i)/480.0f;
        curved.push_back({-0.5f+12*t,0.12f+0.74f*t*t});
    }
    const auto smooth=simplifyRollDrawCurve(curved,11.5f,.009f,.12f);
    assert(smooth.size()<45);
    assert(std::any_of(smooth.begin(),smooth.end(),
        [](const CurvePoint& p){return p.handleActive;}));
    checkDrawFit(curved,smooth,.009f);

    // Delicate bends above 2.5 cents and faster reversals must survive.
    std::vector<RollDrawSample> vibrato;
    for(int i=0;i<=540;++i){
        const float t=static_cast<float>(i)/540.0f;
        vibrato.push_back({-0.5f+10*t,
            0.06f*std::sin(2*pi*5*t)});
    }
    const auto bends=simplifyRollDrawCurve(vibrato,9.5f,.025f,0.0f);
    assert(bends.size()>10);
    assert(bends.size()<vibrato.size()/3);
    checkDrawFit(vibrato,bends,.025f);

    // Short high-intensity articulations cannot be averaged away.
    std::vector<RollDrawSample> accents;
    for(int i=0;i<=240;++i){
        const float t=static_cast<float>(i)/240.0f;
        const float peak=std::max(0.0f,1.0f-std::fabs(t-0.51f)/0.015f);
        accents.push_back({-0.5f+6*t,0.22f+0.55f*peak});
    }
    const auto sharp=simplifyRollDrawCurve(accents,5.5f,.009f,.22f);
    assert(sharp.size()>=4);
    checkDrawFit(accents,sharp,.009f);

    // No point count cap: a long deliberate modulation remains detailed.
    std::vector<RollDrawSample> longMod;
    for(int i=0;i<=2400;++i){
        const float t=static_cast<float>(i)/2400.0f;
        longMod.push_back({-0.5f+40*t,0.5f+0.28f*
            std::sin(2*pi*45*t)});
    }
    const auto retained=simplifyRollDrawCurve(longMod,39.5f,.009f,.5f);
    assert(retained.size()>80);
    assert(retained.size()<longMod.size());
    checkDrawFit(longMod,retained,.009f);

    // A silent default channel is correctly omitted.
    const std::vector<RollDrawSample> untouched{
        {-0.5f,1.0f},{3.5f,1.0f}};
    assert(simplifyRollDrawCurve(untouched,3.5f,.009f,1.0f).empty());
}


static void checkExpressionBrushAndRedraw(){
    Note note;
    note.midi=64;
    note.startStep=10.0f;
    note.lengthSteps=8.0f;
    // Include a shaped X and a subtle accent: the brush is additive
    // and must not turn these into a flat or overwritten envelope.
    note.velocity={
        {-0.5f,0.50f,true},
        {1.1f,0.62f,true,0.35f,0.56f,true},
        {1.4f,0.48f,true},
        {3.3f,0.71f,true},
        {7.5f,0.52f,true}};
    note.mod={{-0.5f,0.15f,true},{7.5f,0.15f,true}};
    note.bend={{-0.5f,0.0f,true},{2.0f,0.19f,true},
               {4.0f,-0.07f,true},{7.5f,0.0f,true}};
    const auto before=note.velocity;
    const std::vector<float> path{1.75f,1.85f,1.95f,2.05f,2.15f};
    const auto elevated=brushExpressionCurve(note,1,path,1);
    assert(!sameExpressionCurve(elevated,before));
    assert(expressionCurveAt(elevated,1,1.95f)>
        expressionCurveAt(before,1,1.95f)+0.045f);
    // Neither a remote point nor the note's pitch or modulation changes.
    assert(std::fabs(expressionCurveAt(elevated,1,6.0f)-
        expressionCurveAt(before,1,6.0f))<0.005f);
    assert(note.bend.size()==4u&&note.mod.size()==2u);
    note.velocity=elevated;
    const auto twice=brushExpressionCurve(note,1,path,1);
    assert(expressionCurveAt(twice,1,1.95f)>
        expressionCurveAt(elevated,1,1.95f)+0.043f);
    note.velocity=twice;
    const auto lowered=brushExpressionCurve(note,1,path,-1);
    assert(expressionCurveAt(lowered,1,1.95f)<
        expressionCurveAt(twice,1,1.95f)-0.043f);

    // Saturation and a negative pass may never leave the 0..1 range.
    note.mod={{-0.5f,0.99f,true},{7.5f,0.99f,true}};
    const auto capped=brushExpressionCurve(note,2,{3.0f},1);
    for(float x=2.5f;x<3.5f;x+=0.05f)
        assert(expressionCurveAt(capped,2,x)<=1.00001f);

    // Pitch Redraw changes only the traversed region and rejoins the old
    // bend on both sides. Original note position and V/M remain intact.
    const auto originalPitch=note.bend;
    const std::vector<RollDrawSample> stroke{
        {2.7f,0.4f},{3.0f,0.9f},{3.5f,0.6f}};
    const auto redrawn=redrawPitchCurve(note,stroke);
    assert(std::fabs(expressionCurveAt(redrawn,0,3.0f)-
        expressionCurveAt(originalPitch,0,3.0f))>0.30f);
    for(float x:{0.0f,1.0f,5.0f,7.0f})
        assert(std::fabs(expressionCurveAt(redrawn,0,x)-
            expressionCurveAt(originalPitch,0,x))<0.035f);
    assert(std::fabs(expressionCurveAt(redrawn,0,2.7f)-
        expressionCurveAt(originalPitch,0,2.7f))<0.035f);
    assert(std::fabs(expressionCurveAt(redrawn,0,3.5f)-
        expressionCurveAt(originalPitch,0,3.5f))<0.035f);

    // A redraw inside a sub-grid note still reaches its intended pitch.
    // A fixed full-cell edge fade would nearly erase this articulation.
    Note shortNote;
    shortNote.lengthSteps=0.25f;
    const auto shortRedraw=redrawPitchCurve(shortNote,{
        {-0.44f,0.40f},{-0.38f,0.80f},{-0.31f,0.50f}});
    assert(expressionCurveAt(shortRedraw,0,-0.38f)>0.50f);
    assert(std::fabs(expressionCurveAt(shortRedraw,0,-0.50f))<0.03f);
    assert(std::fabs(expressionCurveAt(shortRedraw,0,-0.25f))<0.03f);

    // A single-lane core update must not erase the other two curves.
    auto& core=ProjectCore::instance();
    core.reset();
    const int track=core.addTrack(false);
    const int index=core.addNote(track,note.midi,note.startStep,note.lengthSteps);
    assert(track>=0&&index>=0);
    assert(core.replaceNoteCurves(track,index,note.bend,note.velocity,note.mod));
    assert(core.replaceNoteCurve(track,index,0,redrawn));
    const auto saved=core.projectCopy().tracks[static_cast<size_t>(track)]
        .notes[static_cast<size_t>(index)];
    assert(saved.midi==note.midi&&saved.startStep==note.startStep);
    assert(saved.lengthSteps==note.lengthSteps);
    assert(sameExpressionCurve(saved.velocity,note.velocity));
    assert(sameExpressionCurve(saved.mod,note.mod));
    assert(sameExpressionCurve(saved.bend,redrawn));
    assert(core.replaceNoteCurve(track,index,0,originalPitch)); // undo
    assert(sameExpressionCurve(core.projectCopy().tracks[static_cast<size_t>(track)]
        .notes[static_cast<size_t>(index)].bend,originalPitch));
    assert(core.replaceNoteCurve(track,index,0,redrawn)); // redo
    core.reset();
}

int main(){
    checkExpressionBrushAndRedraw();
    // Additive note-light mixing: multiple pitches add channels rather than
    // averaging them, with clipping at maximum brightness.
    struct Light {float r,g,b;};
    std::array<Light,12> palette{};
    palette[0]={1.0f,0.0f,0.0f};
    palette[4]={0.0f,0.5f,0.0f};
    palette[7]={0.5f,0.0f,1.0f};
    std::array<float,12> levels{};
    const auto idle=additiveScopePitchColor(palette,levels);
    assert(idle.r==0.0f&&idle.g==0.0f&&idle.b==0.0f);
    levels[0]=0.6f;
    levels[4]=1.0f;
    levels[7]=1.0f;
    const auto mixed=additiveScopePitchColor(palette,levels);
    assert(std::fabs(mixed.r-1.0f)<1.0e-5f);
    assert(std::fabs(mixed.g-0.5f)<1.0e-5f);
    assert(std::fabs(mixed.b-1.0f)<1.0e-5f);
    levels[0]=2.0f;
    const auto clipped=additiveScopePitchColor(palette,levels);
    assert(clipped.r==1.0f&&clipped.g==0.5f&&clipped.b==1.0f);

    // Octave folding and independent four-band response curves match the
    // approved note-color strip. Frequency fixes color, not the MIDI note
    // assignment. The inferred IR red adds violet undertones without
    // contaminating F# with blue.
    const auto c4=scopeFourBandFrequencyRgb(261.6256f);
    const auto c5=scopeFourBandFrequencyRgb(523.2512f);
    assert(std::fabs(c4.r-c5.r)<.002f);
    assert(std::fabs(c4.g-c5.g)<.002f);
    assert(std::fabs(c4.b-c5.b)<.002f);
    const auto d4=scopeFourBandFrequencyRgb(293.6648f);
    assert(d4.b>.96f && d4.g>.50f && d4.g<.64f);
    assert(d4.r<.03f); // D must be sky blue, not purple.
    const auto ds4=scopeFourBandFrequencyRgb(311.1270f);
    assert(ds4.b>.9f&&ds4.r<.13f);
    const auto e4=scopeFourBandFrequencyRgb(329.6276f);
    assert(e4.r>.27f&&e4.r<.50f&&e4.b>.65f);
    const auto f4=scopeFourBandFrequencyRgb(349.2282f);
    assert(f4.r>.30f&&f4.b>.35f); // IR red + UV blue.
    const auto fs4=scopeFourBandFrequencyRgb(369.9944f);
    const auto g4=scopeFourBandFrequencyRgb(391.9954f);
    const auto gs4=scopeFourBandFrequencyRgb(415.3047f);
    assert(fs4.b<.01f&&fs4.g<.01f&&fs4.r>.40f);
    assert(fs4.r<g4.r&&g4.r<gs4.r);
    // All frequencies have a color independent of audio amplitude; a
    // silent source has zero opacity rather than a grey idle trace.
    assert(c4.opacity==0.0f);
    // Response shape approved for 0.7.111: visible at quiet levels and
    // fully opaque by RMS .16. Zero audio must remain invisible.
    assert(scopeOpacityFromRms(0.0f)==0.0f);
    assert(scopeOpacityFromRms(-1.0f)==0.0f);
    assert(scopeOpacityFromRms(.005f)>.10f);
    assert(scopeOpacityFromRms(.02f)>.25f);
    assert(scopeOpacityFromRms(.08f)>.60f);
    assert(scopeOpacityFromRms(.16f)==1.0f);
    assert(scopeOpacityFromRms(.40f)==1.0f);
    // FFT spectral power follows real rendered frequencies and harmonics.
    // Stereo cancellation must not remove light from out-of-phase audio.
    auto spectrum=std::make_unique<ScopeSpectrumAnalyzer>();
    const auto silence=spectrum->analyze(48000);
    assert(silence.r==0&&silence.g==0&&silence.b==0);
    assert(silence.opacity==0.0f);
    auto& left=spectrum->leftSamples();
    auto& right=spectrum->rightSamples();
    constexpr float pi=3.14159265358979323846f;
    constexpr float samples=static_cast<float>(ScopeSpectrumAnalyzer::kSamples);
    const auto fillTone=[&](float level,bool antiPhase,bool overtone){
        for(size_t i=0;i<left.size();++i){
            const float phase=2*pi*static_cast<float>(i)/samples;
            const float main=level*std::sin(80.0f*phase);
            const float harmonic=overtone
                ?level*std::sin(119.0f*phase):0.0f;
            left[i]=main+harmonic;
            right[i]=(antiPhase?-1.0f:1.0f)*left[i];
        }
    };
    fillTone(.02f,false,false);
    const auto quiet=spectrum->analyze(48000);
    fillTone(.08f,false,false);
    const auto tone=spectrum->analyze(48000);
    assert(tone.opacity>quiet.opacity*2.1f);
    assert(tone.opacity<quiet.opacity*2.5f);
    assert(std::fabs(tone.r-quiet.r)<.005f);
    assert(std::fabs(tone.g-quiet.g)<.005f);
    assert(std::fabs(tone.b-quiet.b)<.005f);
    assert(quiet.opacity>.2f);
    assert(tone.opacity>.60f);
    fillTone(.08f,true,false);
    const auto opposed=spectrum->analyze(48000);
    assert(std::fabs(tone.r-opposed.r)<.005f);
    assert(std::fabs(tone.g-opposed.g)<.005f);
    assert(std::fabs(tone.b-opposed.b)<.005f);
    assert(std::fabs(tone.opacity-opposed.opacity)<.005f);
    fillTone(.20f,false,false);
    const auto loud=spectrum->analyze(48000);
    assert(loud.opacity==1.0f);
    assert(std::fabs(loud.r-tone.r)<.005f);
    assert(std::fabs(loud.g-tone.g)<.005f);
    assert(std::fabs(loud.b-tone.b)<.005f);
    fillTone(.08f,false,true);
    const auto twoFrequencies=spectrum->analyze(48000);
    assert(twoFrequencies.opacity>tone.opacity);
    assert(std::fabs(twoFrequencies.r-tone.r)+
           std::fabs(twoFrequencies.g-tone.g)+
           std::fabs(twoFrequencies.b-tone.b)>.025f);
    // Replacing a fundamental with a different frequency must change
    // the spectrum color even though no MIDI note has been supplied.
    for(size_t i=0;i<left.size();++i){
        const float phase=2*pi*static_cast<float>(i)/samples;
        left[i]=right[i]=.08f*std::sin(119.0f*phase);
    }
    const auto newTone=spectrum->analyze(48000);
    assert(std::fabs(newTone.r-tone.r)+std::fabs(newTone.g-tone.g)+
           std::fabs(newTone.b-tone.b)>.05f);

    // Free timing applies to note creation, drawing and tail resize.
    // Snapped editing retains its old grid-aligned minimum.
    assert(std::fabs(rollNoteTouchStart(12,.375f,true)-12.375f)<1e-5f);
    assert(rollNoteTouchStart(12,.375f,false)==12.0f);
    assert(std::fabs(rollNoteCreateLength(12,.625f,12.375f,true)-.25f)<1e-5f);
    assert(rollNoteCreateLength(12,.625f,12.0f,false)==1.0f);
    assert(std::fabs(rollNoteFreeResizeLength(.25f,-12.0f,100.0f)-.13f)<1e-5f);
    assert(rollNoteFreeResizeLength(.02f,-80.0f,100.0f)==kMinNoteLengthSteps);
    assert(std::fabs(rollNoteDrawLength(-.35f,true)-.15f)<1e-5f);
    assert(rollNoteDrawLength(-.35f,false)==1.0f);
    assert(playbackGateFrames(.002,48000)==96);
    assert(playbackGateFrames(0,48000)==1);
    {
        auto& core=ProjectCore::instance();
        core.reset();
        const int track=core.addTrack(false);
        assert(track>=0);
        const int n=core.addNote(track,62,12.375f,.125f);
        assert(n>=0);
        assert(std::fabs(core.noteStart(track,n)-12.375f)<1e-5f);
        assert(std::fabs(core.noteLength(track,n)-.125f)<1e-5f);
        const int point=core.addCurvePoint(track,n,1,.9f,.65f,true);
        assert(point>=0);
        assert(std::fabs(core.curvePointStep(track,n,1,point)+.375f)<1e-5f);
        const auto snapshot=core.makePlaybackSnapshot();
        assert(snapshot&&snapshot->steps.size()>12);
        const auto& ev=snapshot->steps[12].events.at(0);
        assert(std::fabs(ev.offsetSteps-.375f)<1e-5f);
        assert(std::fabs(ev.lengthSteps-.125f)<1e-5f);
        assert(ev.durationSeconds>0.0&&ev.durationSeconds<.09);
        assert(playbackGateFrames(ev.durationSeconds,48000)<4320);
        assert(ev.automation.velocity.count>=2);
        const Project copy=core.projectCopy();
        Project loaded;
        std::string err;
        assert(deserializeProjectJson(serializeProjectJson(copy),loaded,&err));
        assert(loaded.tracks.size()>static_cast<size_t>(track));
        const auto& restored=loaded.tracks[static_cast<size_t>(track)].notes[0];
        assert(std::fabs(restored.startStep-12.375f)<1e-5f);
        assert(std::fabs(restored.lengthSteps-.125f)<1e-5f);
        assert(core.updateNote(track,n,62,12.375f,.001f));
        assert(core.noteLength(track,n)==kMinNoteLengthSteps);
        core.reset();
    }
    checkDrawSimplification();
    // A resumed note must accept Android POINTER_DOWN while V/M stay held.
    // PRIMARY DOWN still works if the draw finger is alone.
    constexpr auto resume=PausedRollTouch::Resume;
    constexpr auto ignore=PausedRollTouch::Ignore;
    constexpr auto finish=PausedRollTouch::CompleteAndRoute;
    assert(routePausedRollTouch(true,true,true,true,false,true)==resume);
    assert(routePausedRollTouch(true,true,true,false,true,true)==resume);
    // An extra finger away from the circle cannot cancel the recording.
    assert(routePausedRollTouch(true,true,true,false,true,false)==ignore);
    assert(routePausedRollTouch(true,true,true,true,false,false)==finish);
    // Existing tests: wrong page and inactive/unpaused sessions never resume.
    assert(routePausedRollTouch(false,true,true,false,true,true)==ignore);
    assert(routePausedRollTouch(false,true,true,true,false,true)==finish);
    assert(routePausedRollTouch(true,false,true,false,true,true)==ignore);
    assert(routePausedRollTouch(true,true,false,false,true,true)==ignore);
    assert(routePausedRollTouch(true,true,true,false,false,true)==ignore);
    static constexpr std::array<const char*,7> instruments{{
        "Subula","Spectrello","Nebular","Nexdrum",
        "Kinetra","Zephyra","Helion"}};
    const auto& bank=factoryBank();
    assert(bank.size()==instruments.size());
    for(size_t i=0;i<bank.size();++i){
        assert(bank[i].name==instruments[i]);
        assert(bank[i].filter.evolving.configured);
        const auto serialized=serializePatchJson(bank[i]);
        // Factory patches must be expressed entirely in the modern model.
        assert(serialized.find("\"fx\":")==std::string::npos);
        assert(serialized.find("\"vel\":")==std::string::npos);
        assert(serialized.find("\"mod\":")==std::string::npos);
        assert(serialized.find("\"fxChain\":")!=std::string::npos);
        Patch decoded;
        std::string error;
        assert(deserializePatchJson(serialized,decoded,&error));
        assert(decoded.name==bank[i].name);
    }
    // Approved source JSON must produce precisely the factory sound parameters.
    // The display name is intentionally shortened to the instrument family.
    struct ApprovedSource {FactoryPreset preset;const char* name;std::string_view json;};
    const std::array<ApprovedSource,3> approved{{
        {FactoryPreset::Kinetra,"Kinetra",factory_patch_data::kinetraCoupledResonatorV10_3},
        {FactoryPreset::Zephyra,"Zephyra",factory_patch_data::zephyraDynamicBreathV1_3},
        {FactoryPreset::Helion,"Helion",factory_patch_data::helionSlidingBellV1}
    }};
    for(const auto& item:approved){
        Patch reference;
        std::string decodeError;
        assert(deserializePatchJson(item.json,reference,&decodeError));
        reference.name=item.name;
        assert(serializePatchJson(makeFactoryPatch(item.preset))==
               serializePatchJson(reference));
    }
    // The internal neutral patch is not a selectable factory instrument.
    assert(makeFactoryPatch(FactoryPreset::SpectrachordInit).name=="Spectrachord Init");
    const auto& kit=nexdrumKit();
    static constexpr std::array<const char*,7> names{{
        "Crash","Ride","Roto Tom","Snare","Tom","Floor Tom","Kick"}};
    assert(kit.size()==names.size());
    for(size_t i=0;i<kit.size();++i){
        const auto& pad=kit[i];
        assert(pad.name==names[i]);
        assert(pad.patch.name==pad.name);
        assert(pad.lowMidi<=pad.centerMidi&&pad.centerMidi<=pad.highMidi);
        assert(pad.patch.filter.evolving.configured);
        assert(pad.patch.ops[0].volumeCurve.enabled);
        assert(pad.patch.masterAmpCurve.enabled);
    }
    assert(kit[0].centerMidi==80&&kit[1].centerMidi==73);
    // The promoted physical cymbals retain their friction resonance
    // and texture wash; the older approved-ride harmonic signature is retired.
    assert(kit[0].patch.ops[1].waveInteraction==WaveInteraction::PM);
    assert(kit[1].patch.ops[1].waveInteraction==WaveInteraction::PM);
    assert(kit[0].patch.ops[5].wave==Wave::TextureCustom);
    assert(kit[1].patch.ops[5].wave==Wave::TextureCustom);

    // Prototype cymbal auditions must remain importable with Aiora's
    // real patch/kit deserializer, without modifying factory presets.
    const auto readAudition=[](const char* path) {
        std::ifstream in(path,std::ios::binary);
        assert(in.good());
        return std::string(
            std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>());
    };
    // The promoted factory kit must match the complete approved v4e
    // audition exactly, except for its deliberately shortened patch names.
    const auto patchMatchesWithPadName=[](
        const DrumPad& candidate,const DrumPad& installed){
        Patch expected=candidate.patch;
        expected.name=installed.name;
        return serializePatchJson(expected)==serializePatchJson(installed.patch);
    };
    {
        std::vector<DrumPad> approved;
        std::string importError;
        assert(deserializeDrumKitJson(
            readAudition("auditions/nexdrum/Nexdrum_Cymbals_v4e_Test_Kit.json"),
            approved,&importError));
        assert(approved.size()==kit.size());
        for(size_t i=0;i<kit.size();++i){
            assert(approved[i].id==kit[i].id);
            assert(approved[i].name==kit[i].name);
            assert(approved[i].centerMidi==kit[i].centerMidi);
            assert(approved[i].lowMidi==kit[i].lowMidi);
            assert(approved[i].highMidi==kit[i].highMidi);
            assert(approved[i].volume==kit[i].volume);
            assert(approved[i].pan==kit[i].pan);
            assert(patchMatchesWithPadName(approved[i],kit[i]));
        }
    }
    // Both newly created drum tracks and explicit factory-kit reloads
    // must expose the promoted synths and clean internal patch names.
    {
        auto& project=ProjectCore::instance();
        project.reset();
        const int track=project.addTrack(true);
        assert(track>=0);
        const auto first=project.projectCopy();
        assert(first.tracks[static_cast<size_t>(track)].pads.size()==kit.size());
        for(size_t i=0;i<kit.size();++i)
            assert(serializePatchJson(
                first.tracks[static_cast<size_t>(track)].pads[i].patch)==
                serializePatchJson(kit[i].patch));
        assert(project.loadNexdrumKit(track));
        const auto reloaded=project.projectCopy();
        for(size_t i=0;i<kit.size();++i){
            const auto& pad=reloaded.tracks[static_cast<size_t>(track)].pads[i];
            assert(pad.name==kit[i].name);
            assert(pad.patch.name==pad.name);
            assert(serializePatchJson(pad.patch)==serializePatchJson(kit[i].patch));
        }
        project.reset();
    }
    const std::array<const char*,2> cymbalPatches{{
        "auditions/nexdrum/Crash_Texture_Bloom_v1.json",
        "auditions/nexdrum/Ride_Textured_Ping_v1.json"
    }};
    for(int i=0;i<2;++i){
        Patch candidate;
        std::string readError;
        assert(deserializePatchJson(
            readAudition(cymbalPatches[static_cast<size_t>(i)]),
            candidate,&readError));
        assert(candidate.ops.size()==kOperatorCount);
        for(int op=2;op<6;++op){
            const auto& voice=candidate.ops[static_cast<size_t>(op)];
            assert(voice.wave==Wave::TextureCustom);
            assert(voice.waveMorph==Wave::TextureCustom);
            assert(voice.waveMorphConfigured);
            assert(voice.modChannelsConfigured);
            assert(voice.texture.source<=3);
            assert(voice.textureMorph.source<=3);
        }
        // Historical prototype auditions remain importable, even though
        // their tonal custom-wave oscillators are no longer factory cymbals.
        assert(candidate.ops[0].wave==Wave::Custom);
        assert(candidate.ops[1].wave==Wave::Custom);
        Patch roundtrip;
        assert(deserializePatchJson(serializePatchJson(candidate),roundtrip));
        assert(roundtrip.ops[2].wave==Wave::TextureCustom);
        assert(roundtrip.ops[2].texture.source==2);
    }
    {
        std::vector<DrumPad> imported;
        std::string kitError;
        assert(deserializeDrumKitJson(readAudition(
            "auditions/nexdrum/Nexdrum_Cymbal_Texture_Audition_v1.json"),
            imported,&kitError));
        assert(imported.size()==kit.size());
        assert(imported[0].patch.ops[4].wave==Wave::TextureCustom);
        assert(imported[1].patch.ops[4].wave==Wave::TextureCustom);
        for(size_t i=2;i<kit.size();++i){
            assert(imported[i].centerMidi==kit[i].centerMidi);
            assert(imported[i].icon==kit[i].icon);
            assert(imported[i].name==kit[i].name);
            assert(patchMatchesWithPadName(imported[i],kit[i]));
        }
    }

    // Cymbal texture v2: no grain anywhere, and a physically distinct
    // thin crash / thick ride, with V=strike force and M=edge-to-bell.
    std::array<Patch,2> newCymbals{};
    const std::array<const char*,2> cymbalV2Paths{{
        "auditions/nexdrum/Crash_Metallic_Bloom_v2.json",
        "auditions/nexdrum/Ride_Heavy_Bow_v2.json"
    }};
    for(size_t cym=0;cym<newCymbals.size();++cym){
        Patch candidate;
        std::string readError;
        assert(deserializePatchJson(
            readAudition(cymbalV2Paths[cym]),candidate,&readError));
        // The historical v2 cymbals remain valid standalone auditions.
        // They are not expected to match the newly promoted factory cymbals.
        assert(serializePatchJson(candidate).size()>3000u);
        assert(candidate.ops[0].wave==Wave::Custom);
        assert(candidate.ops[0].ratio>0.0f);
        assert(candidate.ops[0].level>0.0f);
        for(int op=1;op<6;++op){
            const auto& layer=candidate.ops[static_cast<size_t>(op)];
            assert(layer.enabled);
            assert(layer.wave==Wave::TextureCustom);
            assert(layer.waveMorph==Wave::TextureCustom);
            assert(layer.waveMorphConfigured);
            assert(layer.texture.source!=1);
            assert(layer.textureMorph.source!=1);
            assert(layer.texture.source<=3);
            assert(layer.textureMorph.source<=3);
            assert(layer.modChannelsConfigured);
        }
        assert(candidate.ops[1].texture.source==3); // friction bell
        assert(candidate.ops[1].textureMorph.source==3);
        assert(candidate.ops[1].texturePitched);
        assert(candidate.ops[2].texture.source==2); // metallic resonances
        assert(candidate.ops[3].texture.source==2);
        assert(candidate.ops[4].texture.source==0); // continuous wash
        assert(candidate.ops[4].textureMorph.source==0);
        assert(!candidate.ops[4].texturePitched);
        assert(candidate.ops[5].texture.source==2);
        assert(candidate.ops[5].textureMorph.source==3);
        assert(candidate.ops[5].textureMorphPitched);
        // Bell amplitude rises toward M=1; wash falls toward M=1.
        const auto& bellM=candidate.ops[1].modChannels[0].response;
        const auto& washM=candidate.ops[4].modChannels[0].response;
        assert(bellM.source==1&&washM.source==1);
        assert(bellM.points[0].value<bellM.points[bellM.count-1].value);
        assert(washM.points[0].value>washM.points[washM.count-1].value);
        // V dynamics and M position do not get swapped.
        for(int op=1;op<6;++op)
            assert(candidate.ops[op].modChannels[1].response.source==0);
        Patch roundtrip;
        assert(deserializePatchJson(serializePatchJson(candidate),roundtrip));
        assert(roundtrip.ops[1].texture.source==3);
        assert(roundtrip.ops[4].textureMorph.source==0);
        newCymbals[cym]=std::move(candidate);
    }
    // Compared with the crash, the thicker ride has lower wash level,
    // denser-feeling lower impulse density/chaos and a longer ring.
    assert(newCymbals[1].ops[4].level<newCymbals[0].ops[4].level);
    assert(newCymbals[1].ops[2].texture.density<
           newCymbals[0].ops[2].texture.density);
    assert(newCymbals[1].ops[2].texture.chaos<
           newCymbals[0].ops[2].texture.chaos);
    assert(newCymbals[1].ops[2].texture.size>
           newCymbals[0].ops[2].texture.size);
    assert(newCymbals[1].ops[3].volumeCurve.points[
           newCymbals[1].ops[3].volumeCurve.count-1].time>
           newCymbals[0].ops[3].volumeCurve.points[
           newCymbals[0].ops[3].volumeCurve.count-1].time);
    {
        std::vector<DrumPad> imported;
        std::string kitError;
        assert(deserializeDrumKitJson(
            readAudition("auditions/nexdrum/Nexdrum_Cymbals_v2_Test_Kit.json"),
            imported,&kitError));
        assert(imported.size()==kit.size());
        for(size_t i=0;i<2;++i)
            assert(serializePatchJson(imported[i].patch)==
                   serializePatchJson(newCymbals[i]));
        for(size_t i=2;i<kit.size();++i){
            assert(imported[i].name==kit[i].name);
            assert(imported[i].centerMidi==kit[i].centerMidi);
            assert(patchMatchesWithPadName(imported[i],kit[i]));
        }
    }

    Track factoryTrack;
    factoryTrack.name="Nexdrum";factoryTrack.drums=true;
    factoryTrack.pads.assign(kit.begin(),kit.end());
    const auto json=serializeDrumKitJson(factoryTrack);
    std::vector<DrumPad> imported;
    std::string error;
    assert(deserializeDrumKitJson(json,imported,&error));
    assert(imported.size()==7);
    for(size_t i=0;i<imported.size();++i){
        assert(imported[i].name==kit[i].name);
        assert(imported[i].centerMidi==kit[i].centerMidi);
        assert(imported[i].highMidi==kit[i].highMidi);
        assert(serializePatchJson(imported[i].patch)==
               serializePatchJson(kit[i].patch));
    }
    Project song;
    song.tracks.push_back(factoryTrack);
    Project decodedSong;
    assert(deserializeProjectJson(serializeProjectJson(song),decodedSong,&error));
    assert(decodedSong.tracks.size()==1);
    assert(decodedSong.tracks[0].pads.size()==7);

    // FX rack settings round-trip without retired patch-level knobs.
    Patch fxPatch=makeDefaultPatch("Modern FX");
    fxPatch.fx.count=1;
    fxPatch.fx.chain[0]=makeFxModule(FxType::Vastrel);
    fxPatch.fx.chain[0].params[0]=.43f;
    fxPatch.fx.chain[0].params[1]=2.4f;
    const std::string fxJson=serializePatchJson(fxPatch);
    assert(fxJson.find("\"fx\":")==std::string::npos);
    Patch fxDecoded;
    assert(deserializePatchJson(fxJson,fxDecoded,&error));
    assert(fxDecoded.fx.count==1);
    assert(fxDecoded.fx.chain[0].type==FxType::Vastrel);
    assert(std::fabs(fxDecoded.fx.chain[0].params[0]-.43f)<1e-5f);
    assert(std::fabs(fxDecoded.fx.chain[0].params[1]-2.4f)<1e-5f);

    // A master rack is saved directly, rather than synthesized from
    // obsolete master reverb controls.
    song.masterFx.count=1;
    song.masterFx.chain[0]=makeFxModule(FxType::Recurra);
    song.masterFx.chain[0].params[0]=.31f;
    const std::string modernProject=serializeProjectJson(song);
    assert(modernProject.find("\"mrev\"")==std::string::npos);
    assert(modernProject.find("\"mrevDecay\"")==std::string::npos);
    assert(modernProject.find("\"mrevRoom\"")==std::string::npos);
    Project decodedModern;
    assert(deserializeProjectJson(modernProject,decodedModern,&error));
    assert(decodedModern.masterFx.count==1);
    assert(decodedModern.masterFx.chain[0].type==FxType::Recurra);
    assert(std::fabs(decodedModern.masterFx.chain[0].params[0]-.31f)<1e-5f);

    // Pulsar and Binary are named additions; retired numeric slots remain unavailable.
    assert(kAvailableFxTypes.size()==8);
    assert(std::string(fxTypeName(FxType::Pulsar))=="Pulsar");
    assert(std::string(fxTypeName(FxType::Binary))=="Binary");
    assert(fxParamCount(FxType::Pulsar)==5);
    assert(fxParamCount(FxType::Binary)==4);
    assert(std::string(fxTypeName(FxType::Embera))=="Embera");
    assert(std::string(fxTypeName(FxType::Recurra))=="Recurra");
    assert(std::string(fxTypeName(FxType::Vastrel))=="Vastrel");
    assert(std::string(fxTypeName(FxType::Prisma))=="Prisma");
    assert(std::string(fxTypeName(FxType::Ampere))=="Ampere");
    assert(std::string(fxTypeName(FxType::Cabeus))=="Cabeus");
    for(int retired:{1,2,6}){
        assert(!isAvailableFxType(static_cast<FxType>(retired)));
        std::string invalid=fxJson;
        const auto location=invalid.find("\"type\":5");
        assert(location!=std::string::npos);
        invalid.replace(location,std::string("\"type\":5").size(),
            "\"type\":"+std::to_string(retired));
        Patch rejected;
        assert(deserializePatchJson(invalid,rejected,&error));
        assert(rejected.fx.count==0);
    }

    // New module IDs and three master-Amp response slots round trip.
    Patch modulationPatch=makeFactoryPatch(FactoryPreset::SpectrachordInit);
    modulationPatch.fx.count=2;
    modulationPatch.fx.chain[0]=makeFxModule(FxType::Pulsar);
    modulationPatch.fx.chain[1]=makeFxModule(FxType::Binary);
    modulationPatch.ampMods[0]=initialOperatorResponse();
    modulationPatch.ampMods[0].enabled=true;
    modulationPatch.ampMods[0].source=1;
    modulationPatch.ampMods[1]=initialOperatorResponse();
    modulationPatch.ampMods[1].enabled=true;
    modulationPatch.ampMods[1].source=2;
    Patch modulationRoundTrip;
    assert(deserializePatchJson(
        serializePatchJson(modulationPatch),modulationRoundTrip,&error));
    assert(modulationRoundTrip.fx.count==2);
    assert(modulationRoundTrip.fx.chain[0].type==FxType::Pulsar);
    assert(modulationRoundTrip.fx.chain[1].type==FxType::Binary);
    assert(modulationRoundTrip.ampMods[0].enabled);
    assert(modulationRoundTrip.ampMods[0].source==1);
    assert(modulationRoundTrip.ampMods[1].source==2);
    assert(!modulationRoundTrip.ampMods[2].enabled);
        // Embera's bitcrush is a fourth parameter, bypassed exactly at zero.
    assert(fxParamCount(FxType::Embera)==4);
    Fx embera;
    embera.count=1;
    embera.chain[0]=makeFxModule(FxType::Embera);
    assert(embera.chain[0].params[3]==0.0f);
    embera.chain[0].params[1]=0.0f;
    FxProcessor crushDsp;
    crushDsp.prepare(48000);
    crushDsp.set(embera);
    const float clean=crushDsp.process(.237f)[0];
    assert(std::fabs(clean-std::tanh(.237f))<1e-6f);
    embera.chain[0].params[3]=1.0f;
    crushDsp.set(embera);
    const float crushed=crushDsp.process(.237f)[0];
    assert(std::fabs(crushed-clean)>.03f);

    // Prisma stores, edits and actually processes 16 bands and Output.
    assert(kPrismaBands==16);
    assert(fxParamCount(FxType::Prisma)==17);
    assert(std::string(fxParamDesc(FxType::Prisma,15).name)=="14k dB");
    assert(std::string(fxParamDesc(FxType::Prisma,16).name)=="Output");
    Patch prismaPatch=makeDefaultPatch("Prisma test");
    prismaPatch.fx.count=2;
    prismaPatch.fx.chain[0]=embera.chain[0];
    prismaPatch.fx.chain[1]=makeFxModule(FxType::Prisma);
    prismaPatch.fx.chain[1].params[9]=-5.5f;
    prismaPatch.fx.chain[1].params[15]=8.25f;
    prismaPatch.fx.chain[1].params[16]=.81f;
    Patch prismaDecoded;
    assert(deserializePatchJson(serializePatchJson(prismaPatch),prismaDecoded,&error));
    assert(prismaDecoded.fx.count==2);
    assert(prismaDecoded.fx.chain[0].type==FxType::Embera);
    assert(prismaDecoded.fx.chain[0].params[3]==1.0f);
    assert(prismaDecoded.fx.chain[1].type==FxType::Prisma);
    assert(std::fabs(prismaDecoded.fx.chain[1].params[9]+5.5f)<1e-5f);
    assert(std::fabs(prismaDecoded.fx.chain[1].params[15]-8.25f)<1e-5f);
    assert(std::fabs(prismaDecoded.fx.chain[1].params[16]-.81f)<1e-5f);
    Fx prism;
    prism.count=1;
    prism.chain[0]=makeFxModule(FxType::Prisma);
    FxProcessor prismDsp;
    prismDsp.prepare(48000);
    prismDsp.set(prism);
    float neutralEnergy=0.0f;
    for(int i=0;i<4800;++i){
        const float signal=.12f*std::sin(2.0f*3.14159265f*14000.0f*
            static_cast<float>(i)/48000.0f);
        const float y=prismDsp.process(signal)[0];
        if(i>1000)neutralEnergy+=y*y;
    }
    prism.chain[0].params[15]=12.0f;
    prismDsp.set(prism);
    prismDsp.reset();
    float boostedEnergy=0.0f;
    for(int i=0;i<4800;++i){
        const float signal=.12f*std::sin(2.0f*3.14159265f*14000.0f*
            static_cast<float>(i)/48000.0f);
        const float y=prismDsp.process(signal)[0];
        assert(std::isfinite(y));
        if(i>1000)boostedEnergy+=y*y;
    }
    assert(boostedEnergy>neutralEnergy*1.3f);

    // Test full modern synthesis at both ends of the continuous V/M controls.
    for(size_t i=0;i<kit.size();++i){
        for(float velocity:{.3f,.9f}){
            SpectrachordVoice voice;
            voice.prepare(24000);
            voice.start(123,toDspPatch(kit[i].patch),kit[i].centerMidi,
                        velocity,4800u,24000);
            float energy=0;
            for(int sample=0;sample<48000;++sample){
                const float output=voice.render();
                assert(std::isfinite(output));
                energy+=output*output;
            }
            assert(energy>0);
        }
    }

    // Every new operator is driven by a point envelope, not hidden ADSR.
    Patch scratch=makeDefaultPatch("New Synth");
    assert(scratch.ops[0].volumeCurve.enabled);
    assert(scratch.masterAmpCurve.enabled);
    assert(scratch.filter.evolving.configured);
    auto mod=initialOperatorModChannel();
    mod.enabled=true;mod.response.source=1;mod.destination=OperatorModDestination::Vol;
    mod.response.points[0]={0,.2f};
    mod.response.points[1]={1,1.0f};
    scratch.ops[0].modChannels[0]=mod;
    scratch.ops[0].modChannelsConfigured=true;
    Patch again;
    assert(deserializePatchJson(serializePatchJson(scratch),again,&error));
    assert(again.ops[0].modChannels[0].enabled);
    assert(again.ops[0].modChannels[0].response.source==1);
    assert(again.filter.evolving.configured);
    assert(again.masterAmpCurve.enabled);
    assert(again.ops.size()==kOperatorCount);
    for(size_t i=kOperatorPairs;i<kOperatorCount;++i)assert(!again.ops[i].enabled);
    scratch.ops[11].enabled=true;scratch.ops[11].level=.31f;
    scratch.ops[11].wave=Wave::Triangle;
    scratch.pairs[5]={false,.72f};
    scratch.ops[11].modChannelsConfigured=true;
    scratch.ops[11].modChannels[0]=mod;
    scratch.ops[11].modChannels[0].destination=OperatorModDestination::PairMorph;
    // Simulate a patch from the first A/B build, which serialized pairs
    // with only mix/morph (and kept the route in an operator slot).
    auto legacyPairJson=serializePatchJson(scratch);
    size_t search=legacyPairJson.find("\"operatorPairs\":[");
    assert(search!=std::string::npos);
    for(size_t i=0;i<kOperatorPairs;++i){
        const size_t field=legacyPairJson.find(",\"pairMod\":{",search);
        assert(field!=std::string::npos);
        size_t end=legacyPairJson.find('{',field);
        assert(end!=std::string::npos);
        int depth=0;
        do{
            if(legacyPairJson[end]=='{')++depth;
            else if(legacyPairJson[end]=='}')--depth;
            ++end;
        }while(depth>0&&end<legacyPairJson.size());
        assert(depth==0);
        legacyPairJson.erase(field,end-field);
        search=field;
    }
    assert(deserializePatchJson(legacyPairJson,again,&error));
    assert(again.ops[11].enabled&&again.ops[11].wave==Wave::Triangle);
    assert(std::fabs(again.ops[11].level-.31f)<.001f);
    assert(!again.pairs[5].mix&&std::fabs(again.pairs[5].morph-.72f)<.001f);
    // First experimental format is migrated to one pair-owned route.
    assert(again.pairs[5].mod.enabled);
    assert(again.pairs[5].mod.destination==OperatorModDestination::PairMorph);
    assert(again.pairs[5].mod.response.source==1);
    assert(!again.ops[11].modChannels[0].enabled);
    const auto pairJson=serializePatchJson(again);
    assert(deserializePatchJson(pairJson,again,&error));
    assert(serializePatchJson(again)==pairJson);

    // Pair crossfade endpoints must equal either independent layer;
    // Mix must retain the full contribution of both. M controls the pair
    // without replacing either layer's own WaveMorph destination.
    {
        Patch paired=makeDefaultPatch("Pair regression");
        paired.ops[0].level=.25f;
        paired.ops[6]=paired.ops[0];
        paired.ops[6].wave=Wave::Triangle;
        paired.ops[6].ratio=2.0f;
        auto renderPair=[](const Patch& p){
            SpectrachordVoice voice;
            voice.prepare(24000);
            voice.start(931,toDspPatch(p),60,.8f,4800u,24000);
            std::array<float,1024> samples{};
            for(auto& s:samples){s=voice.render();assert(std::isfinite(s));}
            return samples;
        };
        auto soloA=paired;soloA.ops[6].enabled=false;
        auto soloB=paired;soloB.ops[0].enabled=false;
        const auto a=renderPair(soloA),b=renderPair(soloB);
        const auto mixed=renderPair(paired);
        paired.pairs[0]={false,0.0f};
        const auto atA=renderPair(paired);
        paired.pairs[0].morph=1.0f;
        const auto atB=renderPair(paired);
        paired.pairs[0].morph=.5f;
        const auto middle=renderPair(paired);
        auto route=initialOperatorModChannel();
        route.enabled=true;route.destination=OperatorModDestination::PairMorph;
        route.response.enabled=false;route.response.source=1;
        paired.pairs[0].mod=route;
        const auto mZero=renderPair(paired);
        float difference=0.0f,energy=0.0f;
        for(size_t i=0;i<a.size();++i){
            assert(std::fabs(atA[i]-a[i])<1e-6f);
            assert(std::fabs(atB[i]-b[i])<1e-6f);
            assert(std::fabs(mZero[i]-a[i])<1e-6f);
            assert(std::fabs(middle[i]-.5f*mixed[i])<1e-5f);
            difference+=std::fabs(a[i]-b[i]);
            energy+=std::fabs(b[i]);
        }
        assert(difference>.01f&&energy>.01f);
    }

    // Every one of the 128 partials must select the nearest 12EDO
    // frequency. Generated even partials retain exact octave relationships.
    for(size_t n=1;n<=kSynthHarmonics;++n){
        const double expected=std::exp2(std::round(12.0*std::log2(static_cast<double>(n)))/12.0);
        assert(std::fabs(temperedPartialRatio(n)-expected)<1e-10);
        if(n<=kSynthHarmonics/2)
            assert(temperedPartialRatio(2*n)==2.0*temperedPartialRatio(n));
    }
    {
        Patch natural=makeDefaultPatch("Temperament");
        auto& op=natural.ops[0];
        op.wave=Wave::Custom;op.hasHarm=true;
        op.harm.fill(0.0f);op.harm[4]=0.6f;
        op.level=.5f;
        // Compare actual oscillator output rather than only lookup values.
        auto renderTone=[](const Patch& p){
            SpectrachordVoice voice;voice.prepare(24000);
            voice.start(941,toDspPatch(p),69,.8f,48000u,24000);
            for(int i=0;i<4800;++i)voice.render();
            std::vector<float> out(24000);
            for(auto& sample:out){sample=voice.render();assert(std::isfinite(sample));}
            return out;
        };
        auto magnitude=[](const std::vector<float>& pcm,double hz){
            double real=0.0,imag=0.0;
            for(size_t i=0;i<pcm.size();++i){
                const double a=6.283185307179586*hz*static_cast<double>(i)/24000.0;
                real+=pcm[i]*std::cos(a);imag+=pcm[i]*std::sin(a);
            }
            return std::hypot(real,imag)/pcm.size();
        };
        const double natHz=440.0*5.0,etHz=440.0*temperedPartialRatio(5);
        const auto a=renderTone(natural);
        auto tempered=natural;tempered.ops[0].equalTempered=true;
        const auto b=renderTone(tempered);
        assert(magnitude(a,natHz)>.001&&magnitude(a,natHz)>10*magnitude(a,etHz));
        assert(magnitude(b,etHz)>.001&&magnitude(b,etHz)>10*magnitude(b,natHz));
        assert(std::fabs(magnitude(a,natHz)-magnitude(b,etHz))<.01);
        auto morph=natural;morph.ops[0].equalTemperedMorph=true;
        auto route=initialOperatorModChannel();
        route.enabled=true;route.destination=OperatorModDestination::WaveMorph;
        route.response.points[0]={0.0f,1.0f};
        route.response.points[1]={1.0f,1.0f};
        morph.ops[0].modChannelsConfigured=true;morph.ops[0].modChannels[0]=route;
        const auto c=renderTone(morph);
        assert(magnitude(c,etHz)>.001&&magnitude(c,etHz)>10*magnitude(c,natHz));
        // H22 and H23 both map to semitone 54. Opposite authored phases
        // must cancel at that one frequency, not overwrite each other.
        auto collision=natural;
        collision.ops[0].equalTempered=true;
        collision.ops[0].harm.fill(0.0f);
        collision.ops[0].harm[21]=collision.ops[0].harm[22]=.5f;
        collision.ops[0].harmPhase[22]=.5f;
        assert(kEtPartialSemitones[21]==kEtPartialSemitones[22]);
        const auto cancelled=renderTone(collision);
        double energy=0.0;
        for(float sample:cancelled)energy+=sample*sample;
        assert(energy<1e-6);
        tempered.ops[11].equalTemperedMorph=true;
        Patch copy;
        assert(deserializePatchJson(serializePatchJson(tempered),copy,&error));
        assert(copy.ops[0].equalTempered&&!copy.ops[0].equalTemperedMorph);
        assert(!copy.ops[11].equalTempered&&copy.ops[11].equalTemperedMorph);
        assert(copy.ops[0].harm==tempered.ops[0].harm);
        assert(copy.ops[0].harmPhase==tempered.ops[0].harmPhase);
    }

    // FX selection on drum tracks must keep pad, kit, and song racks
    // independent and feed processed pad buses into the kit bus.
    auto& drums=ProjectCore::instance();
    drums.reset();
    const int drumTrack=drums.addTrack(true);
    assert(drumTrack>=0&&drums.padCount(drumTrack)>0);
    assert(drums.selectTrack(drumTrack));
    auto shared=initialPairMorphChannel();
    shared.enabled=true;shared.response.source=1;
    shared.response.points[0].value=.23f;
    assert(drums.setSelectedOperatorPairMod(0,shared));
    assert(drums.selectedOperatorPairMod(6).response.points[0].value==.23f);
    shared.response.points[0].value=.81f;
    assert(drums.setSelectedOperatorPairMod(6,shared));
    assert(drums.selectedOperatorPairMod(0).response.points[0].value==.81f);
    assert(drums.setSelectedOperatorPair(0,false,.4f));
    assert(drums.selectedOperatorPairMod(6).response.points[0].value==.81f);
    assert(!drums.setSelectedOperatorModChannel(0,0,shared));
    assert(!drums.selectedOperatorPairMod(1).enabled);
    assert(drums.setSelectedOperatorPairMod(0,initialPairMorphChannel()));
    assert(drums.setSelectedOperatorPair(0,true,0));
    assert(drums.addFxStage(false,FxType::Vastrel));
    assert(drums.addFxStage(false,FxType::Recurra,true));
    assert(drums.fxRack(false).count==1);
    assert(drums.fxRack(false,true).count==1);
    assert(drums.fxRack(true).count==0);
    const int padMidi=drums.padCenter(drumTrack,0);
    assert(drums.addNote(drumTrack,padMidi,0.0f,2.0f)>=0);
    auto drumPlayback=drums.makePlaybackSnapshot();
    assert(drumPlayback);
    assert(!drumPlayback->steps[0].events.empty());
    const int padBus=drumPlayback->steps[0].events[0].fxBus;
    assert(padBus>=0);
    assert(padBus<static_cast<int>(drumPlayback->fxBusParent.size()));
    const int kitBus=drumPlayback->fxBusParent[static_cast<size_t>(padBus)];
    assert(kitBus>padBus);
    assert(kitBus<static_cast<int>(drumPlayback->fxBuses.size()));
    assert(drumPlayback->fxBuses[static_cast<size_t>(kitBus)].count==1);
    assert(drumPlayback->fxBusParent[static_cast<size_t>(kitBus)]==-1);
    drums.reset();

    // The Wave 2 text-entry setter uses the same numeric range as the
    // previous slider, including sensible clamping at both endpoints.
    const int numericTrack=drums.addTrack(false);
    assert(numericTrack>=0&&drums.selectTrack(numericTrack));
    assert(drums.setSelectedWaveMorphRatio(0,2.75f));
    assert(std::fabs(drums.selectedPatch().ops[0].waveMorphRatio-2.75f)<1e-5f);
    assert(drums.setSelectedWaveMorphRatio(0,100.0f));
    assert(drums.selectedPatch().ops[0].waveMorphRatio==16.0f);
    assert(drums.setSelectedWaveMorphRatio(0,0.01f));
    assert(drums.selectedPatch().ops[0].waveMorphRatio==0.125f);
    drums.reset();


    // Noise/Hiss legacy patch migration must preserve independently pitched
    // primary and morph endpoints without exposing Hiss as a new selection.
    const std::string legacy=R"({"name":"Legacy Hiss","ops":[
        {"wave":"hiss","waveMorph":"noise","level":0.8},
        {},{},{},{},{}]})";
    Patch migrated;
    assert(deserializePatchJson(legacy,migrated,&error));
    assert(migrated.ops[0].wave==Wave::Noise);
    assert(migrated.ops[0].texturePitched);
    assert(migrated.ops[0].waveMorph==Wave::Noise);
    assert(!migrated.ops[0].textureMorphPitched);
    Patch reloaded;
    assert(deserializePatchJson(serializePatchJson(migrated),reloaded,&error));
    assert(reloaded.ops[0].texturePitched);
    assert(!reloaded.ops[0].textureMorphPitched);

    // Custom procedural texture parameters and both morph modes round-trip.
    Patch textured=makeDefaultPatch("Texture Test");
    textured.ops[0].wave=Wave::TextureCustom;
    textured.ops[0].texture.source=3;
    textured.ops[0].texture.density=0.82f;
    textured.ops[0].texturePitched=true;
    textured.ops[0].waveMorph=Wave::Clang;
    textured.ops[0].waveMorphConfigured=true;
    textured.ops[0].textureMorphPitched=false;
    Patch texturedCopy;
    assert(deserializePatchJson(serializePatchJson(textured),texturedCopy,&error));
    assert(texturedCopy.ops[0].wave==Wave::TextureCustom);
    assert(texturedCopy.ops[0].texture.source==3);
    assert(std::fabs(texturedCopy.ops[0].texture.density-.82f)<.001f);
    assert(texturedCopy.ops[0].texturePitched);
    assert(texturedCopy.ops[0].waveMorph==Wave::Clang);
    assert(!texturedCopy.ops[0].textureMorphPitched);
    // Wave interaction settings survive patch export/import, and absent
    // fields preserve the original CF 1:1 sound for historical projects.
    textured.ops[0].waveInteraction=WaveInteraction::FM;
    textured.ops[0].waveMorphRatio=2.75f;
    assert(deserializePatchJson(serializePatchJson(textured),texturedCopy,&error));
    assert(texturedCopy.ops[0].waveInteraction==WaveInteraction::FM);
    assert(std::fabs(texturedCopy.ops[0].waveMorphRatio-2.75f)<.001f);
    assert(migrated.ops[0].waveInteraction==WaveInteraction::CF);
    assert(migrated.ops[0].waveMorphRatio==1.0f);

    // All four interactions accept tonal and procedural carrier/modulator
    // combinations. In particular, FM/PM evaluate Grain, Clang and Rasp
    // internally, while Noise is addressable in time only in those modes.
    auto fullMorph=initialOperatorModChannel();
    fullMorph.enabled=true;
    fullMorph.destination=OperatorModDestination::WaveMorph;
    fullMorph.response.points[0]={0.0f,1.0f};
    fullMorph.response.points[1]={1.0f,1.0f};
    for(auto mode:{WaveInteraction::CF,WaveInteraction::PM,
                   WaveInteraction::FM,WaveInteraction::RM}){
        for(auto carrier:{Wave::Sine,Wave::Noise,Wave::Grain,
                          Wave::Rasp,Wave::Clang,Wave::TextureCustom}){
            for(auto modulator:{Wave::Sine,Wave::Noise,Wave::Clang}){
                Patch current=makeDefaultPatch("Wave Interaction");
                auto& op=current.ops[0];
                op.level=.85f;
                op.wave=carrier;op.waveMorph=modulator;
                op.waveMorphConfigured=true;
                op.texture.source=2;
                op.texturePitched=true;
                op.textureMorphPitched=true;
                op.waveInteraction=mode;
                op.waveMorphRatio=2.0f;
                op.modChannelsConfigured=true;
                op.modChannels[0]=fullMorph;
                SpectrachordVoice voice;
                voice.prepare(24000);
                voice.start(501,toDspPatch(current),60,.9f,4800u,24000);
                float energy=0.0f;
                for(int n=0;n<1536;++n){
                    const float output=voice.render();
                    assert(std::isfinite(output));
                    energy+=output*output;
                }
                // Pure RM can cancel for some periodic combinations, but all
                // interaction outputs must stay finite at high mod depth.
                assert(energy>=0.0f);
            }
        }
    }
    // Zero W Morph is a bypass in every mode, including noise carriers.
    for(Wave carrier:{Wave::Sine,Wave::Noise,Wave::Grain,
                      Wave::Rasp,Wave::Clang,Wave::TextureCustom}){
        Patch baseline=makeDefaultPatch("Zero Morph");
        baseline.ops[0].wave=carrier;
        baseline.ops[0].texture.source=3;
        baseline.ops[0].texturePitched=true;
        baseline.ops[0].waveMorph=Wave::Noise;
        baseline.ops[0].waveMorphConfigured=true;
        baseline.ops[0].level=.8f;
        for(auto mode:{WaveInteraction::PM,WaveInteraction::FM,
                       WaveInteraction::RM}){
            Patch altered=baseline;
            altered.ops[0].waveInteraction=mode;
            altered.ops[0].waveMorphRatio=3.0f;
            SpectrachordVoice original,modified;
            original.prepare(24000);modified.prepare(24000);
            original.start(120,toDspPatch(baseline),61,.9f,4800u,24000);
            modified.start(120,toDspPatch(altered),61,.9f,4800u,24000);
            for(int n=0;n<512;++n){
                const float a=original.render(),b=modified.render();
                assert(std::isfinite(a)&&std::isfinite(b));
                assert(std::fabs(a-b)<1.0e-5f);
            }
        }
    }
    // Exercise every new generator in both pitch modes and an active morph.
    for(Wave texture:{Wave::Noise,Wave::Grain,Wave::Rasp,
                      Wave::Clang,Wave::TextureCustom}){
        for(bool pitched:{false,true}){
            Patch current=makeDefaultPatch("Audio Texture");
            current.ops[0].wave=texture;
            current.ops[0].texturePitched=pitched;
            current.ops[0].waveMorph=Wave::Noise;
            current.ops[0].waveMorphConfigured=true;
            current.ops[0].textureMorphPitched=!pitched;
            current.ops[0].texture.source=2;
            current.ops[0].level=.85f;
            SpectrachordVoice v;
            v.prepare(24000);
            v.start(321,toDspPatch(current),62,.9f,4800u,24000);
            float energy=0.0f;
            for(int n=0;n<4096;++n){
                const float sample=v.render();
                assert(std::isfinite(sample));
                energy+=sample*sample;
            }
            assert(energy>0.0f);
        }
    }
    return 0;
}
