#include "PluginProcessor.h"
#include "TestHelpers.h"
#include "params/ParameterIds.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

// Issue #132, CRYPTA-08.
namespace
{
    float irEnabledValue (CryptaAudioProcessor& processor)
    {
        return processor.apvts.getRawParameterValue (ParamIDs::irEnabled)->load();
    }

    juce::MemoryBlock asState (const juce::XmlElement& xml)
    {
        juce::MemoryBlock block;
        juce::AudioProcessor::copyXmlToBinary (xml, block);
        return block;
    }
}

TEST_CASE ("State: unusable data leaves the current settings alone", "[state][robustness]")
{
    CryptaAudioProcessor processor;
    TestHelpers::restorePreviousStartupState (processor);
    TestHelpers::setParameter (processor, ParamIDs::irEnabled, 1.0f);

    processor.setStateInformation (nullptr, 0);

    const char garbage[] = "not a plugin state at all, not even close";
    processor.setStateInformation (garbage, static_cast<int> (sizeof (garbage)));

    const auto foreign = asState (juce::XmlElement ("SomebodyElse"));
    processor.setStateInformation (foreign.getData(), static_cast<int> (foreign.getSize()));

    CHECK (irEnabledValue (processor) == 1.0f);
}

TEST_CASE ("State: a newer stateVersion still restores the parameters it shares", "[state][robustness]")
{
    CryptaAudioProcessor source;
    TestHelpers::restorePreviousStartupState (source);
    TestHelpers::setParameter (source, ParamIDs::irEnabled, 1.0f);

    juce::MemoryBlock saved;
    source.getStateInformation (saved);

    const auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), static_cast<int> (saved.getSize()));
    REQUIRE (xml != nullptr);
    xml->setAttribute ("stateVersion", 999);
    const auto future = asState (*xml);

    CryptaAudioProcessor processor;
    TestHelpers::restorePreviousStartupState (processor);
    processor.setStateInformation (future.getData(), static_cast<int> (future.getSize()));

    CHECK (irEnabledValue (processor) == 1.0f);
}

TEST_CASE ("IR slot: odd channel layouts and an oversized block stay finite", "[ir][processor][robustness]")
{
    constexpr double rate = 48000.0;

    for (const auto channels : { 1, 2, 8 })
    {
        INFO ("IR channels " << channels);

        CryptaAudioProcessor processor;
        TestHelpers::restorePreviousStartupState (processor);
        TestHelpers::setParameter (processor, ParamIDs::irEnabled, 1.0f);

        juce::AudioBuffer<float> ir (channels, 256);
        ir.clear();

        for (int channel = 0; channel < channels; ++channel)
            ir.setSample (channel, 0, 0.5f);

        processor.loadImpulseResponse (std::move (ir), rate);
        processor.prepareToPlay (rate, 128);

        // Eight times the block size the host promised.
        juce::AudioBuffer<float> buffer (2, 1024);
        juce::MidiBuffer midi;
        TestHelpers::fillWithSine (buffer, rate, 220.0, 0.5f);
        processor.processBlock (buffer, midi);

        CHECK (TestHelpers::allSamplesFinite (buffer));
        CHECK (TestHelpers::rms (buffer) > 0.0);
    }
}
