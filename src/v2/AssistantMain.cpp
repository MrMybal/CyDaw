#include "AssistantOperations.h"
#include "AssistantGateway.h"
#include "AssistantInsight.h"

#include <cymcp/mcp.hpp>

#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iostream>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

constexpr std::string_view help =
    "Usage: cydawctl [--port=PORT] list | describe NAME | call NAME [JSON|-|@FILE]\n"
    "       cydawctl [--port=PORT] gateway NAME [JSON|-|@FILE]\n"
    "       cydawctl --help | --version\n"
    "Without --port, list and describe are local and list_factory_effects can be called offline.\n"
    "To control a live session, enable local MCP and choose its port, or start with --mcp-port=PORT.\n"
    "Set CYDAW_MCP_TOKEN only for a profile that requires a token.\n"
    "Use - for JSON on stdin or @FILE for a UTF-8 JSON file. Results go to stdout.\n";

constexpr std::size_t maxArguments = 64 * 1024;

std::filesystem::path documentationDirectory(const std::filesystem::path& fallback)
{
#if defined(_WIN32)
    std::wstring buffer(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length && length < buffer.size()) {
        buffer.resize(length);
        return std::filesystem::path(buffer).parent_path() / "Documentation";
    }
#elif defined(__linux__)
    std::error_code error;
    auto executable = std::filesystem::read_symlink("/proc/self/exe", error);
    if (!error) return executable.parent_path() / "Documentation";
#endif
    return std::filesystem::absolute(fallback).parent_path() / "Documentation";
}

std::string readArguments(std::istream& stream)
{
    std::string input(maxArguments + 1, '\0');
    stream.read(input.data(), static_cast<std::streamsize>(input.size()));
    input.resize(static_cast<std::size_t>(stream.gcount()));
    if (stream.bad() || input.size() > maxArguments)
        throw cymcp::Error("InvalidArguments", "Cannot read JSON arguments larger than 64 KiB");
    return input;
}

cymcp::Json arguments(const std::string& arg)
{
    if (arg == "-")
        return cymcp::parse_json(readArguments(std::cin), maxArguments);
    if (arg.starts_with("@")) {
        std::ifstream file(std::filesystem::u8path(arg.substr(1)), std::ios::binary);
        if (!file)
            throw cymcp::Error("FileError", "Cannot open the JSON arguments file");
        return cymcp::parse_json(readArguments(file), maxArguments);
    }
    return cymcp::parse_json(arg, maxArguments);
}

int portNumber(const std::string& arg)
{
    const auto number = arg.substr(7);
    int port = 0;
    const auto last = number.data() + number.size();
    const auto parsed = std::from_chars(number.data(), last, port);
    if (parsed.ec != std::errc{} || parsed.ptr != last || port < 1 || port > 65535)
        throw cymcp::Error("InvalidArguments", "--port must be an integer between 1 and 65535");
    return port;
}

cymcp::Json call(cymcp::McpClient& client, const std::string& tool, const cymcp::Json& input,
                 const cymcp::Cancellation& cancellation)
{
    const auto reply = client.call_tool(tool, input, cancellation);
    if (reply.value("isError", false)) {
        const auto details = cymcp::parse_json(reply.at("content").at(0).at("text").get<std::string>());
        throw cymcp::Error(details.value("code", "ToolError"), details.value("message", "CyDaw rejected the operation"));
    }
    return reply.at("structuredContent");
}

} // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    cydaw::v2::AssistantInsight insight;
    const auto* secret = std::getenv("CYDAW_MCP_TOKEN");
    const std::string token = secret ? secret : "";
    try {
        int port = 0;
        std::vector<std::string> params;
        for (int i = 1; i < argc; ++i) {
            #if defined(_WIN32)
            const auto arg=cymcp::path_utf8(argv[i]);
#else
            const std::string arg(argv[i]);
#endif
            if (arg.starts_with("--port=")) {
                if (port != 0)
                    throw cymcp::Error("InvalidArguments", "Specify only one --port");
                port = portNumber(arg);
            } else {
                params.push_back(arg);
            }
        }
        if (params.empty() || (params.size() == 1 && (params[0] == "--help" || params[0] == "help"))) {
            std::cout << help;
            return 0;
        }
        if (params.size() == 1 && params[0] == "--version") {
            #if defined(CYMCP_HAS_CODE_MODE)
            constexpr bool codeModeCompiled = true;
#else
            constexpr bool codeModeCompiled = false;
#endif
            std::cout << cymcp::Json({{"applicationVersion", CYDAW_APPLICATION_VERSION},
                {"sdkVersion", cymcp::version}, {"sdkRevision", CYDAW_MCP_REVISION},
                {"codeModeCompiled", codeModeCompiled}}).dump() << '\n';
            return 0;
        }
        const auto& command = params[0];
        if (!((command == "list" && params.size() == 1) || (command == "describe" && params.size() == 2)
              || ((command == "call" || command == "gateway") && (params.size() == 2 || params.size() == 3))))
            throw cymcp::Error("InvalidArguments", "Use cydawctl --help for the command syntax");
        const auto name = params.size() > 1 ? cydaw::v2::assistantToolName(params[1]) : std::string{};
        const auto input = params.size() == 3 ? arguments(params[2]) : cymcp::Json::object();
        cymcp::Json result;
        if (port == 0) {
            const auto registry = cydaw::v2::makeAssistantRegistry();
            const auto root = documentationDirectory(std::filesystem::path(argv[0]));
            cydaw::v2::AssistantGateway gateway(registry, cydaw::v2::assistantGatewayOptions(root));
            if (command == "list")
                result = *registry->summaries();
            else if (command == "describe")
                result = registry->describe(name);
            else if (command == "gateway")
                result = gateway.tools()->invoke(params[1], input);
            else if (name == "catalog.list_factory_effects")
                result = gateway.tools()->invoke("cy_tools_call", {{"name", name}, {"arguments", input}});
            else
                throw cymcp::Error("InstanceRequired", "Use --port=PORT to call live operations");
        } else {
            cymcp::McpClient client("http://127.0.0.1:" + std::to_string(port) + "/mcp", token);
            cymcp::Cancellation deadline;
            deadline.deadline = cymcp::Clock::now() + std::chrono::seconds(35);
            client.connect(deadline);
            if (command == "list")
                result = client.list_tools(deadline);
            else if (command == "describe")
                result = call(client, "cy_tools_describe", {{"name", name}}, deadline);
            else if (command == "gateway")
                result = call(client, params[1], input, deadline);
            else
                result = call(client, "cy_tools_call", {{"name", name}, {"arguments", input}}, deadline);
        }
        std::cout << result.dump() << '\n';
        return 0;
    } catch (const cymcp::Error& error) {
        std::cerr << cymcp::Json({{"error", {{"code", error.code},
            {"message", cymcp::redact_error_message(error.what(), {token})}}}}).dump() << '\n';
        return error.code == "InvalidArguments" ? 2 : 1;
    } catch (const std::exception& error) {
        std::cerr << cymcp::Json({{"error", {{"code", "UnexpectedError"},
            {"message", cymcp::redact_error_message(error.what(), {token})}}}}).dump() << '\n';
        return 1;
    }
}
