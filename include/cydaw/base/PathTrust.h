#pragma once

// Servers a document names (\\server\share\...): opening a file there sends
// the Windows account's credentials to it, so a document somebody else wrote
// must not do it by itself. The hosts refused here are not contacted: File
// answers that nothing is there, until the host is allowed.

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <string_view>

#include <cydaw/base/Text.h>

namespace cydaw::base::path_trust {

namespace detail {
struct Refused {
    std::shared_mutex mutex;
    std::set<std::string> hosts;
    std::atomic<int> count { 0 };
};
inline Refused& refused()
{
    static Refused hosts;
    return hosts;
}
} // namespace detail

// The server of a path, in lower case; empty for a local one. A device path
// that names no drive is a server named "?": it can lead to one.
[[nodiscard]] inline std::string hostOf(const std::filesystem::path& path)
{
#if defined(_WIN32)
    const std::wstring_view text(path.native());
    const auto slash = [](const wchar_t c) { return c == L'\\' || c == L'/'; };
    if (text.size() < 3 || !slash(text[0]))
        return {};
    std::size_t begin = 2;
    const auto device = text.size() > 4 && slash(text[3])
                        && ((slash(text[1]) && (text[2] == L'?' || text[2] == L'.')) || (text[1] == L'?' && text[2] == L'?'));
    if (device) {
        const auto rest = text.substr(4);
        if (rest.size() > 1 && rest[1] == L':')
            return {};
        if (rest.size() < 5 || (rest[0] | 32) != L'u' || (rest[1] | 32) != L'n' || (rest[2] | 32) != L'c' || !slash(rest[3]))
            return "?";
        begin = 8;
    } else if (!slash(text[1])) {
        return {};
    }
    while (begin < text.size() && slash(text[begin]))
        ++begin;
    std::string host;
    for (auto at = begin; at < text.size() && !slash(text[at]); ++at) {
        const auto c = text[at];
        host += c < 128 ? static_cast<char>(c >= L'A' && c <= L'Z' ? c + 32 : c) : '_';
    }
    return host;
#else
    (void) path;
    return {};
#endif
}

[[nodiscard]] inline std::string hostOf(const Text& path)
{
    const auto text = path.toStdString();
    return hostOf(std::filesystem::path(std::u8string(text.begin(), text.end())));
}

[[nodiscard]] inline bool isNetworkPath(const Text& path) { return !hostOf(path).empty(); }
[[nodiscard]] inline Text networkHost(const Text& path) { return Text(hostOf(path)); }

inline void refuseHost(const std::string& host)
{
    if (host.empty())
        return;
    auto& refused = detail::refused();
    const std::unique_lock lock(refused.mutex);
    refused.hosts.insert(host);
    refused.count.store(static_cast<int>(refused.hosts.size()));
}

inline void allowHost(const std::string& host)
{
    auto& refused = detail::refused();
    const std::unique_lock lock(refused.mutex);
    refused.hosts.erase(host);
    refused.count.store(static_cast<int>(refused.hosts.size()));
}

[[nodiscard]] inline bool isRefused(const std::filesystem::path& path)
{
    auto& refused = detail::refused();
    if (refused.count.load(std::memory_order_acquire) == 0)
        return false;
    const auto host = hostOf(path);
    if (host.empty())
        return false;
    const std::shared_lock lock(refused.mutex);
    return refused.hosts.contains(host);
}

[[nodiscard]] inline bool isRefused(const Text& path)
{
    const auto text = path.toStdString();
    return isRefused(std::filesystem::path(std::u8string(text.begin(), text.end())));
}

// The \\uXXXX of a JSON text kept inside another one, as the characters they
// stand for (what is not ASCII as hostOf writes it).
[[nodiscard]] inline std::string withoutEscapes(const std::string_view text)
{
    std::string plain;
    plain.reserve(text.size());
    for (std::size_t at = 0; at < text.size();) {
        auto code = 0u;
        auto read = at + 6 <= text.size() && text[at] == '\\' && text[at + 1] == 'u';
        for (std::size_t digit = 2; read && digit < 6; ++digit) {
            const auto c = text[at + digit];
            const auto value = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
            read = value >= 0;
            code = code * 16 + static_cast<unsigned>(std::max(value, 0));
        }
        plain += read ? (code < 128 ? static_cast<char>(code) : '_') : text[at];
        at += read ? 6 : 1;
    }
    return plain;
}

namespace detail {
template <typename Found>
inline void scanHosts(const std::string_view text, Found& found)
{
    const auto inName = [](const char c) {
        return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '+' || c == '.' || c == ':';
    };
    // (The n of a \n is no name: the line begins after it.)
    const auto starts = [&](const std::size_t at) {
        return at == 0 || !inName(text[at - 1])
               || (at > 1 && text[at - 2] == '\\' && (text[at - 1] == 'n' || text[at - 1] == 'r' || text[at - 1] == 't'));
    };
    const auto hostChar = [](std::string& host, const char c) {
        const auto byte = static_cast<unsigned char>(c);
        // As hostOf, which reads UTF-16: one or two units a character.
        if (byte >= 0xc0)
            host += byte >= 0xf0 ? "__" : "_";
        else if (byte < 0x80)
            host += c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    };
    for (std::size_t at = 0; at + 2 < text.size();) {
        const auto next = text.find_first_of("\\/", at);
        if (next == std::string_view::npos)
            return;
        auto end = next;
        while (end < text.size() && (text[end] == '\\' || text[end] == '/'))
            ++end;
        // Not http://... either: what follows a colon is an address, not a share.
        if (end - next >= 2 && starts(next)) {
            std::string host;
            auto to = end;
            for (; to < text.size() && host.size() < 255; ++to) {
                const auto c = text[to];
                if (c == '\\' || c == '/')
                    break;
                if (static_cast<unsigned char>(c) < 32 || c == '"' || c == ' ' || c == '<' || c == '>' || c == '|')
                    break;
                hostChar(host, c);
            }
            // "//----/" in a script is a line, not a server.
            const auto named = std::ranges::any_of(host, [](const char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '_'; });
            if (named && to < text.size() && (text[to] == '\\' || text[to] == '/'))
                found(host);
            if (host == "?" || host == "." || host == "??") {
                // \\?\UNC\server\share
                if (to < text.size() && text.size() - to > 5) {
                    while (to < text.size() && (text[to] == '\\' || text[to] == '/'))
                        ++to;
                    if (text.size() - to > 4 && (text[to] | 32) == 'u' && (text[to + 1] | 32) == 'n' && (text[to + 2] | 32) == 'c') {
                        to += 3;
                        while (to < text.size() && (text[to] == '\\' || text[to] == '/'))
                            ++to;
                        std::string server;
                        for (; to < text.size() && text[to] != '\\' && text[to] != '/' && text[to] != '"' && server.size() < 255; ++to)
                            hostChar(server, text[to]);
                        if (!server.empty())
                            found(server);
                    }
                }
            }
        }
        at = end;
    }
}
} // namespace detail

// Every server a text may name: a path of its own, or one inside a longer
// text (a sampler's map kept as JSON, where each backslash is doubled). A
// path starts there: "folder//name", or two slashes amid data written in
// base64, name none.
template <typename Found>
inline void forEachHost(const std::string_view text, Found&& found)
{
    if (text.find("\\u") != std::string_view::npos)
        detail::scanHosts(withoutEscapes(text), found);
    else
        detail::scanHosts(text, found);
}

} // namespace cydaw::base::path_trust
