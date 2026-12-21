#include "PluginProcessor.h"
#include "TestHelpers.h"
#include "params/ParameterIds.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

namespace
{
    constexpr double rate = 48000.0;
    constexpr int blockSize = 512;

    bool rendersCleanSignal (CryptaAudioProcessor& processor)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        auto finite = true;
        auto audible = false;

        for (int block = 0; block < 64; ++block)
        {
            TestHelpers::fillWithSine (buffer, rate, 110.0, 0.5f, block * blockSize);
            processor.processBlock (buffer, midi);
            finite = finite && TestHelpers::allSamplesFinite (buffer);
            audible = audible || TestHelpers::rms (buffer) > 1.0e-3;
        }

        return finite && audible;
    }

    void processFilledWith (CryptaAudioProcessor& processor, float value)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        for (int channel = 0; channel < 2; ++channel)
            juce::FloatVectorOperations::fill (buffer.getWritePointer (channel), value, blockSize);

        processor.processBlock (buffer, midi);
        CHECK (TestHelpers::allSamplesFinite (buffer));
    }
}

TEST_CASE ("Non-finite input is scrubbed and the plugin keeps playing without a reset()", "[robustness][adversarial]")
{
    for (const auto poison : { std::numeric_limits<float>::quiet_NaN(),
                               std::numeric_limits<float>::infinity(),
                               std::numeric_limits<float>::max() })
    {
        INFO ("poison " << poison);

        CryptaAudioProcessor processor;
        TestHelpers::restorePreviousStartupState (processor);
        TestHelpers::setParameter (processor, ParamIDs::irEnabled, 1.0f);
        processor.prepareToPlay (rate, blockSize);

        processFilledWith (processor, poison);

        CHECK (rendersCleanSignal (processor));
    }
}

TEST_CASE ("processBlockBypassed delays the dry signal by the reported latency", "[bypass][latency]")
{
    CryptaAudioProcessor processor;
    TestHelpers::restorePreviousStartupState (processor);
    processor.prepareToPlay (rate, blockSize);

    const auto latency = processor.getLatencySamples();
    REQUIRE (latency > 0);
    REQUIRE (latency < blockSize);

    juce::AudioBuffer<float> buffer (2, blockSize);
    juce::MidiBuffer midi;
    buffer.clear();
    buffer.setSample (0, 0, 1.0f);
    buffer.setSample (1, 0, 1.0f);

    processor.processBlockBypassed (buffer, midi);

    for (int channel = 0; channel < 2; ++channel)
    {
        CHECK (buffer.getSample (channel, 0) == 0.0f);
        CHECK (buffer.getSample (channel, latency) == 1.0f);
    }
}
