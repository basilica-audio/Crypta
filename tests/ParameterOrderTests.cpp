#include "PluginProcessor.h"

#include <catch2/catch_test_macros.hpp>

#include <utility>
#include <vector>

// AU parameter order pin (basilica-audio/.github#14, crypta#132 / CRYPTA-07).
//
// JUCE sorts the AUv2 parameter list by (versionHint, hash of the ID), and
// Logic Pro / GarageBand address parameters by that index. Adding a parameter
// with the same hint as the others moves the index of existing ones.
//
// Rules:
//   * Parameters in the latest released tag (v0.4.1) keep hint 1, forever.
//   * A parameter added later gets hint = major * 10000 + minor * 100 + patch
//     of the release that first ships it (v0.4.2 -> 402, v0.5.0 -> 500). Once
//     released, its hint never changes.
//   * A shipped parameter is never removed.
//
// NEXT NEW PARAMETER: give it that release's hint in ParameterLayout.cpp and
// append it to the table below with the same hint.
//
// A parameter added, removed or re-hinted without editing this table fails the
// test, which forces that decision to be made on purpose.
namespace
{
    // In declaration order. Hint 1 = shipped in v0.4.1 or earlier.
    const std::vector<std::pair<const char*, int>> expectedParameters {
        { "inputGain", 1 },
        { "outputGain", 1 },
        { "bypass", 1 },
        { "outputClip", 1 },
        { "gateEnabled", 1 },
        { "gateThreshold", 1 },
        { "gateRatio", 1 },
        { "gateAttack", 1 },
        { "gateRelease", 1 },
        { "splitLowHz", 1 },
        { "splitHighHz", 1 },
        { "lowCompThreshold", 1 },
        { "lowCompRatio", 1 },
        { "lowCompAttack", 1 },
        { "lowCompRelease", 1 },
        { "lowCompMakeup", 1 },
        { "lowCompMix", 1 },
        { "lowGrowl", 1 },
        { "lowGrowlAmount", 1 },
        { "lowGrowlTone", 1 },
        { "lowLevel", 1 },
        { "midDrive", 1 },
        { "midLevel", 1 },
        { "highTightHz", 1 },
        { "highVoicing", 1 },
        { "highDrive", 1 },
        { "highTone", 1 },
        { "highBlend", 1 },
        { "highLevel", 1 },
        { "eqEnabled", 1 },
        { "eqLowShelfFreq", 1 },
        { "eqLowShelfGain", 1 },
        { "eqPeak1Freq", 1 },
        { "eqPeak1Gain", 1 },
        { "eqPeak1Q", 1 },
        { "eqPeak2Freq", 1 },
        { "eqPeak2Gain", 1 },
        { "eqPeak2Q", 1 },
        { "eqHighShelfFreq", 1 },
        { "eqHighShelfGain", 1 },
        { "irEnabled", 1 },
        { "irMix", 1 },
        { "driveEngine", 1 },
        { "highBias", 1 },
        { "lowCompDetector", 1 },
        { "lowCompKnee", 1 },
        { "lowCompAutoRelease", 1 },
        { "lowCompAutoMakeup", 1 },
        { "gateMode", 1 },
        { "gateHysteresis", 1 },
        { "gateHold", 1 },
        { "gateScHpf", 1 },
        { "gateRange", 1 },
        { "clipCeiling", 1 },
    };
}

TEST_CASE ("AU parameter order: every parameter's ID and version hint is pinned", "[parameters][au-order]")
{
    CryptaAudioProcessor processor;
    const auto& params = processor.getParameters();

    REQUIRE (params.size() == (int) expectedParameters.size());

    for (int i = 0; i < params.size(); ++i)
    {
        INFO ("parameter index " << i);
        auto* withId = dynamic_cast<juce::AudioProcessorParameterWithID*> (params[i]);
        REQUIRE (withId != nullptr);

        CHECK (withId->paramID.toStdString() == expectedParameters[(size_t) i].first);
        CHECK (withId->getVersionHint() == expectedParameters[(size_t) i].second);
    }
}
