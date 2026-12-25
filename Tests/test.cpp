#include "../Source/Plugin.cpp"
int main() {
    juce::ScopedJuceInitialiser_GUI gui;
    Processor p; int bad = 0;
    auto check = [&](bool ok, const char* n) { printf("%s: %s\n", n, ok ? "OK" : "FALLO"); bad += !ok; };
    auto set = [&](const char* id, float v) { p.params.getParameter(id)->setValueNotifyingHost(v); };
    p.prepareToPlay(44100, 512);
    juce::MidiBuffer m; juce::AudioBuffer<float> b(2, 512);
    auto run = [&](int blocks) { float peak = 0; for (int k = 0; k < blocks; ++k) {
        for (int c = 0; c < 2; ++c) for (int i = 0; i < 512; ++i) b.setSample(c, i, 0.5f);
        p.processBlock(b, m); peak = b.getMagnitude(0, 512); } return peak; };
    check(std::abs(run(10) - 0.5f) < 1e-6f, "Apagado no toca el audio");
    for (float tape : { 0.0f, 1.0f }) for (float rev : { 0.0f, 1.0f }) {
        set("tape", tape); set("reverb", rev); set("stop", 1);
        const float during = run(20); run(180);
        check(during <= 2.0f && std::isfinite(during), "Frenando");
        if (rev < 0.5f) check(run(5) < 0.001f, "Termina en silencio");
        set("stop", 0); check(std::abs(run(10) - 0.5f) < 1e-4f, "Vuelve a la normalidad");
    }
    set("tape", 0); set("reverb", 0); set("back", 1); run(10); set("stop", 1);
    check(run(100) >= 0.0f, "Frenando con Return");
    check(std::abs(run(100) - 0.5f) < 1e-4f, "Regresa solo");
    check(std::abs(run(100) - 0.5f) < 1e-4f, "No se vuelve a disparar");
    set("back", 0); set("stop", 0); run(5);
    std::unique_ptr<juce::AudioProcessorEditor> e(p.createEditor());
    juce::File f("/home/claude/slowdown_real.png"); f.deleteFile();
    juce::FileOutputStream out(f);
    juce::PNGImageFormat().writeImageToStream(e->createComponentSnapshot(e->getLocalBounds()), out);
    return bad;
}
