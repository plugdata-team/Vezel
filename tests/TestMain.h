#pragma once

// Every test program has one of these instead of main()
int runMain(juce::ArgumentList const& arguments);

#if JUCE_IOS
#    include <iostream>

// Only an app that is on the screen can use the GPU, and iOS stops it if it doesn't start like a normal one
struct TestApp final : juce::JUCEApplication {
    juce::String const getApplicationName() override { return juce::File::getSpecialLocation(juce::File::currentApplicationFile).getFileNameWithoutExtension(); }
    juce::String const getApplicationVersion() override { return {}; }

    void initialise(juce::String const&) override
    {
        [UIApplication sharedApplication].idleTimerDisabled = YES;
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).setAsCurrentWorkingDirectory();

        label.setJustificationType(juce::Justification::centred);
        label.setColour(juce::Label::backgroundColourId, juce::Colours::black);
        label.setOpaque(true);
        label.addToDesktop(0);
        label.setBounds(juce::Desktop::getInstance().getDisplays().getTotalBounds(false));
        label.setVisible(true);

        juce::Timer::callAfterDelay(1000, [this] {
            auto const result = runMain({ getApplicationName(), getCommandLineParameterArray() });
            std::cout << "Exit code " << result << std::endl; // run-ios.sh reads this
            std::_Exit(result);
        });
    }

    void shutdown() override { }

    juce::Label label { {}, "Running " + getApplicationName() + "...\nKeep this app open" };
};

START_JUCE_APPLICATION(TestApp)
#else
int main(int const argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI const juce;
    return runMain({ argc, argv });
}
#endif
