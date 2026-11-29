#include "ModelHubClient.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>

// Local acceptance helper. Its JSON release is the host's, across the adapter
// boundary; the actual client keeps its own JSON release in its static library.
int main(int argc, char** argv) {
    if (argc < 4) return 2;
    using namespace cydaw::v2;
    using Json = nlohmann::json;
    try {
        Json config; std::ifstream(argv[2]) >> config;
        SharedModelContract contract;
        contract.name = config.at("name");
        contract.revision = config.value("revision", "");
        contract.repository = config.value("repository", "");
        for (const auto& file : config.at("files"))
            contract.files.push_back({file.at("path"), file.at("size"), file.at("sha256")});
        ModelHubClient client(std::filesystem::u8path(argv[1]));
        const std::string operation = argv[3];
        Json result;
        if (operation == "list") {
            std::size_t total = 0;
            const auto entries = client.list("", total);
            result = {{"total", total}};
        } else if (operation == "resolve") {
            const auto model = client.resolve(argc > 4 ? argv[4] : contract.name);
            result = {{"found", model.has_value()}};
            if (model) result["id"] = model->id;
        } else {
            const auto found = operation == "acquire" || operation == "register"
                ? client.acquire(contract, config.value("baseUrl", ""),
                    operation == "register" && argc > 4 ? std::filesystem::u8path(argv[4]) : std::filesystem::path{},
                    std::atomic<bool>{false}, {})
                : client.check(contract);
            const auto bytes = found.entry.u8string();
            result = {{"status", found.status}, {"entry", std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size())}};
            if (found.model) result["id"] = found.model->id;
        }
        std::cout << result.dump() << '\n';
    } catch (const ModelHubError& error) {
        std::cout << Json({{"error", error.code}, {"message", error.what()}}).dump() << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
