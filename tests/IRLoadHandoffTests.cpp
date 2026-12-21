#include "PluginProcessor.h"
#include "TestHelpers.h"
#include "dsp/IRLoader.h"
#include "params/ParameterIds.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>

// Issue #129: juce::dsp::Convolution's load queue has one producer slot, and
// process() is a producer too. A load or clear made on another thread therefore
// has to be handed to the audio thread instead of calling into Convolution.
namespace
{
    constexpr double rate = 48000.0;
    constexpr int blockSize = 512;

    juce::AudioBuffer<float> makeDecayingIr (int length)
    {
        juce::AudioBuffer<float> ir (2, length);

        for (int channel = 0; channel < ir.getNumChannels(); ++channel)
            for (int sample = 0; sample < length; ++sample)
                ir.setSample (channel, sample, std::exp (-static_cast<float> (sample) / 8.0f));

        return ir;
    }

    float processAndMeasureChange (cryp::IRLoader& loader, int blockIndex)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        TestHelpers::fillWithSine (buffer, rate, 400.0, 0.5f, blockIndex * blockSize);

        juce::AudioBuffer<float> input;
        input.makeCopyOf (buffer);

        juce::dsp::AudioBlock<float> block (buffer);
        loader.process (block);

        float change = 0.0f;

        for (int channel = 0; channel < 2; ++channel)
            for (int sample = 0; sample < blockSize; ++sample)
                change = juce::jmax (change, std::abs (buffer.getSample (channel, sample)
                                                       - input.getSample (channel, sample)));

        return change;
    }
}

TEST_CASE ("IRLoader: a load from outside process() is handed to the audio thread", "[ir][dsp][threading]")
{
    cryp::IRLoader loader;
    loader.prepare ({ rate, static_cast<juce::uint32> (blockSize), 2 }, 1.0f);

    for (int block = 0; block < 8; ++block)
        processAndMeasureChange (loader, block);

    loader.loadImpulseResponse (makeDecayingIr (64), rate);

    // Long enough for the background thread to build an engine, had the load
    // been posted from this thread.
    juce::Thread::sleep (200);

    // The first process() call only posts the load, so it still plays the
    // previous (identity) IR.
    CHECK (processAndMeasureChange (loader, 8) < 1.0e-4f);

    auto changed = false;

    for (int block = 9; block < 40 && ! changed; ++block)
    {
        juce::Thread::sleep (15);
        changed = processAndMeasureChange (loader, block) > 0.05f;
    }

    CHECK (changed);
}

TEST_CASE ("IR slot: loading and clearing while audio runs stays finite", "[ir][processor][threading]")
{
    CryptaAudioProcessor processor;
    TestHelpers::restorePreviousStartupState (processor);
    TestHelpers::setParameter (processor, ParamIDs::irEnabled, 1.0f);
    TestHelpers::setParameter (processor, ParamIDs::irMix, 100.0f);
    processor.prepareToPlay (rate, 128);

    std::atomic<bool> done { false };

    std::thread loaderThread ([&]
    {
        for (int iteration = 0; iteration < 300; ++iteration)
        {
            if (iteration % 3 == 2)
                processor.clearImpulseResponse();
            else
                processor.loadImpulseResponse (makeDecayingIr (64 + (iteration % 7) * 600), rate);

            juce::Thread::sleep (1);
        }

        done = true;
    });

    juce::AudioBuffer<float> buffer (2, 128);
    juce::MidiBuffer midi;
    auto allFinite = true;

    for (int block = 0; ! done; ++block)
    {
        TestHelpers::fillWithSine (buffer, rate, 220.0, 0.5f, block * 128);
        processor.processBlock (buffer, midi);
        allFinite = allFinite && TestHelpers::allSamplesFinite (buffer);

        // reset() may arrive between any two blocks.
        if (block % 97 == 0)
            processor.reset();
    }

    loaderThread.join();
    CHECK (allFinite);
}

TEST_CASE ("IRLoader: clearing an empty slot leaves the render bit-identical", "[ir][dsp]")
{
    cryp::IRLoader untouched;
    cryp::IRLoader cleared;

    for (auto* loader : { &untouched, &cleared })
        loader->prepare ({ rate, static_cast<juce::uint32> (blockSize), 2 }, 1.0f);

    cleared.clearImpulseResponse();

    auto differingBlocks = 0;

    for (int index = 0; index < 40; ++index)
    {
        juce::AudioBuffer<float> expected (2, blockSize);
        TestHelpers::fillWithSine (expected, rate, 400.0, 0.5f, index * blockSize);

        juce::AudioBuffer<float> actual;
        actual.makeCopyOf (expected);

        juce::dsp::AudioBlock<float> expectedBlock (expected);
        juce::dsp::AudioBlock<float> actualBlock (actual);
        untouched.process (expectedBlock);
        cleared.process (actualBlock);

        for (int channel = 0; channel < 2; ++channel)
            if (std::memcmp (expected.getReadPointer (channel), actual.getReadPointer (channel),
                             sizeof (float) * static_cast<size_t> (blockSize)) != 0)
                ++differingBlocks;

        // Time for Convolution's background thread to build a replacement
        // engine, had one been requested.
        juce::Thread::sleep (5);
    }

    CHECK (differingBlocks == 0);
}
