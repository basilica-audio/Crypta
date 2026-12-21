#include "PluginProcessor.h"
#include "TestHelpers.h"
#include "params/ParameterIds.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

// Issue #130: prepareToPlay() replaced the loaded impulse response with the
// identity IR, while the processor kept reporting the cabinet as loaded.
namespace
{
    constexpr int irLength = 4800; // 0.1 s at 48 kHz

    juce::AudioBuffer<float> makeDecayingIr()
    {
        juce::AudioBuffer<float> ir (2, irLength);

        for (int channel = 0; channel < ir.getNumChannels(); ++channel)
            for (int sample = 0; sample < irLength; ++sample)
                ir.setSample (channel, sample, std::exp (-static_cast<float> (sample) / 8.0f));

        return ir;
    }

    void isolateIrStage (CryptaAudioProcessor& processor)
    {
        TestHelpers::setParameter (processor, ParamIDs::irEnabled, 1.0f);
        TestHelpers::setParameter (processor, ParamIDs::irMix, 100.0f);
        TestHelpers::setParameter (processor, ParamIDs::eqEnabled, 0.0f);
        TestHelpers::setParameter (processor, ParamIDs::gateEnabled, 0.0f);
        TestHelpers::setParameter (processor, ParamIDs::midDrive, 0.0f);
        TestHelpers::setParameter (processor, ParamIDs::highDrive, 0.0f);
    }

    // Returns the last of 24 blocks. juce::dsp::Convolution installs a new
    // engine from a background thread, hence the wall-clock wait.
    juce::AudioBuffer<float> renderTail (CryptaAudioProcessor& processor, double sampleRate, int blockSize)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        for (int block = 0; block < 24; ++block)
        {
            juce::Thread::sleep (15);
            TestHelpers::fillWithSine (buffer, sampleRate, 1200.0, 0.5f, block * blockSize);
            processor.processBlock (buffer, midi);
        }

        return buffer;
    }

    double differenceRms (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
    {
        juce::AudioBuffer<float> difference;
        difference.makeCopyOf (a);

        for (int channel = 0; channel < difference.getNumChannels(); ++channel)
            difference.addFrom (channel, 0, b, channel, 0, difference.getNumSamples(), -1.0f);

        return TestHelpers::rms (difference);
    }

    void checkIrStillPlays (CryptaAudioProcessor& processor, double sampleRate, int blockSize)
    {
        CHECK (processor.getTailLengthSeconds() == Catch::Approx (0.1).margin (1.0e-6));

        CryptaAudioProcessor passthrough;
        TestHelpers::restorePreviousStartupState (passthrough);
        isolateIrStage (passthrough);
        passthrough.prepareToPlay (sampleRate, blockSize);

        const auto reference = renderTail (passthrough, sampleRate, blockSize);
        const auto withIr = renderTail (processor, sampleRate, blockSize);

        REQUIRE (TestHelpers::rms (reference) > 0.0);
        CHECK (differenceRms (withIr, reference) > 0.05 * TestHelpers::rms (reference));
    }
}

TEST_CASE ("IR slot: a loaded IR survives a re-prepare at a new rate and block size", "[ir][processor]")
{
    CryptaAudioProcessor processor;
    TestHelpers::restorePreviousStartupState (processor);
    isolateIrStage (processor);
    processor.prepareToPlay (48000.0, 512);
    processor.loadImpulseResponse (makeDecayingIr(), 48000.0);

    processor.prepareToPlay (96000.0, 256);

    checkIrStillPlays (processor, 96000.0, 256);
}

TEST_CASE ("IR slot: an IR loaded before the first prepareToPlay survives it", "[ir][processor]")
{
    CryptaAudioProcessor processor;
    TestHelpers::restorePreviousStartupState (processor);
    isolateIrStage (processor);
    processor.loadImpulseResponse (makeDecayingIr(), 48000.0);

    processor.prepareToPlay (48000.0, 512);

    checkIrStillPlays (processor, 48000.0, 512);
}
