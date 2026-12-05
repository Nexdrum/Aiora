#pragma once
#include <memory>
#include <mutex>
#include <string>
#include "AioraTypes.h"

namespace aiora {

struct PlaybackSnapshot;

enum class OperatorParam : uint8_t {
    Ratio, Semitone, Detune, Level
};

enum class PatchParam : uint8_t {
    LfoRate,LfoAmount,LfoAttack,LfoVelocity,Unison,Volume,
    PeakRatio,PeakFrequency,PeakQ,PeakGain
};

class ProjectCore {
public:
    static ProjectCore& instance();

    void reset();
    Project projectCopy() const;
    std::string songName() const;
    void setSongName(const std::string& name);
    bool replaceProject(Project project, int selectedTrack = 0);
    bool replaceSelectedPatch(Patch patch);
    int addTrack(bool drums = false);
    bool deleteTrack(int index);
    bool reorderTrack(int fromIndex,int toIndex);
    bool selectTrack(int index);
    int selectedTrack() const;
    int trackCount() const;

    std::string trackName(int index) const;
    std::string trackPatchName(int index) const;
    void setTrackName(int index, const std::string& name);
    void clearTrackNotes(int index);
    bool trackIsDrums(int index) const;
    bool trackMute(int index) const;
    bool trackSolo(int index) const;
    float trackVolume(int index) const;
    float trackPan(int index) const;
    void setTrackMute(int index, bool value);
    void setTrackSolo(int index, bool value);
    void setTrackVolume(int index, float value);
    void setTrackPan(int index, float value);

    bool loadNexdrumKit(int trackIndex);
    bool applyDrumKit(int trackIndex, std::vector<DrumPad> pads, bool append, std::string* error = nullptr);
    bool convertTrackToDrumKit(int trackIndex);
    int addDrumPad(int trackIndex);
    bool deleteDrumPad(int trackIndex, int padIndex);
    bool reorderDrumPad(int trackIndex,int fromIndex,int toIndex);
    bool setPadCenter(int trackIndex, int padIndex, int midi);
    bool setPadIcon(int trackIndex, int padIndex, const std::string& icon);
    int padCount(int trackIndex) const;
    int selectedPad(int trackIndex) const;
    bool selectPad(int trackIndex, int padIndex);
    std::string padIcon(int trackIndex, int padIndex) const;
    std::string padName(int trackIndex, int padIndex) const;
    void setPadName(int trackIndex, int padIndex, const std::string& name);
    std::string padPatchName(int trackIndex, int padIndex) const;
    int padCenter(int trackIndex, int padIndex) const;
    int padLow(int trackIndex, int padIndex) const;
    int padHigh(int trackIndex, int padIndex) const;
    float padVolume(int trackIndex, int padIndex) const;
    float padPan(int trackIndex, int padIndex) const;
    void setPadVolume(int trackIndex, int padIndex, float value);
    void setPadPan(int trackIndex, int padIndex, float value);
    bool setPadRange(int trackIndex, int padIndex, int low, int high);

    int noteCount(int trackIndex) const;
    int addNote(int trackIndex, int midi, float startStep, float lengthSteps);
    int pasteNotes(int trackIndex, const std::vector<Note>& notes, float startStep);
    std::vector<int> duplicateNotes(
        int trackIndex,const std::vector<int>& noteIndices,float stepOffset);
    int deleteNotes(int trackIndex,const std::vector<int>& noteIndices);
    int deleteNotesInRange(int trackIndex,float startStep,float endStep);
    bool moveNotes(
        int trackIndex,const std::vector<int>& noteIndices,
        int midiDelta,float stepDelta);
    bool applyGroupAutomation(
        int trackIndex,const std::vector<int>& noteIndices,int curveKind,
        float groupStart,const std::vector<CurvePoint>& groupPoints,bool average=false);
    bool deleteNote(int trackIndex, int noteIndex);
    bool updateNote(int trackIndex, int noteIndex, int midi, float startStep, float lengthSteps);
    int noteMidi(int trackIndex, int noteIndex) const;
    float noteStart(int trackIndex, int noteIndex) const;
    float noteLength(int trackIndex, int noteIndex) const;
    int curvePointCount(int trackIndex, int noteIndex, int curveKind) const;
    float curvePointStep(int trackIndex, int noteIndex, int curveKind, int pointIndex) const;
    float curvePointValue(int trackIndex, int noteIndex, int curveKind, int pointIndex) const;
    bool curvePointFree(int trackIndex, int noteIndex, int curveKind, int pointIndex) const;
    int addCurvePoint(int trackIndex, int noteIndex, int curveKind, float step, float value, bool free);
    bool updateCurvePoint(int trackIndex, int noteIndex, int curveKind, int pointIndex, float step, float value, bool free);
    bool updateCurveMidpoint(int trackIndex,int noteIndex,int curveKind,int pointIndex,float midpoint);
    bool updateCurveHandle(int trackIndex,int noteIndex,int curveKind,
        int pointIndex,float midpoint,float value);
    bool replaceNoteCurves(int trackIndex,int noteIndex,
        const std::vector<CurvePoint>& bend,
        const std::vector<CurvePoint>& velocity,
        const std::vector<CurvePoint>& mod);
    // Atomic lane-only replacement for expression brushes, redraw and history.
    bool replaceNoteCurve(int trackIndex,int noteIndex,int curveKind,
        const std::vector<CurvePoint>& points);
    bool deleteCurvePoint(int trackIndex, int noteIndex, int curveKind, int pointIndex);
    float lastStep() const;
    int playLengthSteps() const;

    float bpm() const;
    std::vector<TempoPoint> tempoPoints() const;
    bool addTempoPoint(int step);
    bool updateTempoPoint(int index,int step,int rampStart,float bpm);
    bool deleteTempoPoint(int index);
    int beats() const;
    int divisions() const;
    bool dozenal() const;
    float masterVolume() const;
    void setBpm(float value);
    void setSignature(int beats, int divisions);
    void setDozenal(bool enabled);
    void setMasterVolume(float value);

    Patch selectedPatch() const;
    DspPatch selectedDspPatch() const;
    Fx selectedFx() const;
    DspPatch padDspPatch(int trackIndex, int padIndex) const;
    Fx padFx(int trackIndex, int padIndex) const;
    Fx fxRack(bool master,bool drumMaster=false) const;
    bool addFxStage(bool master,FxType type,bool drumMaster=false);
    bool removeFxStage(bool master,int index,bool drumMaster=false);
    bool moveFxStage(bool master,int index,int direction,bool drumMaster=false);
    bool setFxStageEnabled(bool master,int index,bool enabled,bool drumMaster=false);
    bool setFxStageParameter(bool master,int index,int parameter,float value,bool drumMaster=false);

    bool setSelectedOperatorPair(int pairIndex,bool mix,float morph);
    OperatorModChannel selectedOperatorPairMod(int opIndex) const;
    bool setSelectedOperatorPairMod(int opIndex,const OperatorModChannel& channel);
    bool setSelectedOperatorEnabled(int opIndex, bool enabled);
    bool setSelectedOperatorRandomPhase(int opIndex, bool enabled);
    bool setSelectedOperatorRandomPhaseDegrees(int opIndex, float degrees);
    bool setSelectedOperatorCurve(int opIndex,int kind,const OperatorCurve& curve);
    bool setSelectedOperatorModChannel(int opIndex,int slot,const OperatorModChannel& channel);
    bool setSelectedKeyMapRange(int lowMidi,int highMidi);
    bool setSelectedOperatorWave(int opIndex, Wave wave, bool morph = false);
    bool setSelectedWaveTemperament(int opIndex,bool equalTempered,bool morph=false);
    bool setSelectedWaveInteraction(int opIndex,WaveInteraction mode);
    bool setSelectedWaveMorphRatio(int opIndex,float ratio);
    bool setSelectedTexturePitched(int opIndex,bool pitched,bool morph=false);
    bool setSelectedTextureParam(int opIndex,int parameter,float value,bool morph=false);
    bool setSelectedTextureSource(int opIndex,int source,bool morph=false);
    bool setSelectedOperatorParam(int opIndex, OperatorParam param, float value);
    bool setSelectedHarmonic(int opIndex, int partialIndex, float value, bool muted = false);
    bool setSelectedHarmonicPhase(int opIndex, int partialIndex, float value, bool muted = false);
    bool setSelectedMatrixAmount(int modulator, int carrier, float value);
    bool setSelectedEvolvingFilter(const EvolvingFilter& model);
    bool setSelectedUnisonCurve(const OperatorCurve& curve);
    bool setSelectedMasterAmpCurve(const OperatorCurve& curve);
    bool setSelectedAmpMod(int slot,const OperatorResponse& response);
    bool setSelectedPeakEnabled(bool enabled);
    bool setSelectedPeakFollowNote(bool followNote);
    bool setSelectedLfoTarget(LfoTarget target);
    bool setSelectedPatchParam(PatchParam param, float value);


    std::unique_ptr<PlaybackSnapshot> makePlaybackSnapshot() const;

private:
    ProjectCore() = default;
    static std::string autoName(int index);
    bool validTrack(int index) const noexcept;
    bool validPad(int trackIndex, int padIndex) const noexcept;
    bool validNote(int trackIndex, int noteIndex) const noexcept;
    bool rangeFree(int trackIndex, int padIndex, int low, int high) const noexcept;
    bool pitchAllowed(int trackIndex, int midi) const noexcept;
    Fx* fxTargetUnsafe(bool songMaster,bool drumMaster) noexcept;
    Patch* selectedPatchUnsafe() noexcept;
    const Patch* selectedPatchUnsafe() const noexcept;

    mutable std::mutex mutex_;
    Project project_{};
    int selectedTrack_{-1};
};

} // namespace aiora
