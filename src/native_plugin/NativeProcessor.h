#pragma once
#include "NativeRuntime.h"
#include "PluginDefinition.h"
#include <array>
#include <atomic>
#include <cydaw/engine/MidiEffects.h>
#include <cydaw/engine/PolySynthGraph.h>
#include <cydaw/engine/VoiceAssetsFile.h>
#include <functional>
#include <limits>
#include <mutex>
#include <memory>
#include <span>
#include <unordered_map>
namespace cydaw::native
{
class EditorModel
{
  public:
    virtual ~EditorModel() = default;
    virtual const Definition &definition() const = 0;
    virtual double value(const char *) const = 0;
    virtual void edit(const char *, double) = 0;
    virtual bool analysis(uint64_t, bool, engine::AudioAnalysisFrame &) const = 0;
    // What the window has to say (its samples are not there), or empty.
    virtual std::string notice() const { return {}; }
};
struct NativeBlock
{
    struct Bus
    {
        float *const *channels{};
        int count{};
    };
    std::span<const Bus> inputs;
    float *const *output{};
    int channels{}, frames{};
    std::span<const engine::MidiEffectEvent> midi;
    engine::MidiEffectEvent *midiOutput{};
    size_t midiCapacity{}, midiCount{};
    // Where the host's song is at the block's first frame: its tempo and its
    // quarter note (clock), its metre, its seconds.
    engine::MidiEffectClock clock;
    int numerator{4}, denominator{4};
    double seconds{};
    // The quarter note its bar starts at (not a number: not told), and the
    // loop it plays, in quarter notes.
    double barStart{std::numeric_limits<double>::quiet_NaN()};
    bool looping{};
    double loopStart{}, loopEnd{};
};
class NativeProcessor final : public EditorModel
{
  public:
    NativeProcessor();
    ~NativeProcessor();
    const Definition &definition() const override { return definition_; }
    double value(const char *) const override;
    void edit(const char *, double) override;
    bool analysis(uint64_t node, bool input, engine::AudioAnalysisFrame &frame) const override
    {
        return runtime_.readTap(node ? node : graph_.outputNodeId, input, frame);
    }
    std::function<void(uint32_t, double)> edited;
    std::string notice() const override;
    // Everything the plug-in plays is in memory when it returns: the first
    // block already sounds whole, in an export as while playing.
    bool prepare(double, int);
    void reset();
    bool process(NativeBlock &);
    // The latency with the values as they are now, whether or not a block has
    // played since they were set. Control thread.
    int latency();
    // The one the last block played with. Audio thread: no lock.
    int playedLatency() const { return std::max(0, runtime_.latencySamplesRealtime()); }
    // Whether turning this parameter may move the latency.
    bool movesLatency(uint32_t id) const;
    int parameterIndex(uint32_t) const;
    double parameterValue(uint32_t) const;
    void setParameter(uint32_t, double);
    void applyProgram(int);
    int program() const { return program_.load(); }
    std::vector<uint8_t> save() const;
    bool load(std::span<const uint8_t>);
    static constexpr uint32_t programId = 0x7fffffffu;

  private:
    struct Voices;
    void applyValues();
    void prepareVoices();
    const engine::PolySynthGraphPlan &modulatedPlan();
    void hear(const engine::MidiEffectEvent &);
    void loadVoice();
    std::atomic<int> program_{};
    struct Target;
    Definition definition_;
    std::unique_ptr<std::atomic<double>[]> values_;
    // A value was set since the audio thread last took them.
    std::atomic<bool> valuesChanged_{true};
    std::unordered_map<uint32_t, int> indices_;
    std::vector<Target> targets_;
    engine::NativeDspGraph graph_;
    engine::PolySynthGraphPlan instrument_;
    NativeDspRuntime runtime_;
    // The nodes whose values may move the latency, as the control thread
    // sets them (graph_ is the audio thread's), and each parameter's.
    std::vector<engine::NativeDspNode> delaying_;
    std::vector<int> delayingOf_;
    // The instrument's voices, shared out as CyDAW's own tracks do
    // (PlanSynthesiser); none for an effect.
    std::unique_ptr<Voices> voices_;
    engine::MidiEffectChain midiEffects_;
    std::array<engine::MidiEffectEvent, engine::MidiEffectChain::capacity> midiIn_, midiOut_;
    std::vector<float> scratch_;
    std::array<float *, 8> pointers_{};
    double rate_{48000};
    int maximumBlock_{512};
    int preparedChannels_{2};
    // The bundle's voice data (a sampler's samples, a sound model), shared
    // with the other instances that read the same file.
    std::shared_ptr<const engine::VoiceAssets> voice_;
    // The Replacers' instruments' voice data, kept as long as their plans.
    std::vector<std::shared_ptr<const engine::VoiceAssets>> replacerVoices_;
    // Every file of it was read; until then each prepare() tries again.
    bool voiceLoaded_{};
    // A file of it that could not be, for the window (its lock: the window
    // reads it while the host starts the plug-in).
    std::string voiceMissing_;
    mutable std::mutex voiceMissingLock_;
    // The keys down now and the notes, as the graph's modulators hear them.
    std::array<bool, 128> down_{};
    int downCount_{};
    engine::modulator::ControlNotes controlNotes_;
};
class EditorSurface
{
  public:
    virtual ~EditorSurface() = default;
    virtual bool attach(void *) = 0;
    virtual void *handle() const = 0;
    virtual void setVisible(bool) = 0;
    virtual void idle() {}
};
std::unique_ptr<EditorSurface> makeEditor(EditorModel &);
} // namespace cydaw::native
