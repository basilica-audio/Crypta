#include "PluginProcessor.h"
#include "TestHelpers.h"
#include "params/ParameterIds.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>

// Issue #131: the loaded IR was not part of the host session state, so a
// reopened project restored irEnabled/irMix against the identity IR.
namespace
{
    constexpr double rate = 48000.0;
    constexpr int blockSize = 512;

    struct ScopedDirectory
    {
        ScopedDirectory()
            : dir (juce::File::getSpecialLocation (juce::File::tempDirectory)
                       .getChildFile ("CryptaIrStateTests_" + juce::Uuid().toString()))
        {
            dir.createDirectory();
        }

        ~ScopedDirectory() { dir.deleteRecursively(); }

        juce::File dir;
    };

    void isolate (CryptaAudioProcessor& processor, const juce::File& scratch)
    {
        processor.setBundledIrCacheDirectoryForTests (scratch.getChildFile ("cache"));
        TestHelpers::setParameter (processor, ParamIDs::irEnabled, 1.0f);
        TestHelpers::setParameter (processor, ParamIDs::irMix, 100.0f);
    }

    juce::AudioBuffer<float> render (CryptaAudioProcessor& processor)
    {
        processor.prepareToPlay (rate, blockSize);
        processor.reset();

        juce::AudioBuffer<float> buffer (2, blockSize * 16);
        TestHelpers::fillWithSine (buffer, rate, 900.0, 0.25f);
        TestHelpers::renderThrough (processor, buffer, blockSize);
        return buffer;
    }

    float maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
    {
        float difference = 0.0f;

        for (int channel = 0; channel < a.getNumChannels(); ++channel)
            for (int sample = 0; sample < a.getNumSamples(); ++sample)
                difference = juce::jmax (difference, std::abs (a.getSample (channel, sample)
                                                               - b.getSample (channel, sample)));

        return difference;
    }

    juce::File writeIrFile (const juce::File& folder)
    {
        juce::AudioBuffer<float> ir (1, 192);
        ir.clear();
        ir.setSample (0, 0, 0.9f);
        ir.setSample (0, 23, -0.4f);

        const auto file = folder.getChildFile ("cab.wav");
        juce::WavAudioFormat format;
        auto stream = file.createOutputStream();
        REQUIRE (stream != nullptr);

        const std::unique_ptr<juce::AudioFormatWriter> writer (
            format.createWriterFor (stream.get(), rate, 1, 24, {}, 0));
        REQUIRE (writer != nullptr);
        stream.release(); // the writer owns it now
        REQUIRE (writer->writeFromAudioSampleBuffer (ir, 0, ir.getNumSamples()));

        return file;
    }
}

TEST_CASE ("State: a bundled IR is restored with the session and renders identically", "[state][ir]")
{
    ScopedDirectory scratch;

    CryptaAudioProcessor original;
    TestHelpers::restorePreviousStartupState (original);
    isolate (original, scratch.dir);
    original.prepareToPlay (rate, blockSize);
    REQUIRE (original.loadFactoryImpulseResponse (0));

    juce::MemoryBlock state;
    original.getStateInformation (state);

    CryptaAudioProcessor restored;
    TestHelpers::restorePreviousStartupState (restored);
    restored.setBundledIrCacheDirectoryForTests (scratch.dir.getChildFile ("cache"));
    restored.setStateInformation (state.getData(), static_cast<int> (state.getSize()));

    CHECK (restored.getCurrentIrContentHash() == original.getCurrentIrContentHash());
    CHECK (maxDifference (render (original), render (restored)) < 1.0e-5f);
}

TEST_CASE ("State: an empty IR slot is restored as empty", "[state][ir]")
{
    ScopedDirectory scratch;

    CryptaAudioProcessor empty;
    TestHelpers::restorePreviousStartupState (empty);
    juce::MemoryBlock state;
    empty.getStateInformation (state);

    CryptaAudioProcessor processor;
    TestHelpers::restorePreviousStartupState (processor);
    isolate (processor, scratch.dir);
    REQUIRE (processor.loadFactoryImpulseResponse (0));

    processor.setStateInformation (state.getData(), static_cast<int> (state.getSize()));

    CHECK (processor.getCurrentIrContentHash().isEmpty());
    CHECK (processor.getTailLengthSeconds() == 0.0);
}

TEST_CASE ("State: a missing IR file is reported and its reference is not lost", "[state][ir]")
{
    ScopedDirectory scratch;
    const auto file = writeIrFile (scratch.dir);

    CryptaAudioProcessor original;
    TestHelpers::restorePreviousStartupState (original);
    isolate (original, scratch.dir);
    REQUIRE (original.loadImpulseResponseFromFile (file));
    const auto hash = original.getCurrentIrContentHash();

    juce::MemoryBlock state;
    original.getStateInformation (state);
    REQUIRE (file.deleteFile());

    CryptaAudioProcessor restored;
    TestHelpers::restorePreviousStartupState (restored);
    restored.setBundledIrCacheDirectoryForTests (scratch.dir.getChildFile ("cache"));
    restored.setStateInformation (state.getData(), static_cast<int> (state.getSize()));

    CHECK (restored.getCurrentIrContentHash().isEmpty());
    CHECK (restored.getPresetIrNotice().isNotEmpty());

    // Saving again on a machine without the file must keep the reference.
    juce::MemoryBlock resaved;
    restored.getStateInformation (resaved);
    writeIrFile (scratch.dir);

    CryptaAudioProcessor later;
    TestHelpers::restorePreviousStartupState (later);
    later.setBundledIrCacheDirectoryForTests (scratch.dir.getChildFile ("cache"));
    later.setStateInformation (resaved.getData(), static_cast<int> (resaved.getSize()));

    CHECK (later.getCurrentIrContentHash() == hash);
}
