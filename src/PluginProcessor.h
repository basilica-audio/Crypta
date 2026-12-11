#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <functional>
#include <mutex>
#include <vector>

#include "dsp/BandEQ.h"
#include "dsp/CircuitDrive.h"
#include "dsp/Crossover.h"
#include "dsp/FactoryIRs.h"
#include "dsp/IRLoader.h"
#include "dsp/LowGrowl.h"
#include "dsp/MeterTaps.h"
#include "dsp/MidBand.h"
#include "dsp/NoiseGateStage.h"
#include "dsp/OutputClipper.h"
#include "dsp/ParallelCompressor.h"
#include "dsp/PhaseAlignFilter.h"
#include "dsp/Voicing.h"
#include "ir/FactoryIrLibrary.h"
#include "ir/IrContentIndex.h"
#include "presets/PresetManager.h"

// v0.2.0 "deep-dive" rebuild (docs/design-brief.md): the v1.0 2-band
// (low/high) topology is now a cascaded 3-band split (low/mid/high). Full
// signal path: input trim -> noise gate -> LR4 split #1 (Split Low) ->
//   [low: parallel compressor -> level] +
//   [remainder -> LR4 split #2 (Split High) ->
//     [mid: drive -> level] + [high: Tight HPF -> voicing -> drive -> tone
//     -> blend -> level] -> sum -> IR loader (cab sim, Mid+High only)] ->
// delay-compensated sum (low + [mid+high post-IR]) -> 4-band EQ -> optional
// safety clip -> output trim. See docs/architecture.md for the full
// breakdown and docs/manual.md for the user-facing parameter reference.
class CryptaAudioProcessor final : public juce::AudioProcessor
{
public:
    CryptaAudioProcessor();
    ~CryptaAudioProcessor() override;

    //==============================================================================
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;

    // Issue #56: flushes every per-stage DSP class's own state (filter
    // memory, envelope followers, oversampling FIR history, the low-band
    // latency-compensation delay line, ...) without deallocating anything.
    // Hosts call this on transport stop/loop/rewind - unlike
    // prepareToPlay(), which only fires on sample-rate/block-size changes -
    // so relying on prepareToPlay() alone leaves stale state ringing into
    // whatever plays next.
    void reset() override;

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlockBypassed;

    //==============================================================================
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;

    //==============================================================================
    const juce::String getName() const override;

    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;

    //==============================================================================
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& newName) override;

    //==============================================================================
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    //==============================================================================
    juce::AudioProcessorParameter* getBypassParameter() const override;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    juce::AudioProcessorValueTreeState apvts;

    // M2 preset system (.scaffold/specs/preset-system-m2.md,
    // docs/preset-system-notes.md replication recipe from basilica-audio/
    // nave's pilot implementation). Declared after apvts - construction
    // order follows declaration order, and PresetManager's constructor reads
    // apvts.processor.getParameters(), so apvts must already be fully built.
    basilica::presets::PresetManager presetManager;

    // Loads a new cab-sim impulse response into the IR loader stage. Not
    // real-time safe by contract (see cryp::IRLoader) - call from the message
    // thread only (e.g. in response to a future GUI file picker or preset
    // load), never from processBlock() or any audio-thread callback.
    void loadImpulseResponse (juce::AudioBuffer<float> irBuffer, double irSampleRate);

    //==============================================================================
    // Factory IR slots (issues #21/#81). Four bass cabinet impulse responses
    // are bundled, and all four are GENERATED rather than recorded: they are
    // computed by tools/ir-synth/cabsynth.py from a documented analytical
    // cabinet model, so no third-party recording is redistributed inside the
    // binary and there is no provenance to trace. See
    // resources/irs/LICENSES.md for the per-model parameters, checksums and
    // measured responses, and src/dsp/FactoryIRs.h for the licence bar the
    // table is checked against.
    //
    // They are MODELS, not captures, and every display name says "Modelled"
    // for that reason. Nothing here may be presented as a recording of a real
    // cabinet.
    //
    // A GUI IR slot list is expected to render getNumFactoryImpulseResponses()
    // entries plus a "None" entry wired to clearImpulseResponse().
    //
    // All three are message-thread only.
    // The raw asset table the library is built from. Public and static so the
    // licence guard in tests/FactoryIRTests.cpp can check the table itself
    // rather than only what survived construction - a dropped asset is exactly
    // the failure that must not pass review unnoticed.
    static std::vector<cryp::FactoryIRAsset> getFactoryIRAssetTable();

    int getNumFactoryImpulseResponses() const noexcept { return factoryIRs.getNumAssets(); }
    juce::String getFactoryImpulseResponseName (int index) const { return factoryIRs.getName (index); }

    // Decodes and loads factory IR `index`. False (and no change to the
    // running convolution) for an out-of-range index or undecodable data.
    bool loadFactoryImpulseResponse (int index);

    // Restores the bit-exact passthrough identity IR - the IR slot's "None".
    void clearImpulseResponse();

    //==============================================================================
    // Preset -> IR references (issue #111, adopting the resolution model
    // basilica-audio/Nave#45 settled). See src/presets/IrReference.h for why
    // the identifier is a hash of the file's BYTES and never its name or id,
    // and src/ir/BundledIrSource.h for the embedded resolution source.
    //
    // All of this is message-thread-only (file I/O and hashing throughout);
    // nothing below is ever called from processBlock().

    // Loads an IR from a file on disk: the file's bytes go through the same
    // cryp::FactoryIRLibrary::decodeFromMemory() decoder an embedded factory
    // slot uses - ONE decode path, which is what keeps the two resolution
    // sources sample-identical by construction. False (and no change to the
    // running convolution) if the file cannot be read or decoded.
    bool loadImpulseResponseFromFile (const juce::File& file);

    // The absolute path of the file the slot was last loaded from, or an
    // empty string when the slot holds a factory IR loaded by index, a raw
    // buffer, or nothing. Display/bookkeeping only - nothing resolves by it.
    juce::String getCurrentIrFilePath() const
    {
        const std::lock_guard<std::recursive_mutex> lock (irSlotMutex);
        return currentIrFilePath;
    }

    // Lowercase SHA-256 of the FILE BYTES the slot's current IR was decoded
    // from, or an empty string when nothing (or a raw untracked buffer) is
    // loaded. This is what a saved preset records, and what the
    // alreadyLoaded short-circuit in resolveIrReference() compares against.
    juce::String getCurrentIrContentHash() const
    {
        const std::lock_guard<std::recursive_mutex> lock (irSlotMutex);
        return currentIrContentHash;
    }

    // A copy of the raw samples most recently loaded into the convolver (and
    // the sample rate they were tagged with), kept for tests and future UI:
    // juce::dsp::Convolution offers no way to read back what it holds, and
    // the "a miss performs no audio operation" guarantee needs an observable
    // to be assertable. Empty (0 samples) while only the identity
    // passthrough is installed.
    const juce::AudioBuffer<float>& getLoadedImpulseResponse() const noexcept { return loadedIrBuffer; }
    double getLoadedImpulseResponseSampleRate() const noexcept { return loadedIrSampleRate; }

    // Folders searched (in order) when resolving a preset's IR reference:
    // the folder ParamIDs::irLibraryFolderProperty names (when set), then
    // the out-of-the-box basilica::ir::IrLibrary::defaultDirectory().
    std::vector<juce::File> getIrSearchRoots() const;
    void refreshIrSearchRoots();

    // WHERE a referenced IR came from. This enumeration is TOTAL: every
    // digest a preset can carry lands on exactly one of these, including the
    // ones that name nothing and the ones that name something nobody has.
    // There is no "undefined" outcome and no path that leaves the caller
    // guessing what happened to the slot.
    enum class IrReferenceSource
    {
        // The preset carries no digest. Not an error, and by far the
        // commonest case - every preset written before #111, and every
        // preset saved with no IR loaded.
        notReferenced,

        // The slot ALREADY holds exactly those bytes. The convolver is left
        // alone: reloading it would be a glitch in exchange for nothing.
        alreadyLoaded,

        // A file under the user's IR search roots hashes to the digest.
        // Checked FIRST - see the precedence note in src/ir/BundledIrSource.h.
        library,

        // Crypta's own embedded copy, written out to
        // getBundledIrCacheDirectory() and then loaded through the same file
        // path a library resolution uses. Only reachable for the four
        // bundled digests.
        bundled,

        // Nobody has these bytes - not the library, not the bundle - or the
        // bundled copy could not be written to disk. The slot is LEFT AS IT
        // IS: whatever was playing keeps playing, nothing is substituted,
        // and the caller raises a notice. This is the degradation path, and
        // it is audibly safe by construction because it performs no audio
        // operation at all.
        notFound
    };

    struct ResolvedIrReference
    {
        IrReferenceSource source = IrReferenceSource::notFound;

        // A real, existing file when `source` is library or bundled (and,
        // when the slot was loaded from a file, alreadyLoaded); a default
        // juce::File otherwise. Never a path to something that is not there.
        juce::File file;
    };

    // Answers "where do I get the bytes with this digest". Refreshes the
    // search roots itself, so it is safe to call standalone. Blocking file
    // I/O (directory scan, hashing, possibly one small write): message
    // thread only, never processBlock().
    //
    // The alreadyLoaded short-circuit compares against
    // getCurrentIrContentHash() - the digest of the bytes the ENGINE
    // actually holds - rather than re-hashing a path, so a file rewritten on
    // disk after it was loaded cannot make the answer lie about the sound.
    ResolvedIrReference resolveIrReference (const juce::String& contentHash);

    // Where the embedded IRs are written out to when a reference resolves
    // against the bundle. Defaults to IrLibrary::bundledCacheDirectory();
    // the setter exists so tests never write into the real user location
    // (the same role PresetManagerConfig::userPresetsDirectoryOverrideForTests
    // plays for presets). Setting an empty File restores the default.
    juce::File getBundledIrCacheDirectory() const;
    void setBundledIrCacheDirectoryForTests (const juce::File& folder);

    // Wires capturePresetIrReferences()/applyPresetIrReferences() into a
    // PresetManager's extra-field hooks. The constructor does this for the
    // member presetManager; tests building isolated managers call it
    // themselves.
    void installPresetIrCallbacks (basilica::presets::PresetManager& manager);

    // The message the last preset load left behind about IR references: an
    // empty string when every reference resolved (or there was none), a
    // user-facing sentence naming the missing cabinet otherwise. A GUI is
    // expected to poll this (or subscribe below) and show it in a notice
    // strip; nothing in src/gui consumes it yet - see issue #111.
    juce::String getPresetIrNotice() const { return presetIrNotice; }

    // Called on the message thread after every preset load whose notice
    // DIFFERS from the previous one (empty string included, so a listener
    // can clear a stale message). Optional; set by the future GUI wiring.
    std::function<void (const juce::String&)> onPresetIrNotice;

    // Peak low-band gain reduction from the last processed block, in POSITIVE
    // decibels (0 = no reduction). Reads the same lock-free tap the meters
    // publish (cryp::MeterTaps::lowCompGainReductionDb, a relaxed atomic), so
    // it is safe to call from the UI thread at any time - this is the accessor
    // a GR needle/meter component should poll on its timer rather than reaching
    // into the DSP objects. Issue #12 / #13.
    float getLowBandGainReductionDb() const noexcept
    {
        return meterTaps.lowCompGainReductionDb.load (std::memory_order_relaxed);
    }

    // Lock-free metering, written by the audio thread and read by the UI (or
    // by tests). See src/dsp/MeterTaps.h - reading is always safe, from any
    // thread, at any time.
    const cryp::MeterTaps& getMeterTaps() const noexcept { return meterTaps; }

    // Test-only observability seam (docs/design-brief.md guarantee #3: "Low
    // band never reaches the IR loader"). When non-null, processChunk()
    // copies the Low band's own fully-processed (post-compressor, post-
    // lowLevel, post-phase-align, pre-final-sum, pre-delay-compensation)
    // output into this buffer every chunk - letting a test assert that content is bit-exact
    // identical whether the (relocated, Mid+High-only) IR loader is enabled
    // or not, which the full processBlock() output alone can't isolate
    // cleanly (finite LR4 stopband leakage of low-frequency content into the
    // Mid/High branch means even an unrelated IR-loader change nudges the
    // *combined* output by a measurable, if tiny, amount). Intended for
    // single-chunk test scenarios only (buffer size <= the size promised to
    // prepareToPlay()); no production code path ever sets this. Not real-time
    // safe to *set* (call only from the message thread, before processBlock()
    // runs) - reading/writing the pointed-to buffer from inside processChunk()
    // itself performs no allocation, so it is safe to leave set while
    // processBlock() runs in a test.
    void setLowBandIsolationCaptureForTests (juce::AudioBuffer<float>* captureBuffer) noexcept
    {
        lowBandIsolationCaptureForTests = captureBuffer;
    }

private:
    //==============================================================================
    // Latency-compensation seam (issue #9): computes the plugin's total
    // reported latency (the Mid+High branch's shared oversampling latency -
    // see computeTotalLatencySamples()) and re-arms the low-band
    // compensation delay to match. Called once from prepareToPlay().
    int computeTotalLatencySamples() const noexcept;
    void updateLatencyCompensation();

    // Processes at most `preparedBlockSize` samples: gate, two cascaded LR4
    // crossover splits, per-band dynamics/drive/voicing, per-band level,
    // Mid+High sum, IR loader, final sum, EQ, optional safety clip. Called
    // once per chunk from processBlock() so oversized host blocks (larger
    // than prepareToPlay promised) are handled defensively without ever
    // resizing a buffer on the audio thread.
    void processChunk (juce::dsp::AudioBlock<float>& chunk) noexcept;

    // The Mid+High section, once per engine. Classic reads `input` and writes
    // the summed, post-IR-ready result to `output` (using the mid/high band
    // buffers as scratch); Circuit works in place, because its two bands only
    // exist inside its own oversampled region.
    void processMidHighClassic (const juce::dsp::AudioBlock<const float>& input,
                                 juce::dsp::AudioBlock<float>& output) noexcept;
    void processMidHighCircuit (juce::dsp::AudioBlock<float>& block) noexcept;

    // Equal-power fade from `outgoing` to `incoming`, advancing (and
    // consuming) engineCrossfadeRemaining. `destination` may alias either
    // source - each sample is written only after both inputs at that index
    // have been read.
    void applyEngineCrossfade (const juce::dsp::AudioBlock<const float>& outgoing,
                                const juce::dsp::AudioBlock<const float>& incoming,
                                juce::dsp::AudioBlock<float>& destination) noexcept;

    // Issue #87: click-free, latency-compensated bypass. Blends `wet` (the
    // chunk processChunk() just produced, in place in the host's own buffer)
    // towards `dry` (a delayed copy of the untouched input - see
    // bypassDryDelay's docs below) using bypassWetMix, advancing it one
    // SmoothedValue step per sample. `wet` is both an input and the
    // destination.
    void applyBypassCrossfade (const juce::dsp::AudioBlock<const float>& dry,
                                juce::dsp::AudioBlock<float>& wet) noexcept;

    // Writes the block's metering values into meterTaps. Block-rate only -
    // nothing here touches the per-sample path.
    void publishMeterTaps (const juce::dsp::AudioBlock<float>& output,
                            size_t numChannels,
                            size_t numSamples) noexcept;

    //==============================================================================
    juce::dsp::Gain<float> inputGainProcessor;
    juce::dsp::Gain<float> outputGainProcessor;

    // Full-band input noise gate, ahead of the crossover splits.
    cryp::NoiseGateStage gate;

    // v0.2.0: two cascaded LR4 crossovers replace v1's single split.
    // lowSplit peels off the Low band; midHighSplit further splits the
    // remainder into Mid and High - the exact "cascaded (not parallel) LR4"
    // pattern docs/design-brief.md's Topology section specifies.
    cryp::Crossover lowSplit;
    cryp::Crossover midHighSplit;

    // v0.2.0: compensates the Low band for midHighSplit's own phase shift so
    // the three-way sum is flat-magnitude, not just each individual
    // crossover stage - see src/dsp/PhaseAlignFilter.h's class docs for the
    // exact algebraic proof of why this is required for a *cascaded* N-way
    // LR4 crossover (unlike a single 2-way split, which is flat by
    // construction with no compensation needed).
    cryp::PhaseAlignFilter lowBandPhaseAlign;

    // Low band: parallel compressor, then the optional Graaawl branch, then
    // level trim.
    cryp::ParallelCompressor lowCompressor;

    // v0.4.0 "Graaawl" (issue #36): a parallel, band-limited harmonic branch
    // sitting after the compressor (so the growl amount is predictable rather
    // than tracking whatever the compressor is doing) and before lowLevel.
    // Zero latency and a structural bit-exact bypass when off - see
    // src/dsp/LowGrowl.h.
    cryp::LowGrowl lowGrowlStage;

    // Mid band (NEW in v0.2.0): staged/cascaded drive only, then level trim.
    cryp::MidBand midBand;

    // High band: Tight pre-drive HPF (now voicing-independent) + selectable
    // oversampled distortion voicing (Gnaw/Wool/Razor), then level trim.
    cryp::Voicing highVoicing;

    // v0.3.0 Circuit engine: replaces the midBand + highVoicing pair above
    // with one shared oversampling region when driveEngine == Circuit. Both
    // engines stay prepared at all times so switching between them is a
    // branch, not a reallocation - and so the 64-sample crossfade below can
    // run BOTH for the duration of a switch.
    cryp::CircuitDrive circuitDrive;

    // Constant-gain crossfade between the two drive engines, in samples
    // remaining. Non-zero only immediately after a driveEngine change; while
    // it runs, processChunk() renders the Mid+High section through both
    // engines and fades between them, which is what keeps an automated or
    // preset-driven engine switch from producing a step discontinuity.
    //
    // 256 samples rather than the brief's 64: the incoming engine is reset at
    // the switch (see processChunk()) and therefore needs its own oversampling
    // latency - around 30-40 samples at base rate - before it is producing
    // full-level output at all. A 64-sample fade would still be handing it
    // significant gain while it was ramping up from silence. 256 samples
    // (5.3 ms at 48 kHz) keeps the incoming gain below 15 % until the engine
    // has filled, and is still short enough to read as an instant switch.
    static constexpr int engineCrossfadeLengthSamples = 256;
    int engineCrossfadeRemaining = 0;
    bool lastDriveEngineWasCircuit = true;

    // Issue #87: bypass is a continuous crossfade between the wet chain's
    // output and the time-aligned dry signal (bypassDryDelay above), driven
    // by this SmoothedValue rather than a hard branch. A fixed TIME constant
    // (not a fixed sample count, unlike engineCrossfadeLengthSamples above -
    // sample-rate independence matters here because a bypass toggle is a
    // performance-time event a player reacts to, not an internal engine
    // swap) - see bypassCrossfadeDurationSeconds. 1 = fully wet, 0 = fully
    // bypassed (dry).
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> bypassWetMix;

    // Scratch for the crossfade's second engine render. Sized with the other
    // band buffers in prepareToPlay().
    juce::AudioBuffer<float> engineCrossfadeBuffer;

    // Per-band level trims applied after each band's own dynamics/drive/
    // voicing processing and before the bands are summed back together.
    juce::dsp::Gain<float> lowGainProcessor;
    juce::dsp::Gain<float> midGainProcessor;
    juce::dsp::Gain<float> highGainProcessor;

    // Post-sum 4-band EQ and cab-sim IR loader. v0.2.0 relocates the IR
    // loader: it now processes the Mid+High post-sum signal only, never the
    // Low band (docs/design-brief.md's "IR loader" section) - structurally
    // enforced in processChunk() below, not just by convention.
    cryp::BandEQ eq;
    cryp::IRLoader irLoader;

    // Issue #21/#81's asset table - four generated bass cabinet models, see
    // getFactoryIRAssetTable() and resources/irs/LICENSES.md.
    cryp::FactoryIRLibrary factoryIRs { getFactoryIRAssetTable() };

    //==============================================================================
    // Preset -> IR reference state (issue #111). All message-thread-only.

    // PresetManagerConfig::captureExtraFields: records the SHA-256 (plus a
    // display name, for messages only) of whatever is loaded in the IR slot
    // onto a preset being saved. Writes nothing when no tracked IR is
    // loaded, so a preset saved from the identity-passthrough default is
    // byte-identical to what the pre-#111 saver produced.
    void capturePresetIrReferences (juce::DynamicObject& presetObject);

    // PresetManagerConfig::applyExtraFields: if the loaded IR already IS the
    // referenced bytes, do nothing; else resolve them (library first,
    // bundled second) and load the file that matches; else - and this is the
    // case that matters - leave the slot untouched and put the expected IR's
    // name into the notice. Never substitutes, never refuses the preset.
    void applyPresetIrReferences (const juce::var& presetObject);

    // The bundled library's display name for a digest, or an empty string
    // when the digest is not one of Crypta's own IRs. Used to name an IR
    // whose preset recorded no name.
    juce::String bundledDisplayNameForContentHash (const juce::String& contentHash) const;

    // The single funnel every IR load goes through: pushes the buffer into
    // the irLoader, keeps the observable copy, and records the bookkeeping
    // (digest/name/path) a preset save captures. Pass empty strings for a
    // load whose file bytes are unknown (the raw public
    // loadImpulseResponse()).
    void applyLoadedImpulseResponse (juce::AudioBuffer<float> irBuffer,
                                     double irSampleRate,
                                     const juce::String& contentHash,
                                     const juce::String& displayName,
                                     const juce::String& filePath);

    // Issue #131: what the session state records about the IR slot.
    struct IrStateReference
    {
        juce::String contentHash, displayName, filePath;
    };

    void writeIrStateProperties (juce::ValueTree& state) const;
    void restoreIrFromState (const IrStateReference& reference);

    // A restored reference whose file was not found on this machine.
    IrStateReference unresolvedStateIr;

    basilica::ir::IrContentIndex irContentIndex;
    juce::File bundledIrCacheDirectoryOverride; // empty = the real location
    juce::String presetIrNotice;

    // Guards the slot bookkeeping below and unresolvedStateIr: presets and
    // host state calls may arrive on different threads. Never taken by the
    // audio thread. getLoadedImpulseResponse() returns a reference and is
    // only safe while nothing else is loading (it is used by tests).
    mutable std::recursive_mutex irSlotMutex;

    juce::String currentIrContentHash;   // empty = untracked or nothing loaded
    juce::String currentIrDisplayName;
    juce::String currentIrFilePath;      // empty for factory-by-index / raw loads

    // See getLoadedImpulseResponse().
    juce::AudioBuffer<float> loadedIrBuffer;
    double loadedIrSampleRate = 0.0;

    // v0.3.0 safety clip: ADAA ceiling clip in delta form, replacing the raw
    // base-rate std::tanh (see src/dsp/OutputClipper.h).
    cryp::OutputClipper outputClipper;

    // v0.3.0 metering backend (issue #13).
    cryp::MeterTaps meterTaps;

    // One-pole smoothing for the per-band level meters, ~300 ms so the
    // display sits still. Block-rate is plenty for a 30 Hz UI.
    float lowBandMeterLevel = 0.0f;
    float midBandMeterLevel = 0.0f;
    float highBandMeterLevel = 0.0f;

    // Raw per-band RMS for the current chunk, written by whichever drive
    // engine ran and consumed by the smoothing above. The Circuit engine's Mid
    // and High bands are summed before it returns, so it has to report them
    // itself rather than let processChunk() measure them.
    float pendingMidBandLevel = 0.0f;
    float pendingHighBandLevel = 0.0f;

    // Issue #9: upper bound on the latency this plugin will ever need to
    // compensate for, i.e. the largest oversampling latency the Mid+High
    // branch is expected to introduce. Generous headroom well above the
    // actual 4x-oversampling FIR latency at any supported sample rate, at
    // negligible memory cost.
    static constexpr int maxLatencyCompensationSamples = 4096;

    // Delays the low band so it stays time-aligned with the oversampled
    // Mid+High branch. None-interpolation is correct here: latency
    // compensation is always an integer number of samples, never a
    // fractionally modulated delay.
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::None> lowBandLatencyDelay { maxLatencyCompensationSamples };

    // Issue #87: delays a copy of the untouched input by the plugin's own
    // reported latency, so the bypassed ("dry") signal stays phase-aligned
    // with the wet chain - amplitude-blending two signals that are not
    // time-aligned would comb-filter rather than null, which is its own kind
    // of audible discontinuity at the bypass boundary. Always kept running
    // (see processBlock()), exactly like lowBandLatencyDelay below, so its
    // history is never stale when bypass toggles.
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::None> bypassDryDelay { maxLatencyCompensationSamples };

    // Pads the Circuit engine's output up to the Classic engine's latency.
    //
    // The two engines can report different latencies: Classic is always 4x
    // oversampled, while Circuit drops to 2x above 50 kHz and to 1x above
    // 100 kHz. Rather than re-reporting latency to the host whenever
    // driveEngine changes - which hosts handle poorly mid-transport, and
    // which would make an automated engine switch shift the plugin's timing -
    // the plugin always reports the larger of the two and delays the Circuit
    // path by the difference. Reported latency is then a function of sample
    // rate alone, constant across engine switches, and the crossfade above
    // fades between two paths that are already time-aligned.
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::None> circuitAlignDelay { maxLatencyCompensationSamples };

    // Pre-allocated band buffers, sized to `preparedBlockSize` in
    // prepareToPlay(). Never resized in processBlock(). remainderBandBuffer
    // holds lowSplit's high output (Mid+High content) ahead of midHighSplit;
    // midHighSumBuffer holds the Mid+High sum ahead of the IR loader and the
    // final low+midHigh sum.
    juce::AudioBuffer<float> lowBandBuffer;
    juce::AudioBuffer<float> remainderBandBuffer;
    juce::AudioBuffer<float> midBandBuffer;
    juce::AudioBuffer<float> highBandBuffer;
    juce::AudioBuffer<float> midHighSumBuffer;

    // Issue #87: holds the untouched input for the current chunk (captured
    // before processChunk() mutates its argument in place) and then, after
    // bypassDryDelay.process() runs on it, the time-aligned dry signal
    // applyBypassCrossfade() blends against the wet output.
    juce::AudioBuffer<float> bypassDryBuffer;
    int preparedBlockSize = 0;

    // See setLowBandIsolationCaptureForTests() above. Null in production.
    juce::AudioBuffer<float>* lowBandIsolationCaptureForTests = nullptr;

    // Raw atomic pointers into the APVTS-managed parameter values, resolved
    // once at construction time so processBlock() never has to search for
    // them (no allocation/locks on the audio thread).
    std::atomic<float>* inputGainDb = nullptr;
    std::atomic<float>* outputGainDb = nullptr;
    std::atomic<float>* bypassFlag = nullptr;
    std::atomic<float>* outputClipEnabled = nullptr;
    std::atomic<float>* splitLowHzParam = nullptr;
    std::atomic<float>* splitHighHzParam = nullptr;
    std::atomic<float>* lowLevelDb = nullptr;
    std::atomic<float>* midLevelDb = nullptr;
    std::atomic<float>* highLevelDb = nullptr;

    std::atomic<float>* gateEnabled = nullptr;
    std::atomic<float>* gateThresholdDb = nullptr;
    std::atomic<float>* gateRatio = nullptr;
    std::atomic<float>* gateAttackMs = nullptr;
    std::atomic<float>* gateReleaseMs = nullptr;

    std::atomic<float>* lowCompThresholdDb = nullptr;
    std::atomic<float>* lowCompRatio = nullptr;
    std::atomic<float>* lowCompAttackMs = nullptr;
    std::atomic<float>* lowCompReleaseMs = nullptr;
    std::atomic<float>* lowCompMakeupDb = nullptr;
    std::atomic<float>* lowCompMixPercent = nullptr;

    std::atomic<float>* lowGrowlEnabled = nullptr;
    std::atomic<float>* lowGrowlAmountPercent = nullptr;
    std::atomic<float>* lowGrowlTonePercent = nullptr;

    std::atomic<float>* midDrivePercent = nullptr;

    std::atomic<float>* highTightHzParam = nullptr;
    std::atomic<float>* highVoicingChoice = nullptr;
    std::atomic<float>* highDrivePercent = nullptr;
    std::atomic<float>* highTonePercent = nullptr;
    std::atomic<float>* highBlendPercent = nullptr;

    std::atomic<float>* eqEnabled = nullptr;
    std::atomic<float>* eqLowShelfFreqHz = nullptr;
    std::atomic<float>* eqLowShelfGainDb = nullptr;
    std::atomic<float>* eqPeak1FreqHz = nullptr;
    std::atomic<float>* eqPeak1GainDb = nullptr;
    std::atomic<float>* eqPeak1Q = nullptr;
    std::atomic<float>* eqPeak2FreqHz = nullptr;
    std::atomic<float>* eqPeak2GainDb = nullptr;
    std::atomic<float>* eqPeak2Q = nullptr;
    std::atomic<float>* eqHighShelfFreqHz = nullptr;
    std::atomic<float>* eqHighShelfGainDb = nullptr;

    std::atomic<float>* irEnabled = nullptr;
    std::atomic<float>* irMixPercent = nullptr;

    // v0.3.0 "circuit-grade bass engine" parameters (see brief §4 /
    // src/params/ParameterIds.h).
    std::atomic<float>* driveEngineChoice = nullptr;
    std::atomic<float>* highBiasPercent = nullptr;

    std::atomic<float>* lowCompDetectorChoice = nullptr;
    std::atomic<float>* lowCompKneeDb = nullptr;
    std::atomic<float>* lowCompAutoReleaseFlag = nullptr;
    std::atomic<float>* lowCompAutoMakeupFlag = nullptr;

    std::atomic<float>* gateModeChoice = nullptr;
    std::atomic<float>* gateHysteresisDb = nullptr;
    std::atomic<float>* gateHoldMs = nullptr;
    std::atomic<float>* gateScHpfHz = nullptr;
    std::atomic<float>* gateRangeDb = nullptr;

    std::atomic<float>* clipCeilingDb = nullptr;

    // The actual parameter object handed back from getBypassParameter() so
    // hosts can offer their own bypass UI/automation for this parameter.
    juce::RangedAudioParameter* bypassParameter = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CryptaAudioProcessor)
};

namespace crypta
{
    // The bundled factory IR library as embedded bytes, in the
    // BinaryData-free shape src/ir/FactoryIrLibrary.h consumes (issue #111).
    // Defined in PluginProcessor.cpp - the translation unit already allowed
    // to include BinaryData.h - and derived from
    // CryptaAudioProcessor::getFactoryIRAssetTable() plus the three
    // provenance files, so the licensing table and the resolution source
    // cannot drift apart. A function-local static: built once per process,
    // and the vector outlives the BundledIrSource that keeps pointers into
    // it (see src/PluginProcessor.cpp).
    const std::vector<basilica::ir::FactoryIrAsset>& factoryIrAssets();
}
