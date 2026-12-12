#include "PluginProcessor.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <thread>

// Issue #132, CRYPTA-06: the slot's bookkeeping strings were written by whoever
// loaded an IR and read by preset save and state save with no synchronisation.
// A trip-wire rather than a proof: there is no thread sanitizer job yet.
TEST_CASE ("IR slot: state saves while another thread swaps IRs", "[ir][processor][threading]")
{
    CryptaAudioProcessor processor;
    processor.prepareToPlay (48000.0, 256);

    std::atomic<bool> done { false };

    std::thread loader ([&]
    {
        for (int i = 0; i < 100; ++i)
        {
            if (i % 5 == 4)
                processor.clearImpulseResponse();
            else
                processor.loadFactoryImpulseResponse (i % processor.getNumFactoryImpulseResponses());
        }

        done = true;
    });

    auto allDigestsWellFormed = true;

    while (! done)
    {
        const auto hash = processor.getCurrentIrContentHash();
        allDigestsWellFormed = allDigestsWellFormed && (hash.isEmpty() || hash.length() == 64);

        juce::MemoryBlock state;
        processor.getStateInformation (state);
    }

    loader.join();
    CHECK (allDigestsWellFormed);
}
