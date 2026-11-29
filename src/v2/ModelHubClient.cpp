#include "ModelHubClient.h"
#include <cymodelhub/client.hpp>

namespace cydaw::v2 {
namespace {
SharedModel model(const cymodelhub::Model& value) {
    return {value.id, value.name, value.repository, value.revision, value.format,
        value.architecture, value.modality, value.state, value.path, {}, value.folder};
}
cymodelhub::Requirement requirement(const SharedModelContract& value, const std::string& id) {
    cymodelhub::Requirement need;
    need.id = id;
    need.repository = value.repository;
    if (need.repository.empty() && id.empty()) need.name = value.name;
    need.revision = value.revision;
    need.variant = value.variant;
    need.format = value.format;
    need.architecture = value.architecture;
    need.modality = value.modality;
    need.type = "model";
    need.integrity = "hashes";
    for (const auto& file : value.files)
        need.files.push_back({file.path, file.size, file.sha256, "", true});
    return need;
}
cymodelhub::Package package(const SharedModelContract& value) {
    const auto need = requirement(value, {});
    cymodelhub::Package result;
    result.name = value.name;
    result.repository = value.repository;
    result.revision = value.revision;
    result.variant = value.variant;
    result.format = value.format;
    result.architecture = value.architecture;
    result.modality = value.modality;
    result.type = "model";
    result.application = "CyDaw";
    result.files = need.files;
    // CLAP's engine opens the complete folder, including processor/tokenizer.
    return result;
}
SharedModelResolution resolution(const cymodelhub::Resolution& value) {
    SharedModelResolution result;
    result.status = value.status_name;
    result.entry = value.entry.empty() ? value.path : value.entry;
    if (value.model) {
        result.model = model(*value.model);
        result.model->entry = result.entry;
    }
    for (const auto& reason : value.reasons) result.detail += reason + " ";
    if (!value.problems.empty()) result.detail += value.problems.dump();
    return result;
}
template<class Function> auto call(Function&& function) {
    try { return function(); }
    catch (const cymodelhub::Error& e) {
        const auto message = e.code == "ServiceUnavailable"
            ? std::string("CyModelHub is unavailable. Install the official setup or select CyModelHubService: ") + modelHubSetupUrl
            : e.code + ": " + e.what();
        throw ModelHubError(e.code, message);
    }
}
} // namespace

ModelHubError::ModelHubError(std::string value, const std::string& message)
    : std::runtime_error(message), code(std::move(value)) {}
struct ModelHubClient::Impl {
    cymodelhub::Client client;
    explicit Impl(const std::filesystem::path& service) : client([&] {
        cymodelhub::Options options;
        options.service_executable = service;
        // A local request should fail promptly, including while closing CyDaw.
        options.request_timeout = std::chrono::seconds(2);
        options.start_timeout = std::chrono::seconds(2);
        return options;
    }()) {}
};
ModelHubClient::ModelHubClient(const std::filesystem::path& service) : impl_(std::make_unique<Impl>(service)) {}
ModelHubClient::~ModelHubClient() = default;
std::vector<SharedModel> ModelHubClient::list(const std::string& query, std::size_t& total) {
    return call([&] {
        cymodelhub::Query options; options.text = query; options.limit = 500;
        std::vector<SharedModel> result;
        for (const auto& entry : impl_->client.list(options, &total)) result.push_back(model(entry));
        return result;
    });
}
std::optional<SharedModel> ModelHubClient::resolve(const std::string& wanted) {
    return call([&]() -> std::optional<SharedModel> {
        if (auto result = impl_->client.resolve(wanted)) return model(*result);
        return {};
    });
}
SharedModelResolution ModelHubClient::check(const SharedModelContract& value, const std::string& id) {
    return call([&] { return resolution(impl_->client.check(requirement(value, id))); });
}
SharedModelResolution ModelHubClient::acquire(const SharedModelContract& value, const std::string& baseUrl,
    const std::filesystem::path& existing, const std::atomic<bool>& stop, const Progress& progress, const std::string& id) {
    return call([&] {
        auto& hub = impl_->client;
        const auto need = requirement(value, id);
        const auto cancelled = [&] { if (stop.load()) throw cymodelhub::Error("Cancelled", "Cancelled"); };
        cancelled();
        auto found = hub.check(need);
        const auto wait = [&](const cymodelhub::Installation& installation) {
            try {
                hub.wait(installation, std::chrono::hours(6), [&](const cymodelhub::Json& job) {
                    if (stop.load()) throw cymodelhub::Error("Cancelled", "Cancelled");
                    if (progress) progress(job.value("message", ""), job.value("done", 0ULL), job.value("total", 0ULL));
                });
            } catch (...) {
                // Relinquish this caller's ticket, never force-cancel another caller.
                try { hub.leave(installation); } catch (...) {}
                throw;
            }
        };
        if (stop.load()) throw cymodelhub::Error("Cancelled", "Cancelled");
        if (!existing.empty()) {
            cancelled();
            // The person explicitly selected this persistent model directory.
            // Register in place; neither the adapter nor Hub copies its contents.
            const auto bytes = existing.u8string();
            const std::string path(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            hub.invoke("roots_add", {{"path", path}, {"label", "CyDaw"}});
            cancelled();
            wait(hub.register_model(existing, package(value)));
            cancelled();
            found = hub.check(need);
        }
        if (found.status == cymodelhub::Availability::unverified && found.model) {
            cancelled();
            wait(hub.verify(found.model->id));
            cancelled();
            found = hub.check(need);
        }
        if (found.status == cymodelhub::Availability::absent ||
            found.status == cymodelhub::Availability::installing ||
            found.status == cymodelhub::Availability::incomplete) {
            if (!id.empty())
                throw cymodelhub::Error("ModelIncomplete", "The selected shared model is no longer ready");
            cymodelhub::InstallRequest request;
            request.package = package(value);
            request.base_url = baseUrl;
            cancelled();
            wait(hub.install(request));
            cancelled();
            found = hub.check(need);
        }
        auto result = resolution(found);
        if (!result.ready()) throw cymodelhub::Error(result.status, "Model is " + result.status + ": " + result.detail);
        std::error_code error;
        if (!std::filesystem::is_directory(result.entry, error))
            throw cymodelhub::Error("Incompatible", "CLAP requires a complete model directory");
        return result;
    });
}
} // namespace cydaw::v2
