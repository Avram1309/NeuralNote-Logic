#include "PluginProcessor.h"
#include "PluginEditor.h"

#include "NNFileUtils.h"
#include "NnGlobalSettings.h"
#include "NnLogger.h"
#include "NnLook.h"

NeuralNoteEditor::NeuralNoteEditor(NeuralNoteAudioProcessor& p)
    : AudioProcessorEditor(&p)
#if JucePlugin_Enable_ARA
    , AudioProcessorEditorARAExtension(&p)
#endif
    , mProcessor(p)
{
    NnLogger::write(NnLogger::Level::Debug, "NeuralNoteEditor: opened");

    mMainView = std::make_unique<NeuralNoteMainView>(p);

    addAndMakeVisible(*mMainView);

    mConstrainer.configure(this);
    mConstrainer.onResizeEnd = [this] { _persistScale(); };
    setConstrainer(&mConstrainer);
    setResizable(true, true);

    // Once per editor, so a window opened after the file changed honours what it now holds.
    NnGlobalSettings::reload();

    mPersistedScale = NnGlobalSettings::getEditorScale();
    _setScale(mPersistedScale);

    if (auto* bridge = mProcessor.getLogicBridgeReceiver()) {
        bridge->notifyEditorActivated();
    }

#if JucePlugin_Enable_ARA
    if (isARAEditorView()) {
        if (auto* editor_view = getARAEditorView()) {
            editor_view->addListener(this);
            if (mProcessor.getState() == EmptyAudioAndMidiRegions) {
                std::vector<juce::ARAPlaybackRegion*> regions;
                for (auto* region: editor_view->getViewSelection().getPlaybackRegions()) {
                    regions.push_back(static_cast<juce::ARAPlaybackRegion*>(region));
                }
                _triggerAraAutoSync(regions);
            }
        }
    }
#endif
}

NeuralNoteEditor::~NeuralNoteEditor()
{
#if JucePlugin_Enable_ARA
    if (isARAEditorView()) {
        if (auto* editor_view = getARAEditorView()) {
            editor_view->removeListener(this);
        }
    }
#endif

    if (auto* bridge = mProcessor.getLogicBridgeReceiver()) {
        bridge->notifyEditorClosed();
    }

    // The standalone's native-frame drags never reach mConstrainer.onResizeEnd, so closing the
    // window is where the size they ended at gets stored. First, before the teardown below.
    _persistScale();

    // mConstrainer dies with this class, before ~Component destroys the peer and the corner
    // resizer -- both of which hold a raw pointer to it and can still be resized during teardown.
    setResizable(false, false);
    setConstrainer(nullptr);

    NnLogger::write(NnLogger::Level::Debug, "NeuralNoteEditor: closed");
}

void NeuralNoteEditor::paint(juce::Graphics& g)
{
    g.fillAll(nn::colours::bgRoot);
}

void NeuralNoteEditor::resized()
{
    // A zero extent would make the transform singular, and there is nothing to lay out at it.
    if (getLocalBounds().isEmpty()) {
        return;
    }

    // From whichever dimension is tighter: the constrainer's aspect correction rounds to whole
    // pixels, so the two need not agree, and the looser one would scale the view past the window.
    const double scale = juce::jmin((double) getWidth() / (double) nn::metrics::editorWidth,
                                    (double) getHeight() / (double) nn::metrics::editorHeight);

    mMainView->setTransform(juce::AffineTransform::scale((float) scale));
    mMainView->setBounds(0, 0, nn::metrics::editorWidth, nn::metrics::editorHeight);

    mScale = scale;

    // Programmatic resizes -- opening and the scale menu -- bypass the constrainer, so it runs
    // here. It is idempotent, so the one re-entry it can cause stops there, and mScale ends up
    // holding the size that was actually applied.
    mConstrainer.checkComponentBounds(this);
}

void NeuralNoteEditor::parentHierarchyChanged()
{
    // The display is only known once the editor is attached, which it is not while the constructor
    // runs. Detachment comes through here too, and clamping a window on its way out only risks
    // resizing it during teardown.
    if (!isOnDesktop() && getParentComponent() == nullptr) {
        return;
    }

    mConstrainer.checkComponentBounds(this);
}

void NeuralNoteEditor::applyScale(double inScale)
{
    // mScale is what was applied, not what was asked for: a preset the display cannot hold
    // arrives clamped, and the clamped one is what gets stored.
    _setScale(inScale);
    _persistScale();
}

void NeuralNoteEditor::_setScale(double inScale)
{
    const double scale = mConstrainer.clampScale(inScale);

    setSize(juce::roundToIntAccurate((double) nn::metrics::editorWidth * scale),
            juce::roundToIntAccurate((double) nn::metrics::editorHeight * scale));
}

void NeuralNoteEditor::_persistScale()
{
    if (std::abs(mScale - mPersistedScale) < 0.0005) {
        return;
    }

    mPersistedScale = mScale;
    NnGlobalSettings::setEditorScale(mScale);
}

#if JucePlugin_Enable_ARA
void NeuralNoteEditor::onNewSelection(const juce::ARAViewSelection& inViewSelection)
{
    if (mProcessor.getState() != EmptyAudioAndMidiRegions) {
        return;
    }

    const auto selected = inViewSelection.getPlaybackRegions();
    if (!selected.empty()) {
        std::vector<juce::ARAPlaybackRegion*> regions;
        regions.reserve(selected.size());
        for (auto* region: selected) {
            regions.push_back(static_cast<juce::ARAPlaybackRegion*>(region));
        }
        _triggerAraAutoSync(regions);
    }
}

void NeuralNoteEditor::_triggerAraAutoSync(const std::vector<juce::ARAPlaybackRegion*>& inRegions)
{
    juce::Component::SafePointer<NeuralNoteEditor> safe_this(this);
    juce::MessageManager::callAsync([safe_this, inRegions] {
        if (safe_this == nullptr || safe_this->mProcessor.getState() != EmptyAudioAndMidiRegions) {
            return;
        }

        if (safe_this->mProcessor.syncFromARA(inRegions)) {
            if (auto* main_view = safe_this->getMainView()) {
                main_view->repaintPianoRoll();
            }
            if (NnGlobalSettings::getAutoTranscribeOnImport() && NNFileUtils::isAnyModelInstalled()) {
                safe_this->mProcessor.getTranscriptionManager()->startTranscription();
            }
        }
    });
}
#endif
