#pragma once

#include <functional>
#include <memory>

/**
 * Pure-C++ RAII wrapper around macOS CFNotificationCenterGetDarwinNotifyCenter().
 * Isolated into its own translation unit without JUCE headers so Apple's MacTypes.h
 * (`Point`, `Component`) can never collide with `using namespace juce;`.
 */
class DarwinNotifyObserver
{
public:
    DarwinNotifyObserver(const char* inNotificationName, std::function<void()> inCallback);
    ~DarwinNotifyObserver();

    DarwinNotifyObserver(const DarwinNotifyObserver&) = delete;
    DarwinNotifyObserver& operator=(const DarwinNotifyObserver&) = delete;
    DarwinNotifyObserver(DarwinNotifyObserver&&) = delete;
    DarwinNotifyObserver& operator=(DarwinNotifyObserver&&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};
