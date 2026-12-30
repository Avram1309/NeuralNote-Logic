#include "NeuralNoteARA.h"

#if JucePlugin_Enable_ARA

#include <algorithm>
#include <cmath>

#include <ARA_Library/Utilities/ARATimelineConversion.h>

#include "AudioUtils.h"
#include "NnLogger.h"

namespace
{
constexpr juce::int64 ARA_ARCHIVE_MAGIC = 0x4E4E415241000001LL; // "NNARA" v1
constexpr double MAX_EXTRACTION_SECONDS = 30.0 * 60.0;
constexpr double MIN_EXTRACTION_SECONDS = 0.02;

void readMusicalContextTiming(juce::ARAMusicalContext* inMusicalContext,
                              double inRegionStartSec,
                              double& outBpm,
                              double& outBarOffsetSec)
{
    outBpm = 0.0;
    outBarOffsetSec = 0.0;

    if (inMusicalContext == nullptr) {
        return;
    }

    auto* doc = inMusicalContext->getDocument();
    auto* doc_controller = (doc != nullptr) ? doc->getDocumentController() : nullptr;
    auto* content_access = (doc_controller != nullptr) ? doc_controller->getHostContentAccessController() : nullptr;
    if (content_access == nullptr
        || !content_access->isMusicalContextContentAvailable(inMusicalContext->getHostRef(),
                                                             ARA::kARAContentTypeTempoEntries)) {
        return;
    }

    const ARA::PlugIn::HostContentReader<ARA::kARAContentTypeTempoEntries> tempo_reader(inMusicalContext);
    if (tempo_reader.getEventCount() < 2) {
        return;
    }

    const ARA::TempoConverter tempo_converter(tempo_reader);
    const double region_quarter = tempo_converter.getQuarterForTime(inRegionStartSec);

    // Estimate instantaneous BPM over a short span starting at the region onset.
    const double next_time = tempo_converter.getTimeForQuarter(region_quarter + 1.0);
    const double beat_duration = next_time - inRegionStartSec;
    if (beat_duration > 1.0e-4 && std::isfinite(beat_duration)) {
        const double bpm = 60.0 / beat_duration;
        if (bpm >= 20.0 && bpm <= 999.0) {
            outBpm = bpm;
        }
    }

    if (content_access->isMusicalContextContentAvailable(inMusicalContext->getHostRef(),
                                                         ARA::kARAContentTypeBarSignatures)) {
        const ARA::PlugIn::HostContentReader<ARA::kARAContentTypeBarSignatures> bar_reader(inMusicalContext);
        if (bar_reader.getEventCount() >= 1) {
            const ARA::BarSignaturesConverter bar_converter(bar_reader);
            const int bar_index = bar_converter.getBarIndexForQuarter(region_quarter);
            const double bar_quarter = bar_converter.getQuarterForBarIndex(bar_index);
            const double bar_start_time = tempo_converter.getTimeForQuarter(bar_quarter);
            const double offset = inRegionStartSec - bar_start_time;
            if (offset >= 0.0 && std::isfinite(offset)) {
                outBarOffsetSec = offset;
            }
        }
    }
}
} // namespace

NeuralNoteARAPlaybackRenderer::NeuralNoteARAPlaybackRenderer(ARA::PlugIn::DocumentController* inDocumentController,
                                                             juce::ReadWriteLock& inProcessBlockLock)
    : juce::ARAPlaybackRenderer(inDocumentController)
    , mProcessBlockLock(inProcessBlockLock)
{
}

void NeuralNoteARAPlaybackRenderer::prepareToPlay(double inSampleRate,
                                                  int inMaximumSamplesPerBlock,
                                                  int inNumChannels,
                                                  juce::AudioProcessor::ProcessingPrecision /*inPrecision*/,
                                                  AlwaysNonRealtime inAlwaysNonRealtime)
{
    mSampleRate = inSampleRate > 0.0 ? inSampleRate : 48000.0;
    mMaximumSamplesPerBlock = std::max(1, inMaximumSamplesPerBlock);
    mNumChannels = std::max(1, inNumChannels);
    mUseBufferedReader = (inAlwaysNonRealtime == AlwaysNonRealtime::no);

    mTempBuffer = std::make_unique<juce::AudioBuffer<float>>(mNumChannels, mMaximumSamplesPerBlock);
    mSourceScratchBuffer = std::make_unique<juce::AudioBuffer<float>>(2, mMaximumSamplesPerBlock * 4);
    mAudioSourceReaders.clear();

    for (const auto* playback_region: getPlaybackRegions()) {
        auto* audio_source = playback_region->getAudioModification()->getAudioSource();
        if (audio_source == nullptr || mAudioSourceReaders.count(audio_source) > 0) {
            continue;
        }

        auto base_reader = std::make_unique<juce::ARAAudioSourceReader>(audio_source);
        if (!mUseBufferedReader) {
            mAudioSourceReaders.emplace(audio_source, ReaderEntry {std::move(base_reader), false});
        } else {
            const int read_ahead = juce::jmax(4 * mMaximumSamplesPerBlock, juce::roundToInt(2.0 * mSampleRate));
            auto buffered = std::make_unique<juce::BufferingAudioReader>(
                base_reader.release(), *mSharedReaderThread, read_ahead);
            mAudioSourceReaders.emplace(audio_source, ReaderEntry {std::move(buffered), true});
        }
    }
}

void NeuralNoteARAPlaybackRenderer::releaseResources()
{
    mAudioSourceReaders.clear();
    mTempBuffer.reset();
    mSourceScratchBuffer.reset();
}

bool NeuralNoteARAPlaybackRenderer::processBlock(juce::AudioBuffer<float>& ioBuffer,
                                                 juce::AudioProcessor::Realtime inRealtime,
                                                 const juce::AudioPlayHead::PositionInfo& inPositionInfo) noexcept
{
    const juce::ScopedTryReadLock lock(mProcessBlockLock);
    if (!lock.isLocked()) {
        return true;
    }

    const int num_samples = ioBuffer.getNumSamples();
    const int num_channels = ioBuffer.getNumChannels();
    if (num_samples <= 0 || num_channels <= 0 || mTempBuffer == nullptr) {
        return true;
    }

    const bool is_playing = inPositionInfo.getIsPlaying();
    const auto time_in_samples = inPositionInfo.getTimeInSamples().orFallback(0);
    bool did_render_any_region = false;
    bool success = true;

    if (is_playing) {
        const auto block_range = juce::Range<juce::int64>::withStartAndLength(time_in_samples, num_samples);

        for (const auto* playback_region: getPlaybackRegions()) {
            const auto playback_range =
                playback_region->getSampleRange(mSampleRate, juce::ARAPlaybackRegion::IncludeHeadAndTail::no);
            auto render_range = block_range.getIntersectionWith(playback_range);
            if (render_range.isEmpty()) {
                continue;
            }

            auto* audio_source = playback_region->getAudioModification()->getAudioSource();
            const auto reader_it = mAudioSourceReaders.find(audio_source);
            if (audio_source == nullptr || reader_it == mAudioSourceReaders.end()) {
                success = false;
                continue;
            }

            const double source_sr = audio_source->getSampleRate();
            if (source_sr <= 0.0 || !juce::exactlyEqual(source_sr, mSampleRate)) {
                // Keep playback safe when a host sends mismatched source sample rates without heap allocation.
                continue;
            }

            const juce::Range<juce::int64> mod_range {playback_region->getStartInAudioModificationSamples(),
                                                      playback_region->getEndInAudioModificationSamples()};
            const juce::int64 mod_offset = mod_range.getStart() - playback_range.getStart();
            render_range = render_range.getIntersectionWith(mod_range.movedToStartAt(playback_range.getStart()));
            if (render_range.isEmpty()) {
                continue;
            }

            const int samples_to_read = static_cast<int>(render_range.getLength());
            const int start_in_buffer = static_cast<int>(render_range.getStart() - block_range.getStart());
            const juce::int64 start_in_source = render_range.getStart() + mod_offset;

            const auto& entry = reader_it->second;
            entry.setReadTimeout(inRealtime == juce::AudioProcessor::Realtime::no ? 100 : 0);

            auto& read_buffer = did_render_any_region ? *mTempBuffer : ioBuffer;
            if (!did_render_any_region) {
                ioBuffer.clear();
            } else {
                read_buffer.clear(start_in_buffer, samples_to_read);
            }

            const int source_channels = std::min(static_cast<int>(audio_source->getChannelCount()), num_channels);
            if (source_channels == num_channels) {
                if (!entry.reader->read(&read_buffer, start_in_buffer, samples_to_read, start_in_source, true, true)) {
                    success = false;
                    continue;
                }
            } else if (mSourceScratchBuffer != nullptr
                       && samples_to_read <= mSourceScratchBuffer->getNumSamples()
                       && source_channels > 0) {
                mSourceScratchBuffer->clear(0, samples_to_read);
                if (!entry.reader->read(
                        mSourceScratchBuffer.get(), 0, samples_to_read, start_in_source, true, source_channels > 1)) {
                    success = false;
                    continue;
                }
                for (int ch = 0; ch < num_channels; ++ch) {
                    const int src_ch = std::min(ch, source_channels - 1);
                    read_buffer.copyFrom(ch, start_in_buffer, *mSourceScratchBuffer, src_ch, 0, samples_to_read);
                }
            } else {
                continue;
            }

            if (did_render_any_region) {
                for (int ch = 0; ch < num_channels; ++ch) {
                    ioBuffer.addFrom(ch, start_in_buffer, read_buffer, ch, start_in_buffer, samples_to_read);
                }
            } else {
                did_render_any_region = true;
            }
        }
    }

    if (!did_render_any_region) {
        ioBuffer.clear();
    }

    return success;
}

bool NeuralNoteARADocumentController::extractAudioForRegions(const std::vector<juce::ARAPlaybackRegion*>& inRegions,
                                                             juce::AudioBuffer<float>& outBuffer,
                                                             double& outSampleRate,
                                                             juce::String& outName,
                                                             double& outBarOffsetSec,
                                                             double& outBpm)
{
    std::vector<juce::ARAPlaybackRegion*> valid_regions;
    for (auto* region: inRegions) {
        if (region != nullptr && region->getAudioModification() != nullptr
            && region->getAudioModification()->getAudioSource() != nullptr
            && region->getDurationInPlaybackTime() > MIN_EXTRACTION_SECONDS) {
            valid_regions.push_back(region);
        }
    }

    if (valid_regions.empty()) {
        return false;
    }

    std::sort(valid_regions.begin(), valid_regions.end(), [](const auto* a, const auto* b) {
        return a->getStartInPlaybackTime() < b->getStartInPlaybackTime();
    });

    auto* first_region = valid_regions.front();
    auto* first_source = first_region->getAudioModification()->getAudioSource();
    const double target_sr = first_source->getSampleRate();
    const int target_channels = juce::jlimit(1, 2, static_cast<int>(first_source->getChannelCount()));

    if (target_sr <= 0.0) {
        return false;
    }

    const double start_sec = first_region->getStartInPlaybackTime();
    double end_sec = first_region->getEndInPlaybackTime();
    for (const auto* region: valid_regions) {
        end_sec = std::max(end_sec, region->getEndInPlaybackTime());
    }

    const double total_sec = std::min(end_sec - start_sec, MAX_EXTRACTION_SECONDS);
    if (total_sec <= MIN_EXTRACTION_SECONDS) {
        return false;
    }

    const int total_samples = static_cast<int>(std::ceil(total_sec * target_sr));
    outBuffer.setSize(target_channels, total_samples);
    outBuffer.clear();

    for (auto* region: valid_regions) {
        auto* source = region->getAudioModification()->getAudioSource();
        const double source_sr = source->getSampleRate();
        const int source_channels = std::max(1, static_cast<int>(source->getChannelCount()));
        const juce::int64 source_len = source->getSampleCount();
        if (source_sr <= 0.0 || source_len <= 0) {
            continue;
        }

        const juce::int64 mod_start =
            juce::jlimit<juce::int64>(0, source_len, region->getStartInAudioModificationSamples());
        const juce::int64 mod_end =
            juce::jlimit<juce::int64>(mod_start, source_len, region->getEndInAudioModificationSamples());
        const int read_samples = static_cast<int>(mod_end - mod_start);
        if (read_samples <= 0) {
            continue;
        }

        juce::AudioBuffer<float> region_buf(source_channels, read_samples);
        juce::ARAAudioSourceReader reader(source);
        if (!reader.read(&region_buf, 0, read_samples, mod_start, true, source_channels > 1)) {
            NnLogger::write(NnLogger::Level::Warning,
                            "NeuralNoteARA: failed reading audio source for region "
                                + juce::String(region->getName()));
            continue;
        }

        if (!juce::exactlyEqual(source_sr, target_sr)) {
            juce::AudioBuffer<float> resampled;
            AudioUtils::resampleBuffer(region_buf, resampled, source_sr, target_sr);
            region_buf = std::move(resampled);
        }

        const int dest_offset =
            juce::jmax(0, juce::roundToInt((region->getStartInPlaybackTime() - start_sec) * target_sr));
        if (dest_offset >= total_samples) {
            continue;
        }

        const int copy_samples = std::min(region_buf.getNumSamples(), total_samples - dest_offset);
        for (int ch = 0; ch < target_channels; ++ch) {
            const int src_ch = std::min(ch, region_buf.getNumChannels() - 1);
            outBuffer.addFrom(ch, dest_offset, region_buf, src_ch, 0, copy_samples);
        }
    }

    outSampleRate = target_sr;

    const juce::String base_name = juce::String(first_region->getName()).isNotEmpty()
                                       ? juce::String(first_region->getName())
                                       : juce::String(first_source->getName());
    outName = base_name.isNotEmpty() ? base_name : juce::String("ARA Region");
    if (valid_regions.size() > 1) {
        outName += " (+" + juce::String(static_cast<int>(valid_regions.size()) - 1) + ")";
    }

    if (auto* seq = first_region->getRegionSequence()) {
        readMusicalContextTiming(seq->getMusicalContext(), start_sec, outBpm, outBarOffsetSec);
    } else {
        outBpm = 0.0;
        outBarOffsetSec = 0.0;
    }

    return true;
}

void NeuralNoteARADocumentController::willBeginEditing(juce::ARADocument* /*inDocument*/)
{
    mProcessBlockLock.enterWrite();
}

void NeuralNoteARADocumentController::didEndEditing(juce::ARADocument* /*inDocument*/)
{
    mProcessBlockLock.exitWrite();
}

juce::ARAPlaybackRenderer* NeuralNoteARADocumentController::doCreatePlaybackRenderer() noexcept
{
    return new NeuralNoteARAPlaybackRenderer(getDocumentController(), mProcessBlockLock);
}

juce::ARAEditorRenderer* NeuralNoteARADocumentController::doCreateEditorRenderer() noexcept
{
    return new NeuralNoteARAEditorRenderer(getDocumentController());
}

bool NeuralNoteARADocumentController::doRestoreObjectsFromStream(
    juce::ARAInputStream& inInput,
    const juce::ARARestoreObjectsFilter* /*inFilter*/) noexcept
{
    const auto magic = inInput.readInt64();
    if (auto* archiving = getDocumentController()->getHostArchivingController()) {
        archiving->notifyDocumentUnarchivingProgress(1.0f);
    }
    return !inInput.failed() && magic == ARA_ARCHIVE_MAGIC;
}

bool NeuralNoteARADocumentController::doStoreObjectsToStream(
    juce::ARAOutputStream& inOutput,
    const juce::ARAStoreObjectsFilter* /*inFilter*/) noexcept
{
    const bool ok = inOutput.writeInt64(ARA_ARCHIVE_MAGIC);
    if (auto* archiving = getDocumentController()->getHostArchivingController()) {
        archiving->notifyDocumentArchivingProgress(1.0f);
    }
    return ok;
}

#endif // JucePlugin_Enable_ARA
