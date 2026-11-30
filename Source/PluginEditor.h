#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include "PluginProcessor.h"

namespace ui
{
    namespace colours
    {
        // baked crust, cream sauce, melted cheddar
        const juce::Colour bg { 0xff1b150f }, panel { 0xff2a2017 }, line { 0xff3e3022 },
                           text { 0xfffff3d6 }, dim { 0xffb8a483 }, accent { 0xffffc21a },
                           accent2 { 0xffff8a1f }, error { 0xffe5534b }, rec { 0xffe5484d };
    }

    class LookAndFeel : public juce::LookAndFeel_V4
    {
    public:
        LookAndFeel();
        void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float start, float end, juce::Slider&) override;
        void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool over, bool down) override;
        juce::Font getTextButtonFont (juce::TextButton&, int) override;
    };

    // One reference slot (A/B/C): drop or browse a song, click to select
    class DropZone : public juce::Component, public juce::FileDragAndDropTarget
    {
    public:
        std::function<void (const juce::File&)> onFile;
        std::function<void()> onSelect;
        juce::String letter, fileName;
        bool busy = false, selected = false, loaded = false;
        void browse();

        void paint (juce::Graphics&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override { repaint(); }
        bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
        void fileDragEnter (const juce::StringArray&, int, int) override { dragOver = true; repaint(); }
        void fileDragExit (const juce::StringArray&) override { dragOver = false; repaint(); }
        void filesDropped (const juce::StringArray&, int, int) override;

    private:
        bool dragOver = false;
        std::unique_ptr<juce::FileChooser> chooser;
    };

    // Step 2: Learn / Stop
    class LearnButton : public juce::Component
    {
    public:
        std::function<void()> onClick;
        MacAndCheeseProcessor::LearnState state = MacAndCheeseProcessor::LearnState::idle;
        bool learned = false, enough = false;
        float deviation = -1.0f; // learn quality: spectrum change between checks, dB
        double seconds = 0, maxSeconds = 1;
        float pulse = 0;

        void paint (juce::Graphics&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override { repaint(); }
    };

    // Matching EQ curve display (Details panel)
    class CurveView : public juce::Component
    {
    public:
        MacAndCheeseProcessor::Snapshot snap;
        float midAmt = 1, sideAmt = 1, maxCorr = 24;
        void paint (juce::Graphics&) override;
    };

    class Meter : public juce::Component
    {
    public:
        float l = 0, r = 0, gr = 1, clipDb = 0; // gr: limiter gain (linear), clipDb: clipper reduction
        void paint (juce::Graphics&) override;
    };

    // PREP: reduction per band (0-9 dB)
    class BandMeter : public juce::Component
    {
    public:
        std::array<float, mm::prepBands> db {}, boost {}; // cut (0-18 dB, down), boost (0-maxBoost dB, up)
        float maxBoost = 0; // 0 = cut only, no boost zone
        void paint (juce::Graphics&) override;
    };

    // Tame: live cut per frequency (dips going down, 0-12 dB)
    class TameView : public juce::Component
    {
    public:
        mm::Tame::Curve cut {};
        void paint (juce::Graphics&) override;
    };
}

class MacAndCheeseEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit MacAndCheeseEditor (MacAndCheeseProcessor&);
    ~MacAndCheeseEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    using Attachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ButtonAtt = juce::AudioProcessorValueTreeState::ButtonAttachment;

    // a knob with its name above and its value (or "auto ...") below
    struct Knob
    {
        juce::Slider slider;
        juce::Label name, value;
        std::unique_ptr<Attachment> att;
    };
    // a loudness knob with its own Auto switch
    struct AutoKnob : Knob
    {
        juce::TextButton autoButton { "Auto" };
        std::unique_ptr<ButtonAtt> autoAtt;
    };

    void timerCallback() override;
    void setDetails (bool);
    void setupKnob (Knob&, const juce::String& name, const char* paramId, const juce::String& tip);
    void setupAuto (AutoKnob&, const char* autoId, std::function<float()> current);
    static void place (Knob&, juce::Rectangle<int>);

    MacAndCheeseProcessor& proc;
    ui::LookAndFeel lnf;

    std::array<ui::DropZone, MacAndCheeseProcessor::numSlots> slotZones;
    ui::LearnButton learnButton;
    juce::Label messageLabel;
    juce::TextButton levelMatchButton { "Level match" }, detailsButton { "Details" };
    std::unique_ptr<ButtonAtt> levelMatchAtt;

    // 1 FIX THE MIX: one display at a time (Tame or Unclump), each with its Δ listen switch
    Knob monoBass, tame, unclump;
    ui::TameView tameView;
    ui::BandMeter bandMeter;
    juce::TextButton tameTab { "TAME" }, unclumpTab { "UNCLUMP" }, deltaTame, deltaUnclump;
    std::unique_ptr<ButtonAtt> deltaTameAtt, deltaUnclumpAtt;
    bool showTame = false;
    void setFixView (bool tameView);
    // 2 MATCH
    juce::Slider matchKnob;
    juce::Label matchLabel;
    std::unique_ptr<Attachment> matchAtt;
    // 3 LOUDNESS
    AutoKnob clip, gain, ceiling;
    juce::TextButton autoAllButton { "Auto all" };
    juce::ToggleButton limiterButton { "Limiter on" }, truePeakButton { "True peak" };
    std::unique_ptr<ButtonAtt> limiterAtt, truePeakAtt;
    ui::Meter meter;
    juce::Label readout;

    // Details panel
    ui::CurveView curve;
    juce::ComboBox eqMode;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> modeAtt;
    Knob midEq, sideEq, smoothing, maxEq;
    std::array<Knob, mm::prepBands> bands, tameBands; // per band: Unclump or Tame, following the Fix display
    // a horizontal bar with its name on the left (Max boost, Sharpness, Hits <-> Ringing)
    struct Bar
    {
        juce::Label name;
        juce::Slider slider { juce::Slider::LinearBar, juce::Slider::TextBoxRight };
        std::unique_ptr<Attachment> att;
    };
    Bar maxBoost, tameSharp, tameRinging;
    void setupBar (Bar&, const juce::String& name, const char* paramId, const juce::String& tip);
    juce::Label info;

    // everything is laid out at full size inside `content`, then drawn at uiScale so it fits laptop screens
    juce::Component content;
    static constexpr float uiScale = 0.84f;
    bool details = false;
    static constexpr int height = 560, mainWidth = 900, detailsWidth = 400;
    static constexpr int topBottom = 220; // end of the references row

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MacAndCheeseEditor)
};
