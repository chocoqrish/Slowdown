#include <juce_audio_utils/juce_audio_utils.h>
using juce::Colour;

class Processor : public juce::AudioProcessor, private juce::AsyncUpdater {
public:
    Processor() : AudioProcessor(BusesProperties().withInput("In", juce::AudioChannelSet::stereo(), true)
                                                  .withOutput("Out", juce::AudioChannelSet::stereo(), true)),
                  params(*this, nullptr, "p", layout()) {}
    static juce::AudioProcessorValueTreeState::ParameterLayout layout() {
        using namespace juce;
        return { std::make_unique<AudioParameterBool>(ParameterID{"stop",1}, "Stop", false),
                 std::make_unique<AudioParameterChoice>(ParameterID{"length",1}, "Length", StringArray{"1/2 bar","1 bar","2 bars","4 bars"}, 1),
                 std::make_unique<AudioParameterFloat>(ParameterID{"curve",1}, "Curve", 0.0f, 1.0f, 0.5f),
                 std::make_unique<AudioParameterFloat>(ParameterID{"depth",1}, "Depth", 0.0f, 1.0f, 1.0f),
                 std::make_unique<AudioParameterBool>(ParameterID{"tape",1}, "Tape Stop", false),
                 std::make_unique<AudioParameterBool>(ParameterID{"reverb",1}, "Reverb", false),
                 std::make_unique<AudioParameterBool>(ParameterID{"back",1}, "Auto Return", false),
                 std::make_unique<AudioParameterFloat>(ParameterID{"smooth",1}, "Smooth", 0.0f, 1.0f, 0.55f) };
    }
    float get(const char* id) const { return params.getRawParameterValue(id)->load(); }

    void prepareToPlay(double sr, int) override {
        rate = sr;
        ring.setSize(2, (int) (sr * 21)); ring.clear();
        verb.setSampleRate(sr);
        verb.setParameters({ 0.85f, 0.4f, 0.35f, 0.0f, 1.0f, 0.0f });
        verb.reset();
        write = 0; active = false; pending = false; wasStop = false; mix = 0; gain = 1; progress = 0;
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& l) const override {
        return l.getMainInputChannelSet() == l.getMainOutputChannelSet() && l.getMainOutputChannels() <= 2 && l.getMainOutputChannels() > 0;
    }
    void processBlock(juce::AudioBuffer<float>& b, juce::MidiBuffer&) override {
        juce::ScopedNoDenormals noDenormals;
        double bpm = 120, beatsPerBar = 4;
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition()) {
                if (auto t = pos->getBpm()) bpm = *t;
                if (auto s = pos->getTimeSignature()) beatsPerBar = 4.0 * s->numerator / s->denominator;
            }
        bpm = juce::jlimit(50.0, 400.0, bpm);
        const bool stop = get("stop") > 0.5f, tape = get("tape") > 0.5f, rev = get("reverb") > 0.5f;
        const double bars[] = { 0.5, 1, 2, 4 };
        const double total = juce::jmin((double) ring.getNumSamples() - 4, bars[(int) get("length")] * beatsPerBar * 60 / bpm * rate);
        const double curve = 1 + 3 * get("curve"), depth = get("depth"), perBeat = 60 / bpm * rate;
        const int chans = juce::jmin(2, b.getNumChannels()), size = ring.getNumSamples();
        const float smooth = (float) (1 - std::exp(-1.0 / (0.0015 * rate))), fade = (float) (1.0 / (0.01 * rate));
        if (stop && !wasStop) pending = true;
        wasStop = stop;
        if (pending && mix <= 0) { pending = false; active = true; elapsed = 0; phase = 0; read = write; verb.reset(); }
        if (!stop) active = pending = false;
        const bool back = get("back") > 0.5f;
        const float hard = (float) (8.0 * std::pow(0.0625, (double) get("smooth")));

        for (int i = 0; i < b.getNumSamples(); ++i) {
            float dry[2] = {}, wet[2] = {};
            for (int c = 0; c < chans; ++c) { dry[c] = b.getSample(c, i); ring.setSample(c, write, dry[c]); }
            mix = juce::jlimit(0.0f, 1.0f, mix + (active ? fade : -fade));
            if (mix > 0) {
                const double u = juce::jmin(1.0, elapsed / total), shaped = std::pow(u, curve);
                const bool frozen = u >= 1;
                // el periodo pasa de 1/32 (0.125 pulsos) a 1/4 (1 pulso)
                phase += 1.0 / (0.125 * std::pow(8.0, shaped) * perBeat);
                const float open = juce::jlimit(0.0f, 1.0f, 0.5f + hard * (float) std::cos(juce::MathConstants<double>::twoPi * phase));
                const float target = frozen ? 0.0f : 1.0f - (float) depth * (1.0f - open);
                gain += smooth * (target - gain);
                if (tape) {
                    const int a = (int) read;
                    const float f = (float) (read - a);
                    for (int c = 0; c < chans; ++c)
                        wet[c] = ring.getSample(c, a) * (1 - f) + ring.getSample(c, (a + 1) % size) * f;
                    read += 1.0 - shaped * shaped;
                    if (read >= size) read -= size;
                } else
                    for (int c = 0; c < chans; ++c) wet[c] = dry[c];
                for (int c = 0; c < chans; ++c) wet[c] *= gain;
                if (rev) {
                    float l = wet[0] * 0.6f, r = wet[chans - 1] * 0.6f;
                    verb.processStereo(&l, &r, 1);
                    const float amount = (float) u;
                    wet[0] += l * amount;
                    if (chans > 1) wet[1] += r * amount;
                }
                elapsed += 1;
                // con Auto Return regresa al terminar (con reverb, deja sonar la cola un pulso)
                if (active && back && elapsed >= total + (rev ? perBeat : 0.0)) { active = false; triggerAsyncUpdate(); }
                progress = (float) u;
            } else { gain = 1; progress = 0; }
            for (int c = 0; c < chans; ++c) b.setSample(c, i, dry[c] * (1 - mix) + wet[c] * mix);
            write = (write + 1) % size;
        }
    }
    const juce::String getName() const override { return "Slowdown"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 4; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    void getStateInformation(juce::MemoryBlock& m) override {
        if (auto x = params.copyState().createXml()) copyXmlToBinary(*x, m);
    }
    void setStateInformation(const void* d, int n) override {
        if (auto x = getXmlFromBinary(d, n)) params.replaceState(juce::ValueTree::fromXml(*x));
        params.getParameter("stop")->setValueNotifyingHost(0);   // nunca abrir el proyecto detenido
    }
    juce::AudioProcessorValueTreeState params;
    std::atomic<float> progress { 0 };
private:
    void handleAsyncUpdate() override { params.getParameter("stop")->setValueNotifyingHost(0); }
    bool pending = false, wasStop = false;
    juce::AudioBuffer<float> ring;
    juce::Reverb verb;
    double rate = 44100, elapsed = 0, phase = 0, read = 0;
    int write = 0;
    bool active = false;
    float mix = 0, gain = 1;
};

static const Colour accent(225, 70, 85);

struct Look : juce::LookAndFeel_V4 {
    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider&) override {
        const float cx = x + w * 0.5f, cy = y + h * 0.5f, r = 22, a = a0 + pos * (a1 - a0);
        juce::Path back, front;
        back.addCentredArc(cx, cy, r, r, 0, a0, a1, true); front.addCentredArc(cx, cy, r, r, 0, a0, a, true);
        g.setColour(Colour(38, 32, 38)); g.strokePath(back, juce::PathStrokeType(3));
        g.setColour(accent); g.strokePath(front, juce::PathStrokeType(3));
        g.setColour(Colour(240, 235, 240)); g.fillEllipse(cx + r * std::sin(a) - 4, cy - r * std::cos(a) - 4, 8, 8);
    }
    void drawToggleButton(juce::Graphics& g, juce::ToggleButton& t, bool over, bool) override {
        const bool on = t.getToggleState();
        g.setColour(on ? accent : Colour(130, 124, 134));
        if (on) g.fillEllipse(4, 8, 9, 9); else g.drawEllipse(4, 8, 9, 9, 1);
        g.setColour(on || over ? Colour(235, 232, 238) : Colour(150, 144, 154));
        g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        g.drawText(t.getButtonText(), 20, 0, t.getWidth() - 20, t.getHeight(), juce::Justification::centredLeft);
    }
};

struct StopButton : juce::Button {
    StopButton() : juce::Button("STOP") { setClickingTogglesState(true); }
    bool hitTest(int x, int y) override { return std::hypot(x - getWidth() / 2.0, y - getHeight() / 2.0) <= getWidth() / 2.0; }
    void paintButton(juce::Graphics& g, bool over, bool) override {
        auto r = getLocalBounds().toFloat().reduced(1);
        g.setColour(getToggleState() ? Colour(84, 16, 28) : over ? Colour(24, 17, 23) : Colour(14, 11, 14));
        g.fillEllipse(r);
        g.setColour(getToggleState() ? accent : Colour(120, 28, 40)); g.drawEllipse(r, getToggleState() ? 2.0f : 1.0f);
        g.setColour(Colour(232, 228, 235)); g.setFont(juce::Font(juce::FontOptions(48.0f)));
        g.drawText("STOP", getLocalBounds(), juce::Justification::centred);
    }
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer {
    using APVTS = juce::AudioProcessorValueTreeState;
public:
    explicit Editor(Processor& pr) : AudioProcessorEditor(pr), p(pr) {
        setLookAndFeel(&look);
        juce::Slider* knobs[] = { &length, &curve, &depth, &smoothKnob };
        const char* ids[] = { "length", "curve", "depth", "smooth" };
        for (int i = 0; i < 4; ++i) {
            auto& s = *knobs[i];
            s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            s.setPopupDisplayEnabled(true, false, this);
            addAndMakeVisible(s); s.setBounds(60 + i * 100, 348, 60, 60);
            att[i] = std::make_unique<APVTS::SliderAttachment>(p.params, ids[i], s);
        }
        addAndMakeVisible(stop); stop.setBounds(148, 108, 184, 184);
        addAndMakeVisible(tape); tape.setBounds(78, 438, 108, 26);
        addAndMakeVisible(reverb); reverb.setBounds(208, 438, 90, 26);
        addAndMakeVisible(back); back.setBounds(320, 438, 90, 26);
        a4 = std::make_unique<APVTS::ButtonAttachment>(p.params, "back", back);
        a1 = std::make_unique<APVTS::ButtonAttachment>(p.params, "stop", stop);
        a2 = std::make_unique<APVTS::ButtonAttachment>(p.params, "tape", tape);
        a3 = std::make_unique<APVTS::ButtonAttachment>(p.params, "reverb", reverb);
        setSize(480, 480);
        startTimerHz(30);
    }
    ~Editor() override { setLookAndFeel(nullptr); }
    void paint(juce::Graphics& g) override {
        g.fillAll(Colour(6, 5, 7));
        const float cx = 240, cy = 200, R = 128;
        juce::ColourGradient glow(accent.withAlpha(0.0f), cx, cy, accent.withAlpha(0.0f), cx + R + 42, cy, true);
        glow.addColour((R - 28) / (R + 42), accent.withAlpha(0.0f));
        glow.addColour(R / (R + 42), accent.withAlpha(0.27f));
        g.setGradientFill(glow); g.fillRect(0, 30, 480, 340);
        const float prog = p.progress, curveNow = p.get("curve");
        // las marcas se separan cada vez mas; con Curve cambia como se separan
        for (float u = 0; u < 0.99f;) {
            const float a = u * juce::MathConstants<float>::twoPi, s = std::sin(a), c = -std::cos(a);
            const bool passed = prog > 0 && u <= prog;
            g.setColour(passed ? Colour(255, 225, 228) : Colour(255, 70, 85).interpolatedWith(Colour(145, 30, 40), u));
            g.drawLine(cx + (R - 9) * s, cy + (R - 9) * c, cx + (R + 7) * s, cy + (R + 7) * c, 3);
            u += 0.008f + 0.07f * std::pow(u, 0.6f + 1.4f * curveNow);
        }
        g.setColour(Colour(170, 165, 175)); g.setFont(juce::Font(juce::FontOptions(14.0f, juce::Font::bold)));
        g.drawText("S L O W D O W N", 0, 20, 480, 24, juce::Justification::centred);
        g.setColour(Colour(130, 124, 134)); g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        const char* names[] = { "LENGTH", "CURVE", "DEPTH", "SMOOTH" };
        for (int i = 0; i < 4; ++i) g.drawText(names[i], 50 + i * 100, 408, 80, 16, juce::Justification::centred);
    }
private:
    void timerCallback() override { repaint(); }
    Processor& p;
    Look look;
    juce::Slider length, curve, depth, smoothKnob;
    StopButton stop;
    juce::ToggleButton tape { "TAPE STOP" }, reverb { "REVERB" }, back { "RETURN" };
    std::unique_ptr<APVTS::SliderAttachment> att[4];
    std::unique_ptr<APVTS::ButtonAttachment> a1, a2, a3, a4;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
