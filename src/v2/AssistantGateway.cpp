#include "AssistantGateway.h"

#include <cymcp/insight.hpp>
#if defined(CYMCP_HAS_CODE_MODE)
#include <cymcp/code_mode.hpp>
#endif
#include <cstdlib>
#include <fstream>

namespace cydaw::v2 {
namespace {
using cymcp::Json;
constexpr std::size_t maxDocumentBytes = 8 * 1024 * 1024;
constexpr std::size_t maxDocumentationBytes = 64 * 1024 * 1024;

std::filesystem::path utf8Path(const std::string& value)
{
    return std::filesystem::path(std::u8string(value.begin(), value.end()));
}

std::string environment(const char* key)
{
    const auto* value = std::getenv(key);
    return value ? value : "";
}

bool enabled(const char* key, bool fallback = false)
{
    const auto value = environment(key);
    if (value.empty()) return fallback;
    if (value == "0") return false;
    if (value == "1") return true;
    throw cymcp::Error("InvalidConfiguration", std::string(key) + " must be 0 or 1");
}

std::string manualUri(const std::filesystem::path& path)
{
    const auto bytes = std::filesystem::absolute(path).generic_u8string();
    std::string uri = bytes.starts_with(u8"/") ? "file://" : "file:///";
    constexpr char hex[] = "0123456789ABCDEF";
    for (const auto value : bytes) {
        const auto c = static_cast<unsigned char>(value);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
            || c == '/' || c == ':' || c == '-' || c == '.' || c == '_' || c == '~') uri += static_cast<char>(c);
        else { uri += '%'; uri += hex[c >> 4]; uri += hex[c & 15]; }
    }
    return uri + "#/en/overview";
}

// A document is an immutable snapshot after its first read. Neither gateway
// construction nor discovery opens a document body.
cymcp::Resource document(const std::string& uri, const std::filesystem::path& path)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > maxDocumentBytes)
        throw cymcp::Error("InvalidConfiguration", "Documentation resource unavailable or larger than 8 MiB");
    struct Snapshot { std::mutex mutex; std::shared_ptr<const std::string> bytes; };
    auto snapshot = std::make_shared<Snapshot>();
    cymcp::Resource resource;
    resource.uri = uri;
    resource.name = "CyDaw documentation";
    resource.mime_type = "text/plain";
    resource.size = static_cast<std::size_t>(size);
    resource.read = [snapshot, path, size](std::size_t offset, std::size_t length, const cymcp::CallContext& context) {
        context.cancellation.check();
        std::lock_guard lock(snapshot->mutex);
        if (!snapshot->bytes) {
            std::ifstream file(path, std::ios::binary);
            std::string bytes(static_cast<std::size_t>(size), '\0');
            if (!file || !file.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) || file.peek() != EOF)
                throw cymcp::Error("DocumentChanged", "Documentation changed or became unavailable; restart the connection");
            context.cancellation.check();
            snapshot->bytes = std::make_shared<const std::string>(std::move(bytes));
        }
        return offset < snapshot->bytes->size() ? snapshot->bytes->substr(offset, length) : std::string{};
    };
    return resource;
}
} // namespace

AssistantGatewayOptions assistantGatewayOptions(const std::filesystem::path& root)
{
    AssistantGatewayOptions options;
#if defined(CYMCP_HAS_CODE_MODE)
    options.codeMode = enabled("CYDAW_MCP_CODE_MODE", true);
#else
    options.codeMode = enabled("CYDAW_MCP_CODE_MODE");
#endif
    const auto index = environment("CYDAW_MCP_DOCUMENTATION_INDEX");
    if (!index.empty()) {
        const auto path = utf8Path(index);
        std::ifstream file(path, std::ios::binary);
        std::string bytes(1024 * 1024 + 1, '\0');
        if (!file) throw cymcp::Error("InvalidConfiguration", "Cannot open documentation index");
        file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        bytes.resize(static_cast<std::size_t>(file.gcount()));
        if (file.bad() || bytes.size() > 1024 * 1024)
            throw cymcp::Error("InvalidConfiguration", "Documentation index exceeds 1 MiB");
        const auto config = cymcp::parse_json(bytes);
        if (!config.value("enabled", false)) return options;
        const auto& entries = config.at("entries");
        if (!entries.is_array() || entries.size() > 1024)
            throw cymcp::Error("InvalidConfiguration", "Provide at most 1024 documentation entries");
        for (const auto& entry : entries) {
            cymcp::DocumentationLink link;
            link.id = entry.at("id").get<std::string>();
            link.title = entry.at("title").get<std::string>();
            link.uri = entry.at("uri").get<std::string>();
            link.kind = entry.value("kind", "app");
            link.format = entry.value("format", "link");
            link.mime_type = entry.value("mime_type", "");
            link.description = entry.value("description", "");
            link.language = entry.value("language", "");
            link.version = entry.value("version", "");
            if (entry.contains("path")) {
                auto source = utf8Path(entry.at("path").get<std::string>());
                if (source.is_relative()) source = path.parent_path() / source;
                if (!options.documents.emplace(link.uri, std::move(source)).second)
                    throw cymcp::Error("InvalidConfiguration", "Duplicate documentation resource URI");
            }
            options.gateway.documentation.push_back(std::move(link));
        }
    } else if (enabled("CYDAW_MCP_DOCUMENTATION", true)) {
        cymcp::DocumentationLink ai;
        ai.id = "ai-guide"; ai.title = "CyDaw agent guide";
        ai.uri = "cydaw://documentation/ai"; ai.kind = "ai";
        ai.format = "markdown"; ai.mime_type = "text/markdown"; ai.language = "en";
        options.gateway.documentation.push_back(ai);
        // Keep the guide outside the managed CyDoc export and its integrity inventory.
        options.documents.emplace(ai.uri, root.parent_path() / "AssistantGuide.md");
        cymcp::DocumentationLink manual;
        manual.id = "manual"; manual.title = "CyDaw complete manual";
        manual.uri = manualUri(root / "Documentation.html");
        manual.format = "cydoc"; manual.mime_type = "text/html"; manual.language = "en";
        options.gateway.documentation.push_back(std::move(manual));
    }
    return options;
}

AssistantGateway::AssistantGateway(std::shared_ptr<const cymcp::Registry> registry, AssistantGatewayOptions options)
    : resources_(std::make_shared<cymcp::ResourceRegistry>(cymcp::Policy(
        [](const cymcp::CallContext&, const std::string& operation, const Json&) {
            return operation == "resources.read" ? cymcp::Decision::allow : cymcp::Decision::deny;
        }), options.gateway.resources))
{
    CYMCP_INSIGHT_SCOPE("CyDaw/Assistant/Gateway");
    std::size_t documentationBytes = 0;
    for (const auto& [uri, path] : options.documents) {
        auto resource = document(uri, path);
        if (resource.size > maxDocumentationBytes - documentationBytes)
            throw cymcp::Error("InvalidConfiguration", "Documentation snapshots exceed 64 MiB per connection");
        documentationBytes += resource.size;
        resources_->add(std::move(resource));
    }
    if (options.codeMode) {
#if defined(CYMCP_HAS_CODE_MODE)
        cymcp::CodeModeOptions code;
        code.gateway = std::move(options.gateway);
        // Sequential native calls: the application dispatches session edits on the UI thread.
        code_ = std::make_shared<cymcp::CodeModeGateway>(std::move(registry), std::move(code), resources_);
        tools_ = code_->tools();
#else
        throw cymcp::Error("Unsupported", "Build with CYMCP_BUILD_CODE_MODE=ON to enable Code Mode");
#endif
    } else {
        gateway_ = std::make_shared<cymcp::ToolGateway>(std::move(registry), std::move(options.gateway), resources_);
        tools_ = gateway_->tools();
    }
}
} // namespace cydaw::v2
