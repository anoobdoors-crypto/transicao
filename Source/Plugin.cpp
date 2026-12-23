#include <juce_audio_utils/juce_audio_utils.h>
using namespace juce;

static constexpr int kSlots = 4, kNotes = 11, kVoices = 128;

struct Bank { AudioBuffer<float> notes[kNotes]; double sr = 44100; };
struct Voice { int note = -1, slot = 0; double pos = 0, ratio = 1; bool held = false; ADSR env; };

static File slotFile (int s)
{
    return File::getSpecialLocation (File::userDocumentsDirectory)
        .getChildFile ("Transicao").getChildFile ("slot" + String (s + 1) + ".wav");
}

class Proc : public AudioProcessor, private Timer
{
public:
    AudioProcessorValueTreeState apvts;
    std::atomic<int> cur { 0 }, nxt { 1 };
    std::atomic<int64> countdown { -1 };
    std::atomic<bool> fadeNow { false };
    std::atomic<float> fadeSecs { 4.0f };
    double rate = 44100;
    String status = "Pronto";

    Proc() : AudioProcessor (BusesProperties().withInput ("Captura", AudioChannelSet::stereo(), true)
                                              .withOutput ("Saida", AudioChannelSet::stereo(), true)),
             apvts (*this, nullptr, "P", layout())
    {
        for (int s = 0; s < kSlots; ++s) load (s);
    }
    ~Proc() override { stopTimer(); }

    static AudioProcessorValueTreeState::ParameterLayout layout()
    {
        AudioProcessorValueTreeState::ParameterLayout l;
        auto add = [&l] (const char* id, const char* name, float lo, float hi, float def, float skew)
        { l.add (std::make_unique<AudioParameterFloat> (ParameterID { id, 1 }, name, NormalisableRange<float> (lo, hi, 0.0f, skew), def)); };
        add ("atk", "Attack", 0.001f, 5, 0.005f, 0.4f);
        add ("dec", "Decay", 0.01f, 5, 0.5f, 0.4f);
        add ("sus", "Sustain", 0, 1, 0.8f, 1);
        add ("rel", "Release", 0.01f, 8, 0.4f, 0.4f);
        add ("cut", "Filtro", 80, 20000, 20000, 0.3f);
        add ("verb", "Reverb", 0, 1, 0.1f, 1);
        add ("vol", "Volume", 0, 1, 0.8f, 1);
        l.add (std::make_unique<AudioParameterBool> (ParameterID { "rev", 1 }, "Reverse", false));
        return l;
    }
    float val (const char* id) const { return apvts.getRawParameterValue (id)->load(); }

    void prepareToPlay (double sr, int block) override
    {
        rate = sr;
        const SpinLock::ScopedLockType sl (lock);
        recording = false;
        rec.setSize (2, (int) (sr * 3.0));
        temp.setSize (2, block);
        verb.setSampleRate (sr);
        for (auto& f : filt) f.reset();
        for (auto& v : voices) { v.note = -1; v.env.setSampleRate (sr); }
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& b) const override
    {
        auto in = b.getMainInputChannelSet();
        return b.getMainOutputChannelSet() == AudioChannelSet::stereo()
            && (in.isDisabled() || in == AudioChannelSet::stereo());
    }

    void processBlock (AudioBuffer<float>& buf, MidiBuffer& midi) override
    {
        ScopedNoDenormals nd;
        const int n = buf.getNumSamples();
        const SpinLock::ScopedTryLockType sl (lock);
        if (! sl.isLocked()) { buf.clear(); return; }

        if (recording && getTotalNumInputChannels() > 0)
        {
            const int p = recPos, count = jmin (n, rec.getNumSamples() - p);
            for (int c = 0; c < 2; ++c)
                rec.copyFrom (c, p, buf, jmin (c, getTotalNumInputChannels() - 1), 0, count);
            recPos = p + count;
            if (p + count >= rec.getNumSamples()) recording = false;
        }
        buf.clear();

        ADSR::Parameters env { val ("atk"), val ("dec"), val ("sus"), val ("rel") };
        for (const auto meta : midi)
        {
            auto m = meta.getMessage();
            if (m.isNoteOn()) for (int s = 0; s < kSlots; ++s) noteOn (s, m.getNoteNumber(), env);
            else if (m.isNoteOff())
                for (auto& v : voices) { if (v.note == m.getNoteNumber()) { v.held = false; if (! pedal) v.env.noteOff(); } }
            else if (m.isSustainPedalOn()) pedal = true;
            else if (m.isSustainPedalOff()) { pedal = false; for (auto& v : voices) if (! v.held) v.env.noteOff(); }
            else if (m.isAllNotesOff() || m.isAllSoundOff()) for (auto& v : voices) v.note = -1;
        }

        temp.setSize (2, n, false, false, true);
        temp.clear();
        const bool reverse = val ("rev") > 0.5f;
        const int a = cur, b = nxt;
        int64 cd = countdown;
        int64 before = cd;

        for (int i = 0; i < n; ++i)
        {
            if (cd == 0) { fadeNow = true; cd = -1; } else if (cd > 0) --cd;
            if (fadeNow && a != b) mix = jmin (1.0f, mix.load() + 1.0f / jmax (1.0f, fadeSecs.load() * (float) rate));
            const float angle = mix * MathConstants<float>::halfPi;

            for (auto& v : voices)
            {
                if (v.note < 0) continue;
                auto& bank = banks[v.slot];
                if (bank == nullptr) { v.note = -1; continue; }
                const auto& s = bank->notes[rootIndex (v.note)];
                const int len = s.getNumSamples(), p = (int) v.pos;
                if (p >= len - 1 || ! v.env.isActive()) { v.note = -1; continue; }
                const float frac = (float) (v.pos - p), e = v.env.getNextSample();
                const float g = v.slot == a ? std::cos (angle) : v.slot == b ? std::sin (angle) : 0.0f;
                const float fadeEnd = jmin (1.0f, (float) (len - 1 - p) / 512.0f);
                for (int c = 0; c < 2; ++c)
                {
                    const float* d = s.getReadPointer (c);
                    const int i0 = reverse ? len - 1 - p : p, i1 = reverse ? i0 - 1 : i0 + 1;
                    temp.addSample (c, i, (d[i0] + frac * (d[i1] - d[i0])) * e * g * fadeEnd);
                }
                v.pos += v.ratio;
            }
            if (mix >= 1.0f) { cur = b; mix = 0; fadeNow = false; break; }
        }
        // se a transicao acabou no meio do bloco, o resto do bloco (poucos ms) fica em silencio
        countdown.compare_exchange_strong (before, cd); // nao apaga um comando novo da tela

        const float cut = jmin (val ("cut"), (float) rate * 0.45f);
        for (int c = 0; c < 2; ++c)
        {
            filt[c].setCoefficients (IIRCoefficients::makeLowPass (rate, cut));
            filt[c].processSamples (temp.getWritePointer (c), n);
        }
        Reverb::Parameters rp;
        rp.wetLevel = val ("verb") * 0.5f; rp.dryLevel = 0.5f; rp.roomSize = 0.7f;
        verb.setParameters (rp);
        verb.processStereo (temp.getWritePointer (0), temp.getWritePointer (1), n);
        for (int c = 0; c < jmin (2, buf.getNumChannels()); ++c)
            buf.addFrom (c, 0, temp, c, 0, n, val ("vol"));
    }

    void schedule (double secs) { mix = 0; fadeNow = false; countdown = (int64) (secs * rate); }
    void cancel() { countdown = -1; }

    void capture (int slot, String midiId, int ch, String patch)
    {
        if (isTimerRunning()) return;
        out = MidiOutput::openDevice (midiId);
        if (out == nullptr) { status = "Nao abriu o MIDI (desligue a saida do GO:KEYS no FL)"; return; }
        auto t = StringArray::fromTokens (patch, ",", "");
        if (t.size() == 3)
        {
            out->sendMessageNow (MidiMessage::controllerEvent (ch, 0, t[0].getIntValue()));
            out->sendMessageNow (MidiMessage::controllerEvent (ch, 32, t[1].getIntValue()));
            out->sendMessageNow (MidiMessage::programChange (ch, jlimit (0, 127, t[2].getIntValue() - 1)));
        }
        capSlot = slot; capCh = ch; step = 0; waiting = 0;
        building = std::make_shared<Bank>();
        building->sr = rate;
        startTimer (100);
    }

    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "Transicao"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 8; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const String getProgramName (int) override { return {}; }
    void changeProgramName (int, const String&) override {}
    void getStateInformation (MemoryBlock& d) override
    {
        if (auto x = apvts.copyState().createXml()) copyXmlToBinary (*x, d);
    }
    void setStateInformation (const void* d, int size) override
    {
        if (auto x = getXmlFromBinary (d, size)) apvts.replaceState (ValueTree::fromXml (*x));
    }

private:
    static int rootIndex (int note) { return jlimit (0, kNotes - 1, roundToInt ((note - 36) / 6.0)); }

    void noteOn (int slot, int note, ADSR::Parameters p)
    {
        if (banks[slot] == nullptr) return;
        Voice* v = &voices[0];
        for (auto& x : voices) { if (x.note < 0) { v = &x; break; } }
        v->note = note; v->slot = slot; v->pos = 0; v->held = true;
        v->ratio = std::pow (2.0, (note - (36 + 6 * rootIndex (note))) / 12.0) * banks[slot]->sr / rate;
        v->env.reset(); v->env.setParameters (p); v->env.noteOn();
    }

    void timerCallback() override
    {
        const int note = 36 + 6 * step;
        if (waiting == 0)
        {
            { const SpinLock::ScopedLockType sl (lock); recPos = 0; recording = true; }
            out->sendMessageNow (MidiMessage::noteOn (capCh, note, (uint8) 100));
            status = "Gravando nota " + String (step + 1) + "/" + String (kNotes);
            waiting = 1; ticks = 0;
        }
        else if (waiting == 1)
        {
            if (recording && ++ticks < 60) return;
            out->sendMessageNow (MidiMessage::noteOff (capCh, note));
            if (recording) { recording = false; finish ("Sem audio chegando: verifique a entrada"); return; }
            building->notes[step].makeCopyOf (rec);
            waiting = 2; ticks = 0;
        }
        else if (++ticks >= 12)
        {
            waiting = 0;
            if (++step == kNotes) { save(); load (capSlot); finish ("Timbre salvo no slot " + String (capSlot + 1)); }
        }
    }
    void finish (String s) { stopTimer(); out.reset(); status = s; }

    void save()
    {
        const int len = building->notes[0].getNumSamples();
        AudioBuffer<float> all (2, len * kNotes);
        for (int k = 0; k < kNotes; ++k)
            for (int c = 0; c < 2; ++c) all.copyFrom (c, k * len, building->notes[k], c, 0, len);
        auto f = slotFile (capSlot);
        f.getParentDirectory().createDirectory();
        f.deleteFile();
        auto stream = f.createOutputStream();
        if (stream == nullptr) return;
        std::unique_ptr<AudioFormatWriter> w (WavAudioFormat().createWriterFor (stream.get(), building->sr, 2, 24, {}, 0));
        if (w != nullptr) { stream.release(); w->writeFromAudioSampleBuffer (all, 0, all.getNumSamples()); }
    }

    void load (int slot)
    {
        auto f = slotFile (slot);
        if (! f.existsAsFile()) return;
        std::unique_ptr<AudioFormatReader> r (WavAudioFormat().createReaderFor (f.createInputStream().release(), true));
        if (r == nullptr) return;
        const int len = (int) r->lengthInSamples / kNotes;
        auto bank = std::make_shared<Bank>();
        bank->sr = r->sampleRate;
        for (int k = 0; k < kNotes; ++k)
        {
            AudioBuffer<float> raw (2, len);
            r->read (&raw, 0, len, (int64) k * len, true, true);
            int start = 0; // corta o silencio (latencia) do comeco
            while (start < len - 2 && std::abs (raw.getSample (0, start)) < 0.003f && std::abs (raw.getSample (1, start)) < 0.003f) ++start;
            bank->notes[k].setSize (2, len - start);
            for (int c = 0; c < 2; ++c) bank->notes[k].copyFrom (c, 0, raw, c, start, len - start);
        }
        std::shared_ptr<Bank> old;
        { const SpinLock::ScopedLockType sl (lock); old = banks[slot]; banks[slot] = bank; }
    }

    SpinLock lock;
    std::shared_ptr<Bank> banks[kSlots], building;
    Voice voices[kVoices];
    AudioBuffer<float> rec, temp;
    std::atomic<bool> recording { false };
    std::atomic<int> recPos { 0 };
    std::unique_ptr<MidiOutput> out;
    Reverb verb;
    IIRFilter filt[2];
    std::atomic<float> mix { 0 };
    bool pedal = false;
    int capSlot = 0, capCh = 1, step = 0, waiting = 0, ticks = 0;
};

class Editor : public AudioProcessorEditor, private Timer
{
public:
    Editor (Proc& pr) : AudioProcessorEditor (pr), p (pr)
    {
        lf.setColour (Slider::rotarySliderFillColourId, Colour (0xff00e5c0));
        lf.setColour (Slider::thumbColourId, Colours::white);
        lf.setColour (TextButton::buttonColourId, Colour (0xff2a2f45));
        setLookAndFeel (&lf);
        for (int s = 1; s <= kSlots; ++s) { target.addItem ("Destino: slot " + String (s), s); capSlot.addItem ("Gravar no slot " + String (s), s); }
        for (int c = 1; c <= 16; ++c) channel.addItem ("Canal " + String (c), c);
        devices = MidiOutput::getAvailableDevices();
        for (int i = 0; i < devices.size(); ++i) device.addItem (devices[i].name, i + 1);
        target.setSelectedId (p.nxt + 1); capSlot.setSelectedId (1); channel.setSelectedId (4); device.setSelectedId (1);
        time.setText ("1:34"); fade.setText ("4");
        patch.setTextToShowWhenEmpty ("MSB,LSB,PC (vazio = som atual)", Colours::grey);
        for (Component* c : std::initializer_list<Component*> { &target, &capSlot, &channel, &device, &time, &fade, &patch, &start, &now, &stop, &record, &reverse })
        { addAndMakeVisible (c); c->setMouseClickGrabsKeyboardFocus (false); }
        time.setMouseClickGrabsKeyboardFocus (true); fade.setMouseClickGrabsKeyboardFocus (true); patch.setMouseClickGrabsKeyboardFocus (true);
        start.onClick = [this] { if (prepare()) p.schedule (seconds()); };
        now.onClick = [this] { go(); };
        stop.onClick = [this] { p.cancel(); };
        record.onClick = [this]
        {
            const int i = device.getSelectedId() - 1;
            if (i >= 0) p.capture (capSlot.getSelectedId() - 1, devices[i].identifier, channel.getSelectedId(), patch.getText());
        };
        const char* ids[] = { "atk", "dec", "sus", "rel", "cut", "verb", "vol" };
        const char* names[] = { "Attack", "Decay", "Sustain", "Release", "Filtro", "Reverb", "Volume" };
        for (int i = 0; i < 7; ++i)
        {
            knobs[i].setSliderStyle (Slider::RotaryHorizontalVerticalDrag);
            knobs[i].setTextBoxStyle (Slider::TextBoxBelow, false, 80, 18);
            knobs[i].setMouseClickGrabsKeyboardFocus (false);
            labels[i].setText (names[i], dontSendNotification);
            labels[i].setJustificationType (Justification::centred);
            addAndMakeVisible (knobs[i]); addAndMakeVisible (labels[i]);
            att[i] = std::make_unique<AudioProcessorValueTreeState::SliderAttachment> (p.apvts, ids[i], knobs[i]);
            knobs[i].setNumDecimalPlacesToDisplay (2);
        }
        revAtt = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment> (p.apvts, "rev", reverse);
        setWantsKeyboardFocus (true);
        setSize (720, 440);
        startTimerHz (15);
    }
    ~Editor() override { setLookAndFeel (nullptr); }

    bool keyPressed (const KeyPress& k) override
    {
        if (k != KeyPress (KeyPress::spaceKey)) return false;
        go(); return true;
    }
    void mouseDown (const MouseEvent&) override { grabKeyboardFocus(); }

    void paint (Graphics& g) override
    {
        g.setGradientFill (ColourGradient (Colour (0xff171a2b), 0, 0, Colour (0xff0b0c12), 0, (float) getHeight(), false));
        g.fillAll();
        g.setColour (Colour (0xff00e5c0));
        g.setFont (FontOptions (44.0f, Font::bold));
        const int64 cd = p.countdown;
        const int s = cd < 0 ? 0 : (int) std::ceil (cd / p.rate);
        g.drawText (cd < 0 ? "SLOT " + String (p.cur + 1) : String (s / 60) + ":" + String (s % 60).paddedLeft ('0', 2),
                    0, 8, getWidth(), 56, Justification::centred);
        g.setColour (Colours::lightgrey);
        g.setFont (FontOptions (14.0f));
        g.drawText ("ESPACO = transicao agora   |   " + p.status, 0, 64, getWidth(), 20, Justification::centred);
    }
    void resized() override
    {
        target.setBounds (20, 100, 180, 30); time.setBounds (210, 100, 90, 30); fade.setBounds (310, 100, 60, 30);
        start.setBounds (380, 100, 110, 30); now.setBounds (500, 100, 90, 30); stop.setBounds (600, 100, 100, 30);
        for (int i = 0; i < 7; ++i) { labels[i].setBounds (20 + i * 97, 160, 97, 20); knobs[i].setBounds (20 + i * 97, 180, 97, 100); }
        reverse.setBounds (20, 295, 120, 30);
        device.setBounds (20, 350, 260, 30); channel.setBounds (290, 350, 100, 30); patch.setBounds (400, 350, 300, 30);
        capSlot.setBounds (20, 390, 180, 30); record.setBounds (210, 390, 180, 30);
    }

private:
    double seconds() const
    {
        auto t = time.getText();
        return t.containsChar (':') ? t.upToFirstOccurrenceOf (":", false, false).getIntValue() * 60 + t.fromFirstOccurrenceOf (":", false, false).getDoubleValue()
                                    : t.getDoubleValue();
    }
    bool prepare()
    {
        const int t = target.getSelectedId() - 1;
        if (t == p.cur) { p.status = "Escolha um destino diferente do slot atual"; return false; }
        p.nxt = t; p.fadeSecs = (float) jmax (0.01, fade.getText().getDoubleValue());
        return true;
    }
    void go() { if (prepare()) { p.cancel(); p.fadeNow = true; } }
    void timerCallback() override { repaint(); }

    Proc& p;
    LookAndFeel_V4 lf;
    ComboBox target, capSlot, channel, device;
    TextEditor time, fade, patch;
    TextButton start { "Programar" }, now { "Agora" }, stop { "Cancelar" }, record { "Gravar timbre" };
    ToggleButton reverse { "Reverse" };
    Slider knobs[7];
    Label labels[7];
    Array<MidiDeviceInfo> devices;
    std::unique_ptr<AudioProcessorValueTreeState::SliderAttachment> att[7];
    std::unique_ptr<AudioProcessorValueTreeState::ButtonAttachment> revAtt;
};

AudioProcessorEditor* Proc::createEditor() { return new Editor (*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
