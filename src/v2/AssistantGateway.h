#pragma once

#include <cymcp/resources.hpp>
#if defined(CYMCP_HAS_CODE_MODE)
#include <cymcp/code_mode.hpp>
#endif

namespace cydaw::v2 {

struct AssistantGatewayOptions {
    bool codeMode = false;
    cymcp::ToolGatewayOptions gateway;
    // Explicit host-owned file snapshots, read only on the first resource request.
    std::map<std::string, std::filesystem::path> documents;
};

AssistantGatewayOptions assistantGatewayOptions(const std::filesystem::path& documentationDirectory);

// Owns one gateway and its resources for the lifetime of a connection. Business
// policy, schemas and UI dispatch stay in the original registry.
class AssistantGateway {
public:
    AssistantGateway(std::shared_ptr<const cymcp::Registry>, AssistantGatewayOptions = {});
    std::shared_ptr<const cymcp::Registry> tools() const { return tools_; }
    std::shared_ptr<cymcp::ResourceRegistry> resources() const { return resources_; }
private:
    std::shared_ptr<cymcp::ResourceRegistry> resources_;
    std::shared_ptr<cymcp::ToolGateway> gateway_;
#if defined(CYMCP_HAS_CODE_MODE)
    std::shared_ptr<cymcp::CodeModeGateway> code_;
#endif
    std::shared_ptr<const cymcp::Registry> tools_;
};

} // namespace cydaw::v2
