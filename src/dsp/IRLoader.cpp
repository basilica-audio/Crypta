#include "IRLoader.h"

namespace
{
    // A single-sample, unity-gain impulse response tagged with the *actual*
    // session sample rate, so juce::dsp::Convolution's internal resampling
    // step (juce_Convolution.cpp's resampleImpulseResponse()) is a no-op
    // (exact rate match) rather than smearing/attenuating the impulse - see
    // the class-level comment in IRLoader.h for why this matters.
    juce::AudioBuffer<float> makeIdentityImpulseResponse()
    {
        juce::AudioBuffer<float> identity (2, 1);
        identity.setSample (0, 0, 1.0f);
        identity.setSample (1, 0, 1.0f);
        return identity;
    }
}

namespace cryp
{
    void IRLoader::prepare (const juce::dsp::ProcessSpec& spec, float initialWetMixProportion01)
    {
        const std::lock_guard<std::recursive_mutex> lock (messageThreadMutex);

        // Remembered for clearImpulseResponse(), which has to tag the identity
        // IR with the same rate this call does.
        preparedSampleRate = spec.sampleRate;

        // Drain the stage: convolution.prepare() below installs whatever is
        // queued, so the first block already plays it.
        juce::AudioBuffer<float> pendingIr;
        double pendingRate = 0.0;
        bool pendingNormalise = false;
        bool pending = false;

        {
            const juce::SpinLock::ScopedLockType stageGuard (stageLock);
            pending = std::exchange (stagePending, false);
            pendingIr = std::move (stagedIr);
            pendingRate = stagedSampleRate;
            pendingNormalise = stagedNormalise;
        }

        resetPending.store (false, std::memory_order_release);

        // Only an empty slot gets the identity IR, tagged with this session's
        // rate (see IRLoader.h). A loaded IR must not be replaced here (issue
        // #130): Convolution keeps it and resamples it for the new spec.
        if (! userImpulseResponseLoaded)
        {
            convolution.loadImpulseResponse (makeIdentityImpulseResponse(),
                                              spec.sampleRate,
                                              juce::dsp::Convolution::Stereo::yes,
                                              juce::dsp::Convolution::Trim::no,
                                              juce::dsp::Convolution::Normalise::no);
        }
        else if (pending)
        {
            convolution.loadImpulseResponse (std::move (pendingIr),
                                              pendingRate,
                                              juce::dsp::Convolution::Stereo::yes,
                                              juce::dsp::Convolution::Trim::no,
                                              pendingNormalise ? juce::dsp::Convolution::Normalise::yes
                                                               : juce::dsp::Convolution::Normalise::no);
        }

        convolution.prepare (spec);

        // Prime the mix *before* prepare() so the mixer's internal reset()
        // (called at the end of DryWetMixer::prepare()) snaps its smoothed
        // dry/wet volumes to the correct starting point instead of a stale
        // default (JUCE 8.0.14 DryWetMixer gotcha).
        mixer.setMixingRule (juce::dsp::DryWetMixingRule::linear);
        mixer.setWetMixProportion (initialWetMixProportion01);
        mixer.prepare (spec);

        // Convolution() defaults to Latency{0} (zero added latency by
        // construction), so the dry path never needs compensating delay.
        mixer.setWetLatency (0.0f);
    }

    void IRLoader::clearImpulseResponse()
    {
        const std::lock_guard<std::recursive_mutex> lock (messageThreadMutex);

        // An empty slot already holds (or has staged) the identity IR. Loading
        // it again would make Convolution crossfade between two equal engines,
        // which is not bit-exact and depends on its background thread's timing,
        // so restoring a session without an IR would not render repeatably.
        if (! userImpulseResponseLoaded)
            return;

        // Tagged with the prepared session rate so Convolution does not
        // resample (and smear) the single-sample impulse.
        stage (makeIdentityImpulseResponse(), preparedSampleRate, false);

        loadedIrTailSeconds = 0.0;
        userImpulseResponseLoaded = false;
    }

    void IRLoader::loadImpulseResponse (juce::AudioBuffer<float> irBuffer, double irSampleRate)
    {
        const std::lock_guard<std::recursive_mutex> lock (messageThreadMutex);

        // Issue #58: a duration in seconds is invariant under resampling, so
        // this is the tail length at any session rate.
        loadedIrTailSeconds = irSampleRate > 0.0
                                  ? static_cast<double> (irBuffer.getNumSamples()) / irSampleRate
                                  : 0.0;
        userImpulseResponseLoaded = true;

        stage (std::move (irBuffer), irSampleRate, true);
    }

    void IRLoader::stage (juce::AudioBuffer<float> irBuffer, double irSampleRate, bool normalise)
    {
        const juce::SpinLock::ScopedLockType stageGuard (stageLock);

        // Swapped, so a superseded staged IR is freed by this thread when
        // irBuffer goes out of scope, after the lock is released.
        std::swap (stagedIr, irBuffer);
        stagedSampleRate = irSampleRate;
        stagedNormalise = normalise;
        stagePending = true;
    }

    void IRLoader::applyPendingChanges() noexcept
    {
        if (resetPending.exchange (false, std::memory_order_acq_rel))
        {
            convolution.reset();
            mixer.reset();
        }

        const juce::SpinLock::ScopedTryLockType stageGuard (stageLock);

        if (! stageGuard.isLocked() || ! stagePending)
            return;

        stagePending = false;
        convolution.loadImpulseResponse (std::move (stagedIr),
                                          stagedSampleRate,
                                          juce::dsp::Convolution::Stereo::yes,
                                          juce::dsp::Convolution::Trim::no,
                                          stagedNormalise ? juce::dsp::Convolution::Normalise::yes
                                                          : juce::dsp::Convolution::Normalise::no);
    }
}
