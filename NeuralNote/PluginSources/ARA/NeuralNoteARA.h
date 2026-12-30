#pragma once

#include <JuceHeader.h>

#if JucePlugin_Enable_ARA

#include <map>
#include <memory>
#include <vector>

class NeuralNoteARAPlaybackRenderer final : public juce::ARAPlaybackRenderer
{
public:
    NeuralNoteARAPlaybackRenderer(ARA::PlugIn::DocumentController* inDocumentController,
                                  juce::ReadWriteLock& inProcessBlockLock);

    void prepareToPlay(double inSampleRate,
                       int inMaximumSamplesPerBlock,
                       int inNumChannels,
                       juce::AudioProcessor::ProcessingPrecision inPrecision,
                       AlwaysNonRealtime inAlwaysNonRealtime) override;

    void releaseResources() override;

    bool processBlock(juce::AudioBuffer<float>& ioBuffer,
                      juce::AudioProcessor::Realtime inRealtime,
                      const juce::AudioPlayHead::PositionInfo& inPositionInfo) noexcept override;

    using juce::ARAPlaybackRenderer::processBlock;

private:
    struct SharedReaderThread final : juce::TimeSliceThread {
        SharedReaderThread()
            : juce::TimeSliceThread("NeuralNote ARA Sample Reader")
        {
            startThread(Priority::high);
        }
    };

    struct ReaderEntry {
        std::unique_ptr<juce::AudioFormatReader> reader;
        bool isBuffered = false;

        void setReadTimeout(int inTimeoutMs) const
        {
            if (isBuffered) {
                static_cast<juce::BufferingAudioReader*>(reader.get())->setReadTimeout(inTimeoutMs);
            }
        }
    };

    juce::ReadWriteLock& mProcessBlockLock;
    juce::SharedResourcePointer<SharedReaderThread> mSharedReaderThread;
    std::map<juce::ARAAudioSource*, ReaderEntry> mAudioSourceReaders;
    std::unique_ptr<juce::AudioBuffer<float>> mTempBuffer;
    std::unique_ptr<juce::AudioBuffer<float>> mSourceScratchBuffer;
    double mSampleRate = 48000.0;
    int mMaximumSamplesPerBlock = 512;
    int mNumChannels = 2;
    bool mUseBufferedReader = true;
};

class NeuralNoteARAEditorRenderer final : public juce::ARAEditorRenderer
{
public:
    using juce::ARAEditorRenderer::ARAEditorRenderer;
};

class NeuralNoteARADocumentController final : public juce::ARADocumentControllerSpecialisation
{
public:
    using juce::ARADocumentControllerSpecialisation::ARADocumentControllerSpecialisation;

    /**
     * Reads one or more ARA playback regions in chronological order, preserving pauses between
     * fragments as silence and extracting host BPM / bar-line offset when the musical context
     * exposes tempo and bar signatures.
     */
    static bool extractAudioForRegions(const std::vector<juce::ARAPlaybackRegion*>& inRegions,
                                       juce::AudioBuffer<float>& outBuffer,
                                       double& outSampleRate,
                                       juce::String& outName,
                                       double& outBarOffsetSec,
                                       double& outBpm);

protected:
    void willBeginEditing(juce::ARADocument* inDocument) override;
    void didEndEditing(juce::ARADocument* inDocument) override;

    juce::ARAPlaybackRenderer* doCreatePlaybackRenderer() noexcept override;
    juce::ARAEditorRenderer* doCreateEditorRenderer() noexcept override;

    bool doRestoreObjectsFromStream(juce::ARAInputStream& inInput,
                                    const juce::ARARestoreObjectsFilter* inFilter) noexcept override;

    bool doStoreObjectsToStream(juce::ARAOutputStream& inOutput,
                                const juce::ARAStoreObjectsFilter* inFilter) noexcept override;

private:
    juce::ReadWriteLock mProcessBlockLock;
};

#endif // JucePlugin_Enable_ARA
