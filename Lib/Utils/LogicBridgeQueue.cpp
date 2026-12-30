#include "LogicBridgeQueue.h"

#include <algorithm>
#include <filesystem>

#if JUCE_MAC
#include <notify.h>
#endif

namespace
{
constexpr const char* ACTIVE_TARGET_FILENAME = "active_target.json";
constexpr const char* REQUEST_PREFIX = "req_";
constexpr const char* CLAIMED_PREFIX = "claimed_";
constexpr const char* JSON_SUFFIX = ".json";

bool extractTimestampMs(const juce::var& inParsed, juce::int64& outTimestampMs)
{
    if (auto* obj = inParsed.getDynamicObject()) {
        if (obj->hasProperty("timestamp_ms")) {
            outTimestampMs = static_cast<juce::int64>(obj->getProperty("timestamp_ms"));
            return true;
        }
    }
    return false;
}

std::optional<juce::int64> parseTimestampFromFilename(const juce::String& inName)
{
    // Expected format: req_00001700000000000_<id>.json or claimed_00001700000000000_<id>.json
    int prefix_len = 0;
    if (inName.startsWith(REQUEST_PREFIX)) {
        prefix_len = static_cast<int>(std::char_traits<char>::length(REQUEST_PREFIX));
    } else if (inName.startsWith(CLAIMED_PREFIX)) {
        prefix_len = static_cast<int>(std::char_traits<char>::length(CLAIMED_PREFIX));
    } else {
        return std::nullopt;
    }

    const int next_underscore = inName.indexOfChar(prefix_len, '_');
    if (next_underscore <= prefix_len) {
        return std::nullopt;
    }

    const juce::String digits = inName.substring(prefix_len, next_underscore);
    if (digits.isEmpty() || !digits.containsOnly("0123456789")) {
        return std::nullopt;
    }

    return digits.getLargeIntValue();
}
} // namespace

LogicBridgeQueue::LogicBridgeQueue(juce::File inBridgeDir)
    : mBridgeDir(std::move(inBridgeDir))
{
}

juce::String LogicBridgeQueue::_formatTimestampPrefix(juce::int64 inTimestampMs)
{
    const juce::int64 clamped = std::max<juce::int64>(0, inTimestampMs);
    return juce::String::formatted("%016lld", static_cast<long long>(clamped));
}

bool LogicBridgeQueue::_writeFileAtomically(const juce::File& inTempFile,
                                            const juce::File& inFinalFile,
                                            const juce::String& inContent)
{
    if (!inTempFile.replaceWithText(inContent, false, false, "\n")) {
        inTempFile.deleteFile();
        return false;
    }

    std::error_code ec;
    std::filesystem::rename(NNFileUtils::toPath(inTempFile), NNFileUtils::toPath(inFinalFile), ec);
    if (ec) {
        inTempFile.deleteFile();
        return false;
    }

    return true;
}

bool LogicBridgeQueue::registerActiveTarget(const juce::String& inInstanceId, juce::int64 inNowMs) const
{
    if (inInstanceId.isEmpty() || !NNFileUtils::ensureDirectoryExists(mBridgeDir)) {
        return false;
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty("instance_id", inInstanceId);
    obj->setProperty("timestamp_ms", inNowMs);

    const juce::String json = juce::JSON::toString(juce::var(obj), true);
    const juce::File temp_file = mBridgeDir.getChildFile("active_target_" + juce::Uuid().toString() + ".tmp");
    const juce::File final_file = mBridgeDir.getChildFile(ACTIVE_TARGET_FILENAME);

    return _writeFileAtomically(temp_file, final_file, json);
}

void LogicBridgeQueue::clearActiveTargetIfOwned(const juce::String& inInstanceId) const
{
    if (inInstanceId.isEmpty()) {
        return;
    }

    const juce::File target_file = mBridgeDir.getChildFile(ACTIVE_TARGET_FILENAME);
    if (!target_file.existsAsFile()) {
        return;
    }

    const juce::var parsed = juce::JSON::parse(target_file.loadFileAsString());
    if (auto* obj = parsed.getDynamicObject()) {
        if (obj->getProperty("instance_id").toString() == inInstanceId) {
            target_file.deleteFile();
        }
    }
}

bool LogicBridgeQueue::isInstanceEligibleToClaim(const juce::String& inInstanceId,
                                                 juce::int64 inNowMs,
                                                 juce::int64 inTargetTtlMs) const
{
    const juce::File target_file = mBridgeDir.getChildFile(ACTIVE_TARGET_FILENAME);
    if (!target_file.existsAsFile()) {
        return true;
    }

    const juce::var parsed = juce::JSON::parse(target_file.loadFileAsString());
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr) {
        return true;
    }

    const juce::String owner_id = obj->getProperty("instance_id").toString();
    if (owner_id.isEmpty() || owner_id == inInstanceId) {
        return true;
    }

    juce::int64 owner_ts = 0;
    if (!extractTimestampMs(parsed, owner_ts)) {
        return true;
    }

    return (inNowMs - owner_ts) > inTargetTtlMs;
}

juce::File LogicBridgeQueue::enqueueRequest(const juce::StringArray& inAudioFiles, juce::int64 inNowMs) const
{
    if (inAudioFiles.isEmpty() || !NNFileUtils::ensureDirectoryExists(mBridgeDir)) {
        return {};
    }

    juce::Array<juce::var> files_array;
    for (const auto& path: inAudioFiles) {
        if (path.isNotEmpty()) {
            files_array.add(path);
        }
    }

    if (files_array.isEmpty()) {
        return {};
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty("version", 1);
    obj->setProperty("timestamp_ms", inNowMs);
    obj->setProperty("files", files_array);

    const juce::String json = juce::JSON::toString(juce::var(obj), true);
    const juce::String stem = REQUEST_PREFIX + _formatTimestampPrefix(inNowMs) + "_" + juce::Uuid().toString();
    const juce::File temp_file = mBridgeDir.getChildFile(stem + ".tmp");
    const juce::File final_file = mBridgeDir.getChildFile(stem + JSON_SUFFIX);

    if (!_writeFileAtomically(temp_file, final_file, json)) {
        return {};
    }

#if JUCE_MAC
    notify_post(DARWIN_NOTIFICATION_NAME);
#endif

    return final_file;
}

std::optional<LogicBridgeQueue::BridgeRequest> LogicBridgeQueue::tryClaimNextRequest(const juce::String& inInstanceId,
                                                                                     juce::int64 inNowMs,
                                                                                     juce::int64 inMaxAgeMs) const
{
    if (!mBridgeDir.isDirectory()) {
        return std::nullopt;
    }

    // Prune stale request / claimed files regardless of target eligibility so dead files do not accumulate.
    juce::Array<juce::File> pending_files;
    for (const auto& file: mBridgeDir.findChildFiles(juce::File::findFiles, false, "*.json")) {
        const juce::String name = file.getFileName();
        const bool is_req = name.startsWith(REQUEST_PREFIX);
        const bool is_claimed = name.startsWith(CLAIMED_PREFIX);
        if (!is_req && !is_claimed) {
            continue;
        }

        const auto file_ts = parseTimestampFromFilename(name);
        const juce::int64 age_ms =
            file_ts.has_value() ? (inNowMs - *file_ts) : (inNowMs - file.getLastModificationTime().toMilliseconds());
        if (age_ms > inMaxAgeMs) {
            file.deleteFile();
            continue;
        }

        if (is_req) {
            pending_files.add(file);
        }
    }

    if (pending_files.isEmpty() || !isInstanceEligibleToClaim(inInstanceId, inNowMs)) {
        return std::nullopt;
    }

    // Lexicographical sort orders zero-padded timestamps oldest-first.
    std::sort(pending_files.begin(), pending_files.end(), [](const juce::File& a, const juce::File& b) {
        return a.getFileName() < b.getFileName();
    });

    for (const auto& req_file: pending_files) {
        const juce::String req_name = req_file.getFileName();
        const juce::String suffix = req_name.substring(static_cast<int>(std::char_traits<char>::length(REQUEST_PREFIX)));
        const juce::File claimed_file = mBridgeDir.getChildFile(CLAIMED_PREFIX + suffix);

        try {
            std::filesystem::rename(NNFileUtils::toPath(req_file), NNFileUtils::toPath(claimed_file));
        } catch (const std::filesystem::filesystem_error&) {
            // Another instance claimed or removed this file first.
            continue;
        }

        const juce::var parsed = juce::JSON::parse(claimed_file.loadFileAsString());
        claimed_file.deleteFile();

        auto* obj = parsed.getDynamicObject();
        if (obj == nullptr) {
            continue;
        }

        BridgeRequest request;
        extractTimestampMs(parsed, request.timestampMs);

        if (auto* files_var = obj->getProperty("files").getArray()) {
            for (const auto& entry: *files_var) {
                const juce::String path = entry.toString();
                if (path.isNotEmpty()) {
                    request.audioFiles.add(path);
                }
            }
        }

        if (!request.audioFiles.isEmpty()) {
            return request;
        }
    }

    return std::nullopt;
}
