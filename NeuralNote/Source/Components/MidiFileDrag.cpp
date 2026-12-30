//
// Created by Damien Ronssin on 11.03.23.
//

#include "MidiFileDrag.h"

#include "NnFonts.h"
#include "NnGlobalSettings.h"
#include "NnIcons.h"
#include "NnLogger.h"
#include "NnLook.h"

MidiFileDrag::MidiFileDrag(NeuralNoteAudioProcessor* inProcessor)
    : NnFlatButton("Drag MIDI out")
    , mProcessor(inProcessor)
{
    setIcon(nn::icons::downloadStroked, IconStyle::stroked, 13.0f);
    setLabel("Drag MIDI out", nn::fonts::buttonLabel());
    setPadding(12, 12, 7);

    // The one accent-outlined control in the window: this is the primary way a transcription
    // leaves the plugin.
    setColour(backgroundColourId, nn::colours::accentFillButton());
    setColour(outlineColourId, nn::colours::accent);
    setColour(iconColourId, nn::colours::accentText);
    setColour(textColourId, nn::colours::accentText);

    setTooltip("Drag the transcribed MIDI into your DAW");

    // There is nothing to press: it only drags.
    setWantsKeyboardFocus(false);
}

MidiFileDrag::~MidiFileDrag()
{
    if (mTempDirectory.isDirectory()) {
        mTempDirectory.deleteRecursively();
    }
}

void MidiFileDrag::mouseDown(const juce::MouseEvent& inEvent)
{
    NnFlatButton::mouseDown(inEvent);

    if (!isEnabled()) {
        return;
    }

    if (!NNFileUtils::ensureDirectoryExists(mTempDirectory)) {
        NnLogger::write(NnLogger::Level::Error, "MidiFileDrag: Temporary directory for midi file failed.");
        juce::NativeMessageBox::showMessageBoxAsync(
            juce::MessageBoxIconType::NoIcon, "Error", "Temporary directory for midi file failed.");
        return;
    }

    const auto out_file = mTempDirectory.getChildFile(
        NNFileUtils::getMidiExportFileName(mProcessor->getSourceAudioManager()->getDroppedFilename()));
    const auto* mixer = mProcessor->getInstrumentMixer();
    const auto notes = MidiFileWriter::filterNotesForExport(
        mProcessor->getTranscriptionManager()->getNoteEventVector(),
        [mixer](int inProgram) { return mixer == nullptr || mixer->isAudible(inProgram); },
        NnGlobalSettings::getExportActiveInstrumentsOnly());

    if (notes.empty()) {
        juce::NativeMessageBox::showMessageBoxAsync(
            juce::MessageBoxIconType::NoIcon, "Nothing to export", "All instruments are muted or empty.");
        return;
    }

    MidiExportOptions options;
    options.exportBpm = mProcessor->getValueTree().getProperty(NnId::ExportTempoId, 120.0);
    options.startOffsetSeconds = mProcessor->getSourceAudioManager()->getExportStartOffsetSeconds();
    options.overflowMode = static_cast<MidiOverflowMode>(static_cast<int>(mProcessor->getValueTree().getProperty(
        NnId::MidiOverflowModeId, static_cast<int>(MidiOverflowMode::ReuseChannels))));
    options.timeSigNumerator = mProcessor->getLatestHostTimeSigNumerator();
    options.timeSigDenominator = mProcessor->getLatestHostTimeSigDenominator();
    options.mergeMelodicToChannel1 = NnGlobalSettings::getMergeMidiToChannel1();

    const bool success = mMidiFileWriter.writeMidiFile(notes, out_file, options);

    if (!success) {
        NnLogger::write(NnLogger::Level::Error, "MidiFileDrag: Could not create the midi file.");
        juce::NativeMessageBox::showMessageBoxAsync(
            juce::MessageBoxIconType::NoIcon, "Error", "Could not create the midi file.");
        return;
    }

    juce::DragAndDropContainer::performExternalDragDropOfFiles({out_file.getFullPathName()}, false, this);

    // The drag runs a nested event loop, so the mouse-up that would normally clear the pressed
    // state never reaches this button.
    setState(buttonNormal);
}

void MidiFileDrag::mouseEnter(const juce::MouseEvent& inEvent)
{
    NnFlatButton::mouseEnter(inEvent);
    setMouseCursor(isEnabled() ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
}

void MidiFileDrag::mouseExit(const juce::MouseEvent& inEvent)
{
    NnFlatButton::mouseExit(inEvent);
    setMouseCursor(juce::MouseCursor::ParentCursor);
}
