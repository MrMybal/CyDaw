#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cydaw::v2 {

inline constexpr const char* modelHubSetupUrl = "https://github.com/MrMybal/CyModelHub/releases/latest";

// Standard-library boundary: no JSON type or dependency headers enter the host.
struct SharedModel {
    std::string id, name, repository, revision, format, architecture, modality, state;
    std::filesystem::path path, entry;
    bool folder = false;
};
struct SharedModelContract {
    std::string name, repository, revision, variant;
    std::string format = "transformers", architecture = "clap", modality = "audio";
    struct File { std::string path; std::uint64_t size; std::string sha256; };
    std::vector<File> files;
};
struct SharedModelResolution {
    std::string status, detail;
    std::optional<SharedModel> model;
    std::filesystem::path entry;
    bool ready() const { return status == "ready"; }
};
class ModelHubError : public std::runtime_error {
public:
    std::string code;
    ModelHubError(std::string code, const std::string& message);
};

// Every method can block. Call only from a background job or the model worker.
// Destruction never shuts down the shared service.
class ModelHubClient final {
public:
    explicit ModelHubClient(const std::filesystem::path& service = {});
    ~ModelHubClient();
    std::vector<SharedModel> list(const std::string& query, std::size_t& total);
    std::optional<SharedModel> resolve(const std::string& wanted);
    SharedModelResolution check(const SharedModelContract&, const std::string& id = {});
    using Progress = std::function<void(const std::string&, std::uint64_t, std::uint64_t)>;
    SharedModelResolution acquire(const SharedModelContract&, const std::string& baseUrl,
        const std::filesystem::path& existing, const std::atomic<bool>& stop,
        const Progress&, const std::string& id = {});
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace cydaw::v2
