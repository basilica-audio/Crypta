#include "PluginProcessor.h"
#include "TestHelpers.h"
#include "params/ParameterIds.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

// The sound a NEW instance makes (presets/factory/default.json): tight modern
// clank at bypass loudness. Every case drives a freshly constructed processor,
// so it measures the shipped Default and nothing else.
namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    void prepare (CryptaAudioProcessor& processor)
    {
        processor.setPlayConfigDetails (2, 2, sampleRate, blockSize);
        processor.prepareToPlay (sampleRate, blockSize);
        processor.reset();
    }

    juce::AudioBuffer<float> render (const juce::AudioBuffer<float>& input, bool bypassed)
    {
        CryptaAudioProcessor processor;

        if (bypassed)
            TestHelpers::setParameter (processor, ParamIDs::bypass, 1.0f);

        prepare (processor);

        juce::AudioBuffer<float> buffer;
        buffer.makeCopyOf (input);
        TestHelpers::renderThrough (processor, buffer, blockSize);
        return buffer;
    }

    double levelDb (double gain) { return juce::Decibels::gainToDecibels (gain, -200.0); }

    // Energy of channel 0 between two frequencies, in dB (arbitrary reference).
    double bandEnergyDb (const juce::AudioBuffer<float>& buffer, double fromHz, double toHz)
    {
        constexpr int fftOrder = 17;
        constexpr int fftSize = 1 << fftOrder;

        juce::dsp::FFT fft (fftOrder);
        std::vector<float> data (static_cast<size_t> (fftSize) * 2, 0.0f);
        std::copy_n (buffer.getReadPointer (0), juce::jmin (fftSize, buffer.getNumSamples()), data.begin());
        fft.performFrequencyOnlyForwardTransform (data.data());

        const auto binWidth = sampleRate / fftSize;
        double energy = 0.0;

        for (auto bin = static_cast<int> (fromHz / binWidth); bin < static_cast<int> (toHz / binWidth); ++bin)
            energy += static_cast<double> (data[static_cast<size_t> (bin)]) * data[static_cast<size_t> (bin)];

        return 10.0 * std::log10 (energy + 1.0e-30);
    }

    // Harmonic distortion of a bin-centred sine at -12 dBFS, from the settled
    // second half of a 2 s render (rectangular window).
    double thd (double requestedHz)
    {
        constexpr int fftOrder = 15;
        constexpr int fftSize = 1 << fftOrder;
        const auto hz = TestHelpers::snapToBin (requestedHz, sampleRate, fftSize);

        juce::AudioBuffer<float> input (2, static_cast<int> (2.0 * sampleRate));
        TestHelpers::fillWithSine (input, sampleRate, hz, juce::Decibels::decibelsToGain (-12.0f));
        const auto output = render (input, false);

        juce::dsp::FFT fft (fftOrder);
        std::vector<float> data (static_cast<size_t> (fftSize) * 2, 0.0f);
        std::copy_n (output.getReadPointer (0) + output.getNumSamples() - fftSize, fftSize, data.begin());
        fft.performFrequencyOnlyForwardTransform (data.data());

        const auto fundamentalBin = static_cast<int> (std::lround (hz * fftSize / sampleRate));
        double harmonics = 0.0;

        for (int harmonic = 2; harmonic <= 12 && harmonic * hz < 20000.0; ++harmonic)
        {
            const auto value = static_cast<double> (data[static_cast<size_t> (harmonic * fundamentalBin)]);
            harmonics += value * value;
        }

        return std::sqrt (harmonics) / data[static_cast<size_t> (fundamentalBin)];
    }
}

TEST_CASE ("Default voicing: a new instance sits at bypass loudness without clipping", "[default][listening]")
{
    const auto input = TestHelpers::makeBassDi (sampleRate);
    const auto wet = render (input, false);
    const auto dry = render (input, true);

    REQUIRE (TestHelpers::allSamplesFinite (wet));

    const auto difference = levelDb (TestHelpers::rms (wet)) - levelDb (TestHelpers::rms (dry));
    INFO ("Default minus bypass, RMS: " << difference << " dB");
    CHECK (std::abs (difference) <= 1.0);

    CHECK (wet.getMagnitude (0, wet.getNumSamples()) < 1.0f);
}

TEST_CASE ("Default voicing: the low-band compressor works, moderately", "[default][compressor]")
{
    CryptaAudioProcessor processor;
    prepare (processor);

    const auto input = TestHelpers::makeBassDi (sampleRate);
    juce::AudioBuffer<float> block (2, blockSize);
    juce::MidiBuffer midi;
    float deepest = 0.0f;

    for (int offset = 0; offset + blockSize <= input.getNumSamples(); offset += blockSize)
    {
        for (int channel = 0; channel < 2; ++channel)
            block.copyFrom (channel, 0, input, channel, offset, blockSize);

        processor.processBlock (block, midi);
        deepest = juce::jmax (deepest, processor.getLowBandGainReductionDb());
    }

    INFO ("deepest low-band gain reduction: " << deepest << " dB");
    CHECK (deepest >= 3.0f);
    CHECK (deepest <= 6.5f);
}

TEST_CASE ("Default voicing: scooped low mids, forward clank, restrained fizz", "[default][listening]")
{
    const auto input = TestHelpers::makeBassDi (sampleRate);
    const auto wet = render (input, false);
    const auto dry = render (input, true);

    const auto change = [&wet, &dry] (double fromHz, double toHz)
    {
        const auto delta = bandEnergyDb (wet, fromHz, toHz) - bandEnergyDb (dry, fromHz, toHz);
        WARN (fromHz << "-" << toHz << " Hz, Default vs bypass: " << delta << " dB");
        return delta;
    };

    const auto lows = change (30.0, 120.0);
    const auto body = change (120.0, 300.0);
    const auto scoop = change (300.0, 500.0);
    const auto clank = change (2000.0, 4000.0);
    const auto upper = change (4000.0, 6000.0);
    const auto fizz = change (6000.0, 12000.0);

    CHECK (std::abs (lows) <= 2.5);
    CHECK (body >= -1.0);
    CHECK (body <= 4.0);
    CHECK (scoop >= -5.0);
    CHECK (scoop <= 0.0);

    // The DI has almost nothing up here, so these are large ratios of small
    // numbers: the floor proves the drive adds clank, the ceilings stop it
    // turning harsh (the previous Default measured about +29, +19 and +13 dB
    // in the numpy model used to choose these values).
    CHECK (clank >= 10.0);
    CHECK (clank <= 23.0);
    CHECK (upper <= 14.0);
    CHECK (fizz <= 6.0);
}

TEST_CASE ("Default voicing: the lows stay clean and the top is driven", "[default][drive]")
{
    const auto lowThd = thd (55.0);
    const auto highThd = thd (1000.0);

    INFO ("THD at 55 Hz " << lowThd << ", at 1 kHz " << highThd);
    CHECK (lowThd < 0.02);
    CHECK (highThd > 0.05);
    CHECK (highThd < 0.40);
}

TEST_CASE ("Default voicing: the gate is on and silences hiss", "[default][gate]")
{
    juce::Random random (1234);
    juce::AudioBuffer<float> hiss (2, static_cast<int> (sampleRate));

    for (int channel = 0; channel < 2; ++channel)
        for (int sample = 0; sample < hiss.getNumSamples(); ++sample)
            hiss.setSample (channel, sample, (random.nextFloat() * 2.0f - 1.0f) * juce::Decibels::decibelsToGain (-70.0f));

    const auto wet = render (hiss, false);

    CHECK (levelDb (TestHelpers::rms (wet)) < levelDb (TestHelpers::rms (hiss)) - 20.0);
}

TEST_CASE ("Default voicing: only parameters every released session stores differ from the layout", "[default][state]")
{
    // replaceState() leaves a parameter a session does not mention at its
    // CURRENT value, which on a new instance is the Default preset's. So the
    // Default may only move parameters that v0.1.0 already saved; anything
    // added later has to stay at its layout default, or old sessions change.
    const juce::StringArray savedSinceFirstRelease {
        ParamIDs::outputGain, ParamIDs::gateEnabled, ParamIDs::gateThreshold,
        ParamIDs::lowCompThreshold, ParamIDs::lowCompRatio, ParamIDs::lowCompAttack,
        ParamIDs::lowCompRelease, ParamIDs::lowCompMakeup, ParamIDs::lowLevel,
        ParamIDs::highDrive, ParamIDs::highLevel, ParamIDs::eqEnabled,
        ParamIDs::eqPeak1Freq, ParamIDs::eqPeak1Gain, ParamIDs::eqPeak1Q
    };

    CryptaAudioProcessor processor;

    for (auto* parameter : processor.getParameters())
    {
        auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (parameter);
        REQUIRE (ranged != nullptr);

        if (std::abs (ranged->getValue() - parameter->getDefaultValue()) > 1.0e-4f)
        {
            INFO ("moved away from its layout default: " << ranged->paramID);
            CHECK (savedSinceFirstRelease.contains (ranged->paramID));
        }
    }
}
