#include "PluginProcessor.h"
#include "PluginEditor.h"

#include "ComputeDevices.h"

NeuralNoteAudioProcessor::NeuralNoteAudioProcessor()
    : mAPVTS(*this, nullptr, NnId::ParametersId, ParameterHelpers::createParameterLayout())
{
    for (size_t i = 0; i < mParams.size(); i++) {
        auto pid = static_cast<ParameterHelpers::ParamIdEnum>(i);
        mParams[i] = mAPVTS.getParameter(ParameterHelpers::getIdStr(pid));
    }

    mSourceAudioManager = std::make_unique<SourceAudioManager>(this);
    mPlayer = std::make_unique<Player>(this);
    mTranscriptionManager = std::make_unique<TranscriptionManager>(this);

    // After mPlayer: it pushes every fader it holds into that player's synth.
    mInstrumentMixer = std::make_unique<InstrumentMixer>(this);
    mLogicBridgeReceiver = std::make_unique<LogicBridgeReceiver>(*this);

    NnLogger::write(NnLogger::Level::Info, "NeuralNoteAudioProcessor: instance created");
}

NeuralNoteAudioProcessor::~NeuralNoteAudioProcessor()
{
    mLogicBridgeReceiver.reset();

    // A host deletes every instance before it unloads the binary.
    ComputeDevices::waitForBackgroundWork();

    NnLogger::write(NnLogger::Level::Info, "NeuralNoteAudioProcessor: instance destroyed");
}

void NeuralNoteAudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    NnLogger::write(NnLogger::Level::Debug,
                    "NeuralNoteAudioProcessor: prepareToPlay: " + String(sampleRate) + " Hz, block size "
                        + String(samplesPerBlock));

    mSourceAudioManager->prepareToPlay(sampleRate, samplesPerBlock);
    mPlayer->prepareToPlay(sampleRate, samplesPerBlock);

#if JucePlugin_Enable_ARA
    prepareToPlayForARA(sampleRate, samplesPerBlock, getMainBusNumOutputChannels(), getProcessingPrecision());
#endif
}

void NeuralNoteAudioProcessor::releaseResources()
{
#if JucePlugin_Enable_ARA
    releaseResourcesForARA();
#endif
}

void NeuralNoteAudioProcessor::_updateHostTransportInfo()
{
    auto* playhead = getPlayHead();
    if (playhead == nullptr) {
        return;
    }

    const auto position = playhead->getPosition();
    if (!position.hasValue()) {
        return;
    }

    if (const auto bpm = position->getBpm(); bpm.hasValue() && *bpm >= 20.0 && *bpm <= 999.0) {
        mLatestHostBpm.store(*bpm, std::memory_order_relaxed);
    }

    if (const auto sig = position->getTimeSignature();
        sig.hasValue() && sig->numerator > 0 && sig->denominator > 0) {
        mLatestHostTimeSigNumerator.store(sig->numerator, std::memory_order_relaxed);
        mLatestHostTimeSigDenominator.store(sig->denominator, std::memory_order_relaxed);
    }
}

void NeuralNoteAudioProcessor::processBlock(AudioBuffer<float>& buffer, MidiBuffer& midiMessages)
{
    _updateHostTransportInfo();

#if JucePlugin_Enable_ARA
    if (isBoundToARA()) {
        const auto rt = isNonRealtime() ? juce::AudioProcessor::Realtime::no : juce::AudioProcessor::Realtime::yes;
        processBlockForARA(buffer, rt, getPlayHead());
    } else {
        mSourceAudioManager->processBlock(buffer);
    }
#else
    mSourceAudioManager->processBlock(buffer);
#endif

    auto is_mute = mParams[ParameterHelpers::MuteId]->getValue() > 0.5f;

    if (is_mute) {
        buffer.clear();
    }

    mPlayer->processBlock(buffer, midiMessages);
}

AudioProcessorEditor* NeuralNoteAudioProcessor::createEditor()
{
    return new NeuralNoteEditor(*this);
}

void NeuralNoteAudioProcessor::getStateInformation(MemoryBlock& destData)
{
    auto full_state_tree = ValueTree(NnId::FullStateId);

    full_state_tree.setProperty(NnId::NeuralNoteVersionId, ProjectInfo::versionString, nullptr);

    // PARAMETERS
    auto apvts = mAPVTS.copyState();
    jassert(apvts.getType() == NnId::ParametersId);

    full_state_tree.appendChild(apvts, nullptr);

    // NEURAL NOTE STATE
    // Update value tree with current state
    mPlayer->saveStateToValueTree();

    full_state_tree.appendChild(mValueTree, nullptr);

    if (auto transcription_tree = mTranscriptionManager->createStateTree(); transcription_tree.isValid()) {
        full_state_tree.appendChild(transcription_tree, nullptr);
    }

    std::unique_ptr<XmlElement> xml(full_state_tree.createXml());

    if (xml != nullptr) {
        copyXmlToBinary(*xml, destData);
    }
}

void NeuralNoteAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    // Create an XmlElement from the binary data
    std::unique_ptr<XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));

    if (xmlState == nullptr) {
        NnLogger::write(NnLogger::Level::Warning,
                        "NeuralNoteAudioProcessor: state rejected: not XML (" + String(sizeInBytes) + " bytes)");
        return;
    }

    // Convert XmlElement to ValueTree
    ValueTree full_state_tree = ValueTree::fromXml(*xmlState);

    if (!full_state_tree.isValid() || !full_state_tree.hasType(NnId::FullStateId)) {
        NnLogger::write(NnLogger::Level::Warning,
                        "NeuralNoteAudioProcessor: state rejected: unexpected root " + xmlState->getTagName());
        jassertfalse;
        return;
    }

    NnLogger::write(NnLogger::Level::Info,
                    "NeuralNoteAudioProcessor: restoring state: " + String(sizeInBytes) + " bytes, saved by "
                        + full_state_tree.getProperty(NnId::NeuralNoteVersionId).toString());

    ParameterHelpers::updateParametersFromState(full_state_tree.getChildWithName(NnId::ParametersId), mParams);

    _updateValueTree(full_state_tree.getChildWithName(NnId::NeuralNoteStateId));

    // After the value tree, which is what loads the audio the notes belong to.
    mTranscriptionManager->restoreFromStateTree(full_state_tree);
}

void NeuralNoteAudioProcessor::clear()
{
    mPlayer->reset();
    mSourceAudioManager->clear();
    mTranscriptionManager->clear();

    mState.store(EmptyAudioAndMidiRegions);

    // Every clear path has to reset the view too, not just the clear button: a cancelled or failed
    // transcription otherwise leaves the audio region sized and scrolled for audio that is gone.
    if (auto* main_view = getNeuralNoteMainView()) {
        main_view->clear();
    }
}

void NeuralNoteAudioProcessor::clearTranscription()
{
    mPlayer->reset();
    mTranscriptionManager->clear();

    // Falls back to Empty rather than asserting: a run that failed before any audio was acquired
    // has nothing to go back to.
    mState.store(mSourceAudioManager->getNumSamplesDownAcquired() > 0 ? AudioLoaded : EmptyAudioAndMidiRegions);

    // Re-sizes the audio region from the current sample count, which is unchanged here -- so this
    // is the same call as clear()'s and it leaves the waveform where it is.
    if (auto* main_view = getNeuralNoteMainView()) {
        main_view->clear();
    }
}

SourceAudioManager* NeuralNoteAudioProcessor::getSourceAudioManager() const
{
    return mSourceAudioManager.get();
}

Player* NeuralNoteAudioProcessor::getPlayer() const
{
    return mPlayer.get();
}

TranscriptionManager* NeuralNoteAudioProcessor::getTranscriptionManager() const
{
    return mTranscriptionManager.get();
}

InstrumentMixer* NeuralNoteAudioProcessor::getInstrumentMixer() const
{
    return mInstrumentMixer.get();
}

LogicBridgeReceiver* NeuralNoteAudioProcessor::getLogicBridgeReceiver() const
{
    return mLogicBridgeReceiver.get();
}

void NeuralNoteAudioProcessor::syncExportTempoToHost()
{
    const double bpm = mLatestHostBpm.load(std::memory_order_relaxed);
    if (bpm >= 20.0 && bpm <= 999.0) {
        mValueTree.setProperty(NnId::ExportTempoId, bpm, nullptr);
    }
}

#if JucePlugin_Enable_ARA
bool NeuralNoteAudioProcessor::syncFromARA(const std::vector<juce::ARAPlaybackRegion*>& inPreferredRegions)
{
    if (!isBoundToARA()) {
        return false;
    }

    std::vector<juce::ARAPlaybackRegion*> regions = inPreferredRegions;
    if (regions.empty()) {
        if (auto* editor_view = getEditorView()) {
            const auto selected = editor_view->getViewSelection().getPlaybackRegions();
            for (auto* region: selected) {
                regions.push_back(static_cast<juce::ARAPlaybackRegion*>(region));
            }
        }
    }

    if (regions.empty()) {
        if (auto* playback_renderer = getPlaybackRenderer()) {
            const auto attached = playback_renderer->getPlaybackRegions();
            regions.assign(attached.begin(), attached.end());
        }
    }

    if (regions.empty()) {
        if (auto* doc_controller = getDocumentController()) {
            for (auto* sequence: doc_controller->getDocument()->getRegionSequences()) {
                for (auto* region: sequence->getPlaybackRegions()) {
                    regions.push_back(static_cast<juce::ARAPlaybackRegion*>(region));
                }
            }
        }
    }

    juce::AudioBuffer<float> buffer;
    double sample_rate = 0.0;
    juce::String name;
    double bar_offset_sec = 0.0;
    double bpm = 0.0;

    if (!NeuralNoteARADocumentController::extractAudioForRegions(
            regions, buffer, sample_rate, name, bar_offset_sec, bpm)) {
        return false;
    }

    if (getState() == Recording) {
        mSourceAudioManager->stopRecording();
    } else if (getState() == Processing) {
        mTranscriptionManager->discardTranscription();
    }

    return mSourceAudioManager->loadFromBuffer(buffer, sample_rate, name, bar_offset_sec, bpm);
}
#endif

float NeuralNoteAudioProcessor::getParameterValue(ParameterHelpers::ParamIdEnum inParamId) const
{
    return ParameterHelpers::getUnmappedParamValue(mParams[inParamId]);
}

NeuralNoteMainView* NeuralNoteAudioProcessor::getNeuralNoteMainView() const
{
    auto* editor = dynamic_cast<NeuralNoteEditor*>(getActiveEditor());

    if (editor != nullptr) {
        return editor->getMainView();
    }

    return nullptr;
}

AudioProcessorValueTreeState& NeuralNoteAudioProcessor::getAPVTS()
{
    return mAPVTS;
}

ValueTree& NeuralNoteAudioProcessor::getValueTree()
{
    return mValueTree;
}

void NeuralNoteAudioProcessor::addListenerToStateValueTree(ValueTree::Listener* inListener)
{
    mValueTree.addListener(inListener);
}

void NeuralNoteAudioProcessor::removeListenerFromStateValueTree(ValueTree::Listener* inListener)
{
    mValueTree.removeListener(inListener);
}

ValueTree NeuralNoteAudioProcessor::_createDefaultValueTree()
{
    ValueTree default_value_tree(NnId::NeuralNoteStateId);

    for (const auto& [id, default_value]: NnId::OrderedStatePropertiesWithDefault) {
        default_value_tree.setProperty(id, default_value, nullptr);
    }

    return default_value_tree;
}

void NeuralNoteAudioProcessor::_updateValueTree(const ValueTree& inNewState)
{
    jassert(inNewState.getType() == NnId::NeuralNoteStateId);
    jassert(mValueTree.getNumProperties() == static_cast<int>(NnId::OrderedStatePropertiesWithDefault.size()));

    if (inNewState.isValid()) {
        // Set all properties from inNewState to mValueTree, ignoring extra ones if any.
        // If less, missing properties will be left as is.
        for (const auto& [prop_id, default_val]: NnId::OrderedStatePropertiesWithDefault) {
            if (inNewState.hasProperty(prop_id)) {
                mValueTree.setProperty(prop_id, inNewState.getProperty(prop_id), nullptr);
            }
        }

        // Children are not covered by the loop above, and the instrument mixer is one. Replaced
        // wholesale rather than merged: the saved set of instruments is the authority, and a stale
        // node left behind would keep muting an instrument the reloaded session no longer has.
        if (const auto saved_mixer = inNewState.getChildWithName(NnId::InstrumentMixerId); saved_mixer.isValid()) {
            mValueTree.removeChild(mValueTree.getChildWithName(NnId::InstrumentMixerId), nullptr);
            mValueTree.appendChild(saved_mixer.createCopy(), nullptr);
        }
    } else {
        jassertfalse;
    }
}

AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new NeuralNoteAudioProcessor();
}

#if JucePlugin_Enable_ARA
const ARA::ARAFactory* JUCE_CALLTYPE createARAFactory()
{
    return juce::ARADocumentControllerSpecialisation::createARAFactory<NeuralNoteARADocumentController>();
}
#endif
