#include <cymcp/mcp.hpp>

#include <iostream>

// Exercise the actual SDK discovery API against a running CyDaw instance.
int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    try {
        const auto result = cymcp::probe_local_mcp(argv[1], {}, std::chrono::milliseconds(1800));
        const auto status = result.status == cymcp::LocalMcpStatus::active ? "active"
            : result.status == cymcp::LocalMcpStatus::authentication_required ? "authentication_required"
            : "unverified";
        std::cout << cymcp::Json{{"status", status}, {"advertised", result.advertised},
            {"name", result.name}, {"version", result.version}}.dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
