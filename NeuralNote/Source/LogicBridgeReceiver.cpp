#include "LogicBridgeReceiver.h"

#include "NNFileUtils.h"
#include "NeuralNoteMainView.h"
#include "NnGlobalSettings.h"
#include "NnLogger.h"
#include "PluginProcessor.h"

#if JUCE_MAC
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace
{
constexpr int POLL_INTERVAL_MS = 200;
constexpr int HEARTBEAT_EVERY_N_TICKS = 5; // 5 * 200 ms = 1000 ms

#if JUCE_MAC
void darwinNotificationCallback(CFNotificationCenterRef /*inCenter*/,
                                void* inObserver,
                                CFNotificationName /*inName*/,
                                const void* /*inObject*/,
                                CFDictionaryRef /*inUserInfo*/)
{
    if (auto* self = static_cast<LogicBridgeReceiver*>(inObserver)) {
        self->scheduleAsyncPoll();
    }
}
#endif
} // namespace

LogicBridgeReceiver::LogicBridgeReceiver(NeuralNoteAudioProcessor& inProcessor)
    : mProcessor(inProcessor)
{
#if JUCE_MAC
    if (CFStringRef cf_name = CFStringCreateWithCString(
            kCFAllocatorDefault, LogicBridgeQueue::DARWIN_NOTIFICATION_NAME, kCFStringEncodingUTF8)) {
        CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(),
                                        this,
                                        &darwinNotificationCallback,
                                        cf_name,
                                        nullptr,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
        CFRelease(cf_name);
    }
#endif

    startTimer(POLL_INTERVAL_MS);
}

LogicBridgeReceiver::~LogicBridgeReceiver()
{
#if JUCE_MAC
    CFNotificationCenterRemoveObserver(CFNotificationCenterGetDarwinNotifyCenter(), this, nullptr, nullptr);
#endif

    mAliveFlag->store(false);
    stopTimer();

    mQueue.clearActiveTargetIfOwned(mInstanceId);
}

void LogicBridgeReceiver::notifyEditorActivated()
{
    if (!NnGlobalSettings::getLogicBridgeEnabled()) {
        mQueue.clearActiveTargetIfOwned(mInstanceId);
        return;
    }

    mHeartbeatTicks = 0;
    mQueue.registerActiveTarget(mInstanceId, juce::Time::currentTimeMillis());
}

void LogicBridgeReceiver::notifyEditorClosed()
{
    mQueue.clearActiveTargetIfOwned(mInstanceId);
}

void LogicBridgeReceiver::scheduleAsyncPoll()
{
    std::weak_ptr<std::atomic<bool>> weak_alive = mAliveFlag;
    juce::MessageManager::callAsync([this, weak_alive] {
        if (auto alive = weak_alive.lock(); alive && alive->load()) {
            pollNow();
        }
    });
}

void LogicBridgeReceiver::pollNow()
{
    if (!NnGlobalSettings::getLogicBridgeEnabled()) {
        mQueue.clearActiveTargetIfOwned(mInstanceId);
        return;
    }

    const juce::int64 now_ms = juce::Time::currentTimeMillis();
    if (auto request = mQueue.tryClaimNextRequest(mInstanceId, now_ms)) {
        _handleRequest(*request);
    }
}

void LogicBridgeReceiver::timerCallback()
{
    if (!NnGlobalSettings::getLogicBridgeEnabled()) {
        mQueue.clearActiveTargetIfOwned(mInstanceId);
        return;
    }

    const juce::int64 now_ms = juce::Time::currentTimeMillis();

    if (++mHeartbeatTicks >= HEARTBEAT_EVERY_N_TICKS) {
        mHeartbeatTicks = 0;
        if (mProcessor.getActiveEditor() != nullptr && mQueue.isInstanceEligibleToClaim(mInstanceId, now_ms)) {
            mQueue.registerActiveTarget(mInstanceId, now_ms);
        }
    }

    if (auto request = mQueue.tryClaimNextRequest(mInstanceId, now_ms)) {
        _handleRequest(*request);
    }
}

void LogicBridgeReceiver::_handleRequest(const LogicBridgeQueue::BridgeRequest& inRequest)
{
    NnLogger::write(NnLogger::Level::Info,
                    "LogicBridgeReceiver: received " + juce::String(inRequest.audioFiles.size())
                        + " file(s) from Logic Bridge");

    if (mProcessor.getState() == Recording) {
        mProcessor.getSourceAudioManager()->stopRecording();
    } else if (mProcessor.getState() == Processing) {
        mProcessor.getTranscriptionManager()->discardTranscription();
    }

    const bool loaded = mProcessor.getSourceAudioManager()->onFilesDrop(inRequest.audioFiles);
    if (!loaded) {
        NnLogger::write(NnLogger::Level::Warning, "LogicBridgeReceiver: failed to load bridged audio file(s)");
        return;
    }

    // Bring editor UI up to date immediately even if the timer hasn't ticked yet.
    if (auto* main_view = mProcessor.getNeuralNoteMainView()) {
        main_view->repaintPianoRoll();
    }

    if (NnGlobalSettings::getAutoTranscribeOnImport() && NNFileUtils::isAnyModelInstalled()) {
        mProcessor.getTranscriptionManager()->startTranscription();
    }
}
