#pragma once

#include <atomic>
#include <JuceHeader.h>

#include "LogicBridgeQueue.h"

class NeuralNoteAudioProcessor;

/**
 * Listens for Shift+W audio-region transfer requests queued by `NeuralNote Logic Bridge.app`
 * and loads them into the owning NeuralNoteAudioProcessor on the message thread.
 *
 * On macOS it registers a Darwin notification (`notify_register_dispatch`) for near-instant
 * (<5 ms) pickup; a 200 ms Timer acts as a fallback and refreshes the active-target heartbeat.
 */
class LogicBridgeReceiver : private juce::Timer
{
public:
    explicit LogicBridgeReceiver(NeuralNoteAudioProcessor& inProcessor);
    ~LogicBridgeReceiver() override;

    /** Marks this instance as the active target for Shift+W requests when enabled. */
    void notifyEditorActivated();

    /** Clears active_target.json if this instance owns it. */
    void notifyEditorClosed();

    /** Polls the queue immediately on the message thread. */
    void pollNow();

    const juce::String& getInstanceId() const { return mInstanceId; }

private:
    void timerCallback() override;
    void _handleRequest(const LogicBridgeQueue::BridgeRequest& inRequest);

    NeuralNoteAudioProcessor& mProcessor;
    const juce::String mInstanceId {juce::Uuid().toString()};
    LogicBridgeQueue mQueue;

    int mHeartbeatTicks = 0;
    std::shared_ptr<std::atomic<bool>> mAliveFlag {std::make_shared<std::atomic<bool>>(true)};

#if JUCE_MAC
    int mDarwinNotifyToken = -1;
#endif

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LogicBridgeReceiver)
};
