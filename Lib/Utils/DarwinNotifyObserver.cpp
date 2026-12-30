#include "DarwinNotifyObserver.h"

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

struct DarwinNotifyObserver::Impl {
#if defined(__APPLE__)
    std::function<void()> callback;

    static void callbackThunk(CFNotificationCenterRef /*inCenter*/,
                              void* inObserver,
                              CFNotificationName /*inName*/,
                              const void* /*inObject*/,
                              CFDictionaryRef /*inUserInfo*/)
    {
        if (auto* impl = static_cast<Impl*>(inObserver)) {
            if (impl->callback != nullptr) {
                impl->callback();
            }
        }
    }
#endif
};

DarwinNotifyObserver::DarwinNotifyObserver(const char* inNotificationName, std::function<void()> inCallback)
    : mImpl(std::make_unique<Impl>())
{
#if defined(__APPLE__)
    mImpl->callback = std::move(inCallback);
    if (inNotificationName != nullptr) {
        if (CFStringRef cf_name =
                CFStringCreateWithCString(kCFAllocatorDefault, inNotificationName, kCFStringEncodingUTF8)) {
            CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(),
                                            mImpl.get(),
                                            &Impl::callbackThunk,
                                            cf_name,
                                            nullptr,
                                            CFNotificationSuspensionBehaviorDeliverImmediately);
            CFRelease(cf_name);
        }
    }
#else
    (void) inNotificationName;
    (void) inCallback;
#endif
}

DarwinNotifyObserver::~DarwinNotifyObserver()
{
#if defined(__APPLE__)
    if (mImpl != nullptr) {
        CFNotificationCenterRemoveObserver(CFNotificationCenterGetDarwinNotifyCenter(), mImpl.get(), nullptr, nullptr);
    }
#endif
}
