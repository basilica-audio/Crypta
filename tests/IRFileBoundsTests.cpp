#include "dsp/FactoryIRs.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <limits>

// Issue #132, CRYPTA-04: what an IR file claims is checked before it is used.
namespace
{
    juce::MemoryBlock makeWav (const juce::AudioBuffer<float>& buffer, int bitsPerSample = 24)
    {
        juce::MemoryBlock block;
        juce::WavAudioFormat format;
        auto stream = std::make_unique<juce::MemoryOutputStream> (block, false);

        const std::unique_ptr<juce::AudioFormatWriter> writer (format.createWriterFor (
            stream.get(), 48000.0, static_cast<unsigned int> (buffer.getNumChannels()), bitsPerSample, {}, 0));
        REQUIRE (writer != nullptr);
        stream.release(); // the writer owns it now

        REQUIRE (writer->writeFromAudioSampleBuffer (buffer, 0, buffer.getNumSamples()));
        return block;
    }

    juce::AudioBuffer<float> constantBuffer (int channels, int samples)
    {
        juce::AudioBuffer<float> buffer (channels, samples);

        for (int channel = 0; channel < channels; ++channel)
            juce::FloatVectorOperations::fill (buffer.getWritePointer (channel), 0.25f, samples);

        return buffer;
    }

    // Overwrites a field of the "fmt " chunk; offset 10 is the channel count,
    // offset 12 the sample rate (both little-endian).
    template <typename Value>
    void patchFormatChunk (juce::MemoryBlock& wav, size_t offset, Value value)
    {
        auto* bytes = static_cast<char*> (wav.getData());

        for (size_t i = 0; i + 4 < wav.getSize(); ++i)
        {
            if (std::memcmp (bytes + i, "fmt ", 4) == 0)
            {
                std::memcpy (bytes + i + offset, &value, sizeof (value));
                return;
            }
        }

        FAIL ("no fmt chunk");
    }

    bool decode (const juce::MemoryBlock& wav, juce::AudioBuffer<float>& out)
    {
        double rate = 0.0;
        return cryp::FactoryIRLibrary::decodeFromMemory (wav.getData(), wav.getSize(), out, rate);
    }
}

TEST_CASE ("IR files: an over-long file is cut to the ceiling and faded out", "[ir][factory][robustness]")
{
    juce::AudioBuffer<float> decoded;
    REQUIRE (decode (makeWav (constantBuffer (1, 1000000)), decoded));

    REQUIRE (decoded.getNumSamples() == cryp::FactoryIRLibrary::maximumImpulseResponseSamples);
    CHECK (std::abs (decoded.getSample (0, decoded.getNumSamples() - 1)) < 0.001f);
}

TEST_CASE ("IR files: only the first two channels are decoded", "[ir][factory][robustness]")
{
    juce::AudioBuffer<float> decoded;
    REQUIRE (decode (makeWav (constantBuffer (3, 64)), decoded));

    CHECK (decoded.getNumChannels() == 2);
}

TEST_CASE ("IR files: implausible headers and non-finite samples are refused", "[ir][factory][robustness]")
{
    juce::AudioBuffer<float> decoded;

    auto manyChannels = makeWav (constantBuffer (1, 64));
    patchFormatChunk (manyChannels, 10, static_cast<juce::uint16> (65535));
    CHECK_FALSE (decode (manyChannels, decoded));

    auto oneHertz = makeWav (constantBuffer (1, 64));
    patchFormatChunk (oneHertz, 12, static_cast<juce::uint32> (1));
    CHECK_FALSE (decode (oneHertz, decoded));

    auto poisoned = constantBuffer (1, 64);
    poisoned.setSample (0, 10, std::numeric_limits<float>::quiet_NaN());
    CHECK_FALSE (decode (makeWav (poisoned, 32), decoded));
}
