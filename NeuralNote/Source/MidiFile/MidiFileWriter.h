//
// Created by Damien Ronssin on 11.03.23.
//

#ifndef MidiFileWriter_h
#define MidiFileWriter_h

#include <functional>
#include <map>
#include <optional>
#include <vector>

#include <JuceHeader.h>

#include "NoteEvent.h"

/** What to do when a transcription has more melodic instruments than there are channels. */
enum class MidiOverflowMode {
    // Hand the last channels out again. Two tracks on one channel means the later Program Change
    // wins for anything playing the file by channel; a DAW splitting the import by track is
    // unaffected.
    ReuseChannels = 0,
    // Write only the instruments carrying the most notes.
    DropExtraInstruments = 1,
};

struct MidiChannelMap {
    std::map<int, int> channelForProgram; // program -> MIDI channel, 1-16
    std::vector<int> droppedPrograms; // only ever non-empty in DropExtraInstruments
};

struct MidiExportOptions {
    double exportBpm = 120.0;
    double startOffsetSeconds = 0.0;
    MidiOverflowMode overflowMode = MidiOverflowMode::ReuseChannels;
    int timeSigNumerator = 4;
    int timeSigDenominator = 4;
    bool mergeMelodicToChannel1 = false;
};

/**
 * Assigns a channel to every instrument in inNoteEvents, in ascending program order so the file
 * matches the sidebar (InstrumentMixer orders the same way).
 *
 * Channel 10 is GM percussion -- a melodic instrument there plays as drums whatever its Program
 * Change says -- so it is reserved for drums even when the transcription has none. That leaves 15
 * melodic channels; past those, inMode decides. When inMergeMelodicToChannel1 is true, every
 * melodic instrument uses channel 1 while drums remain on channel 10.
 */
MidiChannelMap buildChannelMap(const std::vector<NoteEvent>& inNoteEvents,
                               MidiOverflowMode inMode,
                               bool inMergeMelodicToChannel1 = false);

class MidiFileWriter
{
public:
    bool writeMidiFile(const std::vector<NoteEvent>& inNoteEvents,
                       const File& fileToUse,
                       const MidiExportOptions& inOptions) const;

    bool writeMidiFile(const std::vector<NoteEvent>& inNoteEvents,
                       const File& fileToUse,
                       double inExportBpm,
                       double inStartOffsetSeconds,
                       MidiOverflowMode inOverflowMode) const;

    /**
     * Filters note events for single-instrument drag or active-instrument export.
     * Kept decoupled from InstrumentMixer via inIsProgramAudible so UnitTests can test it directly.
     */
    static std::vector<NoteEvent> filterNotesForExport(
        const std::vector<NoteEvent>& inAllNotes,
        const std::function<bool(int)>& inIsProgramAudible,
        bool inActiveOnly,
        std::optional<int> inSingleProgram = std::nullopt);

private:
    static double _BPMToMicrosecondsPerQuarterNote(double inTempoBPM);

    const int mTicksPerQuarterNote = 960;
};

#endif // MidiFileWriter_h
