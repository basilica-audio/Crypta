#pragma once

#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <mutex>

// Cab-sim IR loader (issue #42), the final stage before output. Wraps
// juce::dsp::Convolution (JUCE 8.0.14, juce_dsp/frequency/juce_Convolution.h)
// configured for zero added latency (the default `Convolution()` /
// `Convolution(Latency{0})` constructor), with an irMix DryWetMixer wrapped
// around it so the loaded IR can be blended rather than fully replacing the
// signal.
//
// Safe-by-default without any bundled factory IR: juce::dsp::Convolution
// with no loadImpulseResponse() call yet made falls back to an internal
// single-sample identity impulse response (JUCE 8.0.14
// ConvolutionEngineFactory::makeImpulseBuffer(), juce_Convolution.cpp).
// *However*, that internal fallback's assumed source sample rate is
// hardcoded to the ProcessSpec default (44100 Hz) and is never updated by
// prepare() - only by an explicit loadImpulseResponse() call - so at any
// *other* session sample rate, Convolution would silently resample that
// single-sample impulse against a mismatched rate, smearing/attenuating it
// (juce_Convolution.cpp's resampleImpulseResponse() only skips resampling
// when the rates match exactly) and quietly colouring the signal even with
// no IR ever loaded. prepare() below closes that gap by explicitly loading
// a correctly-rate-tagged identity impulse response itself, so "no IR
// loaded" is a guaranteed bit-exact passthrough at every session sample
// rate, not only at 44100 Hz.
//
// Bundling license-clean factory cab IRs is its own ear-tuning-gated
// milestone (see docs/manual.md); loadImpulseResponse() here is the DSP-side
// seam a future GUI file browser (or preset system) will call.
//
// Threading (issue #129): juce::dsp::Convolution's load queue accepts one
// producer at a time, and Convolution::process() and reset() are producers as
// well as loadImpulseResponse(). So while audio runs only the audio thread
// calls into Convolution: loadImpulseResponse()/clearImpulseResponse() stage
// the new IR, reset() raises a flag, and applyPendingChanges() hands both over.
// prepare() is the exception; the host does not run process() during it.
// `messageThreadMutex` serialises prepare(), loadImpulseResponse() and
// clearImpulseResponse() against each other, because hosts may call
// prepareToPlay() off the message thread (see
// tests/CrossThreadReprepareTests.cpp). The audio thread never takes it.
namespace cryp
{
    class IRLoader
    {
    public:
        IRLoader() = default;

        // `initialWetMixProportion01` must be the current irMix value
        // (0..1) *before* prepare() runs the internal DryWetMixer's
        // reset(): see the same gotcha documented on cryp::Voicing::prepare().
        // Message-thread-only (see the class-level threading comment above) -
        // serialised against loadImpulseResponse() via messageThreadMutex.
        void prepare (const juce::dsp::ProcessSpec& spec, float initialWetMixProportion01);

        // Takes effect at the next applyPendingChanges().
        void reset() noexcept { resetPending.store (true, std::memory_order_release); }

        // Audio thread: call once per block, also while the IR stage is
        // bypassed. Wait-free; a contended stage is retried on the next block.
        void applyPendingChanges() noexcept;

        void setWetMixProportion (float wetMixProportion01) noexcept { mixer.setWetMixProportion (wetMixProportion01); }

        // Audio thread, or before prepare(). Switching crossfades; while off,
        // process() flushes the convolver with silence for one IR length and
        // then leaves the block bit-exactly alone.
        void setEnabled (bool shouldBeEnabled) noexcept { enableGain.setTargetValue (shouldBeEnabled ? 1.0f : 0.0f); }

        // Stages a new impulse response; not for the audio thread.
        // `irSampleRate` is the rate the samples were captured at; Convolution
        // resamples to the session rate.
        void loadImpulseResponse (juce::AudioBuffer<float> irBuffer, double irSampleRate);

        // Restores the safe-by-default state: the correctly-rate-tagged
        // single-sample identity impulse response prepare() installs, i.e. a
        // bit-exact passthrough, and a reported tail length of 0. This is what
        // an IR slot's "None" entry calls (issue #21's slot mechanics) - the
        // convolution engine has no "unload" of its own, so "no IR" has to be
        // expressed as an explicit identity load. Message-thread only, and
        // serialised against prepare()/loadImpulseResponse() by the same
        // mutex. Safe to call before prepare(): it then falls back to the
        // ProcessSpec default rate, exactly as an unprepared Convolution
        // would.
        void clearImpulseResponse();

        // Issue #58: the currently-loaded IR's own duration in seconds
        // (numSamples / irSampleRate at the time it was loaded - a duration
        // is invariant under Convolution's internal resampling to the
        // session rate, so this doesn't need to track the session sample
        // rate separately). 0.0 while only the safe-by-default single-sample
        // identity IR is installed (i.e. before any real IR has been
        // loaded). CryptaAudioProcessor::getTailLengthSeconds() reports this
        // to the host so bounce/freeze/render-tail decisions account for the
        // actual convolution tail once a real cab IR is loaded, rather than
        // a hardcoded 0.
        double getTailLengthSeconds() const noexcept { return loadedIrTailSeconds.load (std::memory_order_relaxed); }

        // In-place: convolution + irMix dry/wet blend. Blocks must not exceed
        // the prepared block size.
        void process (juce::dsp::AudioBlock<float>& block) noexcept;

    private:
        juce::dsp::Convolution convolution;
        juce::dsp::DryWetMixer<float> mixer;

        // See setEnabled(). `scratch` holds the unprocessed block during the
        // crossfade and the silence used to flush.
        juce::SmoothedValue<float> enableGain { 1.0f };
        juce::AudioBuffer<float> scratch;
        int flushSamplesRemaining = 0;

        // See getTailLengthSeconds() above. 0.0 until a real IR is loaded
        // (the identity IR installed by prepare() has a negligible/zero
        // tail by design).
        std::atomic<double> loadedIrTailSeconds { 0.0 };

        // False while the slot is empty, i.e. holds the identity IR.
        bool userImpulseResponseLoaded = false;

        // The rate prepare() was last called with; see clearImpulseResponse().
        // Defaults to juce::dsp::ProcessSpec's own conventional default so a
        // pre-prepare() call behaves no worse than the JUCE fallback it
        // replaces.
        double preparedSampleRate = 44100.0;

        // See the class-level threading comment.
        void stage (juce::AudioBuffer<float> irBuffer, double irSampleRate, bool normalise);

        mutable std::recursive_mutex messageThreadMutex;

        // The hand-off to the audio thread, guarded by stageLock.
        juce::SpinLock stageLock;
        juce::AudioBuffer<float> stagedIr;
        double stagedSampleRate = 0.0;
        bool stagedNormalise = false;
        bool stagePending = false;

        std::atomic<bool> resetPending { false };
    };
}
