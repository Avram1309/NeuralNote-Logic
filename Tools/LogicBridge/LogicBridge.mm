#import <Cocoa/Cocoa.h>
#include <notify.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace
{
constexpr const char* kDarwinNotificationName = "com.draudio.neuralnote.logicbridge";
constexpr double kNoFilesGraceSeconds = 0.25;
constexpr double kClaimPollIntervalSeconds = 0.025;
constexpr int kMaxClaimPollAttempts = 18; // 18 * 25 ms = 450 ms

std::string jsonEscape(const std::string& input)
{
    std::ostringstream out;
    for (unsigned char ch: input) {
        switch (ch) {
            case '\"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\b': out << "\\b"; break;
            case '\f': out << "\\f"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (ch < 0x20) {
                    out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(ch) << std::dec;
                } else {
                    out << static_cast<char>(ch);
                }
                break;
        }
    }
    return out.str();
}

std::filesystem::path getBridgeDirectory()
{
    NSArray<NSURL*>* appSupportURLs =
        [[NSFileManager defaultManager] URLsForDirectory:NSApplicationSupportDirectory
                                               inDomains:NSUserDomainMask];
    if (appSupportURLs.count > 0) {
        // Note: JUCE's userApplicationDataDirectory on macOS maps to ~/Library, not ~/Library/Application Support.
        NSURL* libraryURL = [appSupportURLs.firstObject URLByDeletingLastPathComponent];
        if (libraryURL != nil && libraryURL.path != nil) {
            return std::filesystem::path(libraryURL.path.UTF8String) / "NeuralNote" / "bridge";
        }
    }

    const char* home = std::getenv("HOME");
    return std::filesystem::path(home != nullptr ? home : "/tmp") / "Library" / "NeuralNote" / "bridge";
}

std::filesystem::path enqueueBridgeRequest(const std::vector<std::string>& filePaths)
{
    if (filePaths.empty()) {
        return {};
    }

    const std::filesystem::path bridgeDir = getBridgeDirectory();
    std::error_code ec;
    std::filesystem::create_directories(bridgeDir, ec);
    if (ec) {
        return {};
    }

    const auto nowMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();

    std::ostringstream json;
    json << "{\"version\":1,\"timestamp_ms\":" << nowMs << ",\"files\":[";
    for (size_t i = 0; i < filePaths.size(); ++i) {
        if (i > 0) {
            json << ",";
        }
        json << "\"" << jsonEscape(filePaths[i]) << "\"";
    }
    json << "]}\n";

    std::ostringstream stem;
    stem << "req_" << std::setw(16) << std::setfill('0') << std::max<long long>(0, static_cast<long long>(nowMs))
         << "_" << getpid();

    const std::filesystem::path tempPath = bridgeDir / (stem.str() + ".tmp");
    const std::filesystem::path finalPath = bridgeDir / (stem.str() + ".json");

    {
        std::ofstream stream(tempPath, std::ios::binary | std::ios::trunc);
        if (!stream.is_open()) {
            return {};
        }
        const std::string payload = json.str();
        stream.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        stream.flush();
        if (!stream.good()) {
            stream.close();
            std::filesystem::remove(tempPath, ec);
            return {};
        }
    }

    std::filesystem::rename(tempPath, finalPath, ec);
    if (ec) {
        std::filesystem::remove(tempPath, ec);
        return {};
    }

    notify_post(kDarwinNotificationName);
    return finalPath;
}

NSURL* findStandaloneNeuralNoteApp()
{
    NSFileManager* fm = [NSFileManager defaultManager];
    NSURL* selfBundleURL = [[NSBundle mainBundle] bundleURL];
    NSURL* selfParentURL = [selfBundleURL URLByDeletingLastPathComponent];

    NSMutableArray<NSURL*>* candidates = [NSMutableArray array];
    if (selfParentURL != nil) {
        [candidates addObject:[[selfParentURL URLByDeletingLastPathComponent]
                                  URLByAppendingPathComponent:@"Standalone/NeuralNote.app"]];
        [candidates addObject:[selfParentURL URLByAppendingPathComponent:@"NeuralNote.app"]];
    }

    NSString* homeDir = NSHomeDirectory();
    if (homeDir != nil) {
        [candidates addObject:[NSURL fileURLWithPath:[homeDir stringByAppendingPathComponent:@"Applications/NeuralNote.app"]]];
    }
    [candidates addObject:[NSURL fileURLWithPath:@"/Applications/NeuralNote.app"]];

    for (NSURL* candidate in candidates) {
        if (candidate.path != nil && [fm fileExistsAtPath:candidate.path]) {
            return candidate;
        }
    }

    return [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:@"com.draudio.neuralnote"];
}
} // namespace

@interface LogicBridgeDelegate : NSObject <NSApplicationDelegate> {
    std::filesystem::path _requestPath;
}
@property (nonatomic, strong) NSMutableArray<NSString*>* pendingPaths;
@property (nonatomic, assign) BOOL requestSubmitted;
@property (nonatomic, assign) int pollAttempts;
@property (nonatomic, strong) NSTimer* launchGraceTimer;
@property (nonatomic, strong) NSTimer* claimPollTimer;
@end

@implementation LogicBridgeDelegate

- (instancetype)init
{
    self = [super init];
    if (self != nil) {
        _pendingPaths = [NSMutableArray array];
        _requestSubmitted = NO;
        _pollAttempts = 0;
    }
    return self;
}

- (void)addFilePathIfValid:(NSString*)path
{
    if (path == nil || path.length == 0 || [path hasPrefix:@"-psn_"]) {
        return;
    }
    if (![self.pendingPaths containsObject:path]) {
        [self.pendingPaths addObject:path];
    }
}

- (void)submitPendingPathsIfReady
{
    if (self.requestSubmitted || self.pendingPaths.count == 0) {
        return;
    }

    [self.launchGraceTimer invalidate];
    self.launchGraceTimer = nil;

    std::vector<std::string> utf8Paths;
    utf8Paths.reserve(self.pendingPaths.count);
    for (NSString* path in self.pendingPaths) {
        if (path.UTF8String != nullptr) {
            utf8Paths.emplace_back(path.UTF8String);
        }
    }

    self.requestSubmitted = YES;
    _requestPath = enqueueBridgeRequest(utf8Paths);
    if (_requestPath.empty()) {
        [NSApp terminate:nil];
        return;
    }

    self.pollAttempts = 0;
    self.claimPollTimer = [NSTimer scheduledTimerWithTimeInterval:kClaimPollIntervalSeconds
                                                           target:self
                                                         selector:@selector(onClaimPollTimer:)
                                                         userInfo:nil
                                                          repeats:YES];
}

- (void)onLaunchGraceTimer:(NSTimer*)timer
{
    (void)timer;
    if (!self.requestSubmitted) {
        [self submitPendingPathsIfReady];
        if (!self.requestSubmitted) {
            [NSApp terminate:nil];
        }
    }
}

- (void)onClaimPollTimer:(NSTimer*)timer
{
    (void)timer;
    std::error_code ec;
    if (_requestPath.empty() || !std::filesystem::exists(_requestPath, ec)) {
        [self.claimPollTimer invalidate];
        self.claimPollTimer = nil;
        [NSApp terminate:nil];
        return;
    }

    self.pollAttempts += 1;
    if (self.pollAttempts < kMaxClaimPollAttempts) {
        return;
    }

    [self.claimPollTimer invalidate];
    self.claimPollTimer = nil;

    NSURL* appURL = findStandaloneNeuralNoteApp();
    if (appURL == nil) {
        [NSApp terminate:nil];
        return;
    }

    NSWorkspaceOpenConfiguration* config = [NSWorkspaceOpenConfiguration configuration];
    config.activates = NO;

    __block BOOL finished = NO;
    [[NSWorkspace sharedWorkspace] openApplicationAtURL:appURL
                                          configuration:config
                                      completionHandler:^(NSRunningApplication* app, NSError* error) {
                                          (void)app;
                                          (void)error;
                                          dispatch_async(dispatch_get_main_queue(), ^{
                                              if (!finished) {
                                                  finished = YES;
                                                  [NSApp terminate:nil];
                                              }
                                          });
                                      }];

    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(300 * NSEC_PER_MSEC)), dispatch_get_main_queue(), ^{
        if (!finished) {
            finished = YES;
            [NSApp terminate:nil];
        }
    });
}

- (void)application:(NSApplication*)application openURLs:(NSArray<NSURL*>*)urls
{
    (void)application;
    for (NSURL* url in urls) {
        if (url.isFileURL && url.path != nil) {
            [self addFilePathIfValid:url.path];
        }
    }
    [self submitPendingPathsIfReady];
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification
{
    (void)notification;

    NSArray<NSString*>* args = [[NSProcessInfo processInfo] arguments];
    for (NSUInteger i = 1; i < args.count; ++i) {
        NSString* arg = args[i];
        if (![arg hasPrefix:@"-"]) {
            [self addFilePathIfValid:arg];
        }
    }

    if (self.pendingPaths.count > 0) {
        [self submitPendingPathsIfReady];
    } else {
        // Wait briefly for AppleEvents (application:openURLs:) sent by Logic Pro via Shift+W.
        self.launchGraceTimer = [NSTimer scheduledTimerWithTimeInterval:kNoFilesGraceSeconds
                                                                 target:self
                                                               selector:@selector(onLaunchGraceTimer:)
                                                               userInfo:nil
                                                                repeats:NO];
    }
}

@end

int main(int argc, const char* argv[])
{
    (void)argc;
    (void)argv;
    @autoreleasepool {
        NSApplication* app = [NSApplication sharedApplication];
        LogicBridgeDelegate* delegate = [[LogicBridgeDelegate alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
