#include "PluginProcessor.h"
#include "TestHelpers.h"
#include "params/ParameterIds.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>

// Issue #132, CRYPTA-05: the convolver was frozen while the IR stage was off,
// so switching it on again replayed the tail from when it was last on.
TEST_CASE ("IR stage: re-enabling does not replay audio from before it was disabled", "[ir][processor]")
{
    constexpr double rate = 48000.0;
    constexpr int blockSize = 512;

    CryptaAudioProcessor processor;
    TestHelpers::restorePreviousStartupState (processor);
    TestHelpers::setParameter (processor, ParamIDs::irEnabled, 1.0f);
    TestHelpers::setParameter (processor, ParamIDs::irMix, 100.0f);
    TestHelpers::setParameter (processor, ParamIDs::gateEnabled, 0.0f);

    // Half a second of slowly decaying echoes.
    juce::AudioBuffer<float> ir (2, 24000);
    ir.clear();

    for (int channel = 0; channel < 2; ++channel)
        for (int sample = 0; sample < ir.getNumSamples(); sample += 480)
            ir.setSample (channel, sample, std::exp (-static_cast<float> (sample) / 24000.0f));

    processor.loadImpulseResponse (std::move (ir), rate);
    processor.prepareToPlay (rate, blockSize);

    juce::AudioBuffer<float> buffer (2, blockSize);
    juce::MidiBuffer midi;

    const auto run = [&] (int blocks, float amplitude)
    {
        float peak = 0.0f;

        for (int block = 0; block < blocks; ++block)
        {
            TestHelpers::fillWithSine (buffer, rate, 900.0, amplitude, block * blockSize);
            processor.processBlock (buffer, midi);
            peak = juce::jmax (peak, buffer.getMagnitude (0, blockSize));
        }

        return peak;
    };

    REQUIRE (run (64, 0.5f) > 0.01f);

    TestHelpers::setParameter (processor, ParamIDs::irEnabled, 0.0f);
    run (200, 0.0f); // about two seconds of silence

    TestHelpers::setParameter (processor, ParamIDs::irEnabled, 1.0f);
    CHECK (run (8, 0.0f) < 1.0e-6f);
}
