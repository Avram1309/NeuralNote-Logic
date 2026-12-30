#pragma once

#include <optional>

#include <JuceHeader.h>

#include "NNFileUtils.h"

/**
 * Atomic file-based IPC queue shared between the macOS `NeuralNote Logic Bridge.app`
 * (triggered via Shift+W as Logic Pro's External Sample Editor) and open NeuralNote
 * AU / VST3 / Standalone instances.
 *
 * Lives in Lib/Utils so both the plugin targets and UnitTests compile and test it directly.
 */
class LogicBridgeQueue
{
public:
    struct BridgeRequest {
        juce::StringArray audioFiles;
        juce::int64 timestampMs = 0;
    };

    inline static constexpr const char* DARWIN_NOTIFICATION_NAME = "com.draudio.neuralnote.logicbridge";
    inline static constexpr juce::int64 DEFAULT_TARGET_TTL_MS = 3500;
    inline static constexpr juce::int64 DEFAULT_MAX_AGE_MS = 30000;

    explicit LogicBridgeQueue(juce::File inBridgeDir = NNFileUtils::getLogicBridgeDirectory());

    const juce::File& getBridgeDirectory() const { return mBridgeDir; }

    /**
     * Atomically records this instance as the active target for incoming Shift+W requests.
     */
    bool registerActiveTarget(const juce::String& inInstanceId, juce::int64 inNowMs) const;

    /**
     * Removes active_target.json if and only if its instance_id matches inInstanceId.
     */
    void clearActiveTargetIfOwned(const juce::String& inInstanceId) const;

    /**
     * Returns true when this instance may claim requests: either no fresh target exists,
     * the existing target has expired past inTargetTtlMs, or this instance owns it.
     */
    bool isInstanceEligibleToClaim(const juce::String& inInstanceId,
                                   juce::int64 inNowMs,
                                   juce::int64 inTargetTtlMs = DEFAULT_TARGET_TTL_MS) const;

    /**
     * Writes an incoming request atomically as req_<padded_ms>_<uuid>.json and posts
     * a Darwin notification on macOS for immediate pickup.
     */
    juce::File enqueueRequest(const juce::StringArray& inAudioFiles, juce::int64 inNowMs) const;

    /**
     * Prunes stale request/claimed files, verifies target eligibility, and atomically
     * claims the oldest pending request via filesystem rename.
     */
    std::optional<BridgeRequest> tryClaimNextRequest(const juce::String& inInstanceId,
                                                     juce::int64 inNowMs,
                                                     juce::int64 inMaxAgeMs = DEFAULT_MAX_AGE_MS) const;

private:
    static juce::String _formatTimestampPrefix(juce::int64 inTimestampMs);
    static bool _writeFileAtomically(const juce::File& inTempFile,
                                     const juce::File& inFinalFile,
                                     const juce::String& inContent);

    juce::File mBridgeDir;
};
