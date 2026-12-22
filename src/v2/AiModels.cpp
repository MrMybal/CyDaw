#include <cydaw/base/Url.h>
#include <cydaw/base/Utilities.h>
#include <cydaw/base/Thread.h>
#include <cydaw/base/TextMap.h>
#include <cydaw/base/File.h>
#include "AiModels.h"

#include "Locations.h"
#include "SamplerMapFile.h"
#include "Widgets.h"

#include <array>
#include <cstring>
#include <utility>

namespace cydaw::v2 {

namespace {

// ---- SHA-256 (FIPS 180-4) -------------------------------------------------------------------

constexpr std::array<std::uint32_t, 64> kRound {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

constexpr std::uint32_t rotate(const std::uint32_t value, const int bits)
{
    return (value >> bits) | (value << (32 - bits));
}

cydaw::base::Text languageText(const cydaw::base::Value& value)
{
    if (value.isString())
        return value.toString();
    const auto text = value.getProperty(ui::french() ? "fr" : "en", {}).toString();
    return text.isNotEmpty() ? text : value.getProperty("en", {}).toString();
}

bool makeFolder(const cydaw::base::File& folder)
{
    return folder.isDirectory() || folder.createDirectory().wasOk();
}

} // namespace

Sha256::Sha256()
    : state_ { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 }
{
}

void Sha256::block(const std::uint8_t* data)
{
    std::uint32_t w[64];
    for (auto i = 0; i < 16; ++i)
        w[i] = (static_cast<std::uint32_t>(data[i * 4]) << 24) | (static_cast<std::uint32_t>(data[i * 4 + 1]) << 16)
               | (static_cast<std::uint32_t>(data[i * 4 + 2]) << 8) | static_cast<std::uint32_t>(data[i * 4 + 3]);
    for (auto i = 16; i < 64; ++i) {
        const auto s0 = rotate(w[i - 15], 7) ^ rotate(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const auto s1 = rotate(w[i - 2], 17) ^ rotate(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    auto e = state_[4], f = state_[5], g = state_[6], h = state_[7];
    for (auto i = 0; i < 64; ++i) {
        const auto s1 = rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25);
        const auto choice = (e & f) ^ (~e & g);
        const auto t1 = h + s1 + choice + kRound[static_cast<std::size_t>(i)] + w[i];
        const auto s0 = rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22);
        const auto majority = (a & b) ^ (a & c) ^ (b & c);
        const auto t2 = s0 + majority;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::add(const void* data, std::size_t size)
{
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    length_ += size;
    if (filled_ > 0) {
        const auto take = std::min(size, 64 - filled_);
        std::memcpy(buffer_ + filled_, bytes, take);
        filled_ += take;
        bytes += take;
        size -= take;
        if (filled_ < 64)
            return;
        block(buffer_);
        filled_ = 0;
    }
    while (size >= 64) {
        block(bytes);
        bytes += 64;
        size -= 64;
    }
    if (size > 0) {
        std::memcpy(buffer_, bytes, size);
        filled_ = size;
    }
}

cydaw::base::Text Sha256::hex()
{
    const auto bits = length_ * 8;
    const std::uint8_t one = 0x80;
    const std::uint8_t zero = 0;
    const auto savedLength = length_;
    add(&one, 1);
    while (filled_ != 56)
        add(&zero, 1);
    std::uint8_t tail[8];
    for (auto i = 0; i < 8; ++i)
        tail[i] = static_cast<std::uint8_t>(bits >> (56 - i * 8));
    add(tail, 8);
    length_ = savedLength;
    cydaw::base::Text out;
    for (const auto word : state_)
        out << cydaw::base::Text::toHexString(static_cast<std::int64_t>(word)).paddedLeft('0', 8);
    return out.toLowerCase();
}

cydaw::base::Text Sha256::ofFile(const cydaw::base::File& file, const std::atomic<bool>* stop)
{
    cydaw::base::FileInputStream in(file);
    if (!in.openedOk())
        return {};
    Sha256 hash;
    std::vector<char> buffer(1 << 20);
    for (;;) {
        if (stop != nullptr && stop->load())
            return {};
        const auto read = in.read(buffer.data(), 1 << 20);
        if (read <= 0)
            break;
        hash.add(buffer.data(), static_cast<std::size_t>(read));
    }
    return hash.hex();
}

// ---- The catalogue ---------------------------------------------------------------------------

std::int64_t AiModel::bytes() const
{
    std::int64_t total {};
    for (const auto& file : files)
        total += file.size;
    return total;
}

cydaw::base::Text AiModel::describe() const
{
    return languageText(description);
}

cydaw::base::Text AiModel::note() const
{
    return languageText(licenceNote);
}

AiModels::AiModels()
{
    loadCatalogue();
}

AiModels::~AiModels()
{
    cancel();
    job_.reset();
}

cydaw::base::File AiModels::catalogueFile() const
{
    if (const auto other = cydaw::base::SystemStats::getEnvironmentVariable("CYDAW_MODELS_CATALOGUE", {});
        other.isNotEmpty() && cydaw::base::File::isAbsolutePath(other))
        return cydaw::base::File(other);
    return app::factoryContentFolder().getChildFile("models.json");
}

void AiModels::loadCatalogue()
{
    // The same file as last time: the list stays as it is (a search thread
    // may be reading it; made again, its models would be freed under it).
    const auto text = catalogueFile().loadFileAsString();
    if (loaded_ && text == catalogueText_)
        return;
    loaded_ = true;
    catalogueText_ = text;
    models_.clear();
    packages_.clear();
    const auto json = cydaw::base::JSON::parse(text);
    if (const auto* list = json.getProperty("engine", {}).getProperty("packages", {}).getArray())
        for (const auto& item : *list)
            packages_.push_back({ item.getProperty("name", {}).toString(), item.getProperty("licence", {}).toString(),
                                  item.getProperty("url", {}).toString() });
    if (const auto* list = json.getProperty("models", {}).getArray())
        for (const auto& item : *list) {
            AiModel model;
            model.id = item.getProperty("id", {}).toString();
            model.version = item.getProperty("version", {}).toString();
            model.title = item.getProperty("title", model.id).toString();
            model.provider = item.getProperty("provider", {}).toString();
            model.kind = item.getProperty("kind", "clap").toString();
            model.isDefault = static_cast<bool>(item.getProperty("default", false));
            model.validated = static_cast<bool>(item.getProperty("validated", true));
            model.description = item.getProperty("description", {});
            model.homepage = item.getProperty("homepage", {}).toString();
            const auto licence = item.getProperty("licence", {});
            model.licence = licence.getProperty("name", {}).toString();
            model.licenceUrl = licence.getProperty("url", {}).toString();
            model.licencePage = licence.getProperty("page", model.homepage).toString();
            model.licenceNote = licence.getProperty("note", {});
            model.requiresAcceptance = static_cast<bool>(licence.getProperty("requiresAcceptance", false));
            const auto source = item.getProperty("source", {});
            model.host = source.getProperty("host", {}).toString();
            model.revision = source.getProperty("revision", {}).toString();
            model.baseUrl = source.getProperty("baseUrl", {}).toString();
            model.repository = source.getProperty("repository", {}).toString();
            model.variant = source.getProperty("variant", {}).toString();
            if (const auto* files = item.getProperty("files", {}).getArray())
                for (const auto& file : *files)
                    model.files.push_back({ file.getProperty("path", {}).toString(),
                                            static_cast<std::int64_t>(file.getProperty("size", 0)),
                                            file.getProperty("sha256", {}).toString().toLowerCase() });
            model.dimension = static_cast<int>(item.getProperty("dimension", 512));
            model.sampleRate = static_cast<double>(item.getProperty("sampleRate", 48'000.0));
            model.windowSeconds = static_cast<double>(item.getProperty("windowSeconds", 10.0));
            if (const auto* range = item.getProperty("similarity", {}).getArray(); range != nullptr && range->size() == 2) {
                model.similarityLow = static_cast<float>(static_cast<double>((*range)[0]));
                model.similarityHigh = static_cast<float>(static_cast<double>((*range)[1]));
            }
            // A file outside the model's folder is not one of its files.
            const auto safe = std::all_of(model.files.begin(), model.files.end(), [](const AiModel::File& file) {
                return locations::staysInside(file.path);
            });
            // Encrypted, or on this computer (a mirror, the tests' server).
            const auto secure = model.baseUrl.startsWithIgnoreCase("https://") || model.baseUrl.startsWithIgnoreCase("http://127.0.0.1:")
                || model.baseUrl.startsWithIgnoreCase("http://127.0.0.1/") || model.baseUrl.startsWithIgnoreCase("http://localhost:")
                || model.baseUrl.startsWithIgnoreCase("http://localhost/");
            // Its id and version name its folder (removed whole on "Remove").
            if (locations::isPlainName(model.id) && locations::isPlainName(model.version) && !model.files.empty() && safe
                && secure)
                models_.push_back(std::move(model));
        }
}

const AiModel* AiModels::find(const cydaw::base::Text& id) const
{
    for (const auto& model : models_)
        if (model.id == id || model.key() == id)
            return &model;
    return nullptr;
}

cydaw::base::File AiModels::folderOf(const AiModel& model) const
{
    {
        const std::scoped_lock lock(mutex_);
        if (auto found = shared_.find(model.id); found != shared_.end()) {
            const auto bytes = found->second.entry.u8string();
            return cydaw::base::File(cydaw::base::Text::fromUTF8(reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size())));
        }
    }
    return locations::folder(Location::aiModels).getChildFile(model.id).getChildFile(model.version);
}

bool AiModels::installed(const cydaw::base::Text& id) const
{
    const auto* model = find(id);
    if (model == nullptr)
        return false;
    if (shared(model->id)) return folderOf(*model).isDirectory();
    const auto folder = folderOf(*model);
    if (!folder.getChildFile("receipt.json").existsAsFile())
        return false;
    for (const auto& file : model->files)
        if (folder.getChildFile(file.path).getSize() != file.size)
            return false;
    return true;
}

cydaw::base::Value AiModels::receiptOf(const cydaw::base::Text& id) const
{
    const auto* model = find(id);
    if (model == nullptr) return {};
    const auto receipt = shared(model->id)
        ? locations::folder(Location::aiModels).getChildFile(".cymodelhub").getChildFile(model->key() + ".json")
        : folderOf(*model).getChildFile("receipt.json");
    return cydaw::base::JSON::parse(receipt);
}

// ---- Shared models: all service calls run on this background job -----------------------------
namespace {
std::filesystem::path nativePath(const cydaw::base::Text& value) {
    return std::filesystem::u8path(value.toStdString());
}
cydaw::base::Text pathText(const std::filesystem::path& value) {
    const auto bytes = value.u8string();
    return cydaw::base::Text::fromUTF8(reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()));
}
SharedModelContract contract(const AiModel& model) {
    SharedModelContract result;
    result.name = model.id.toStdString();
    result.repository = model.repository.toStdString();
    if (result.repository.empty() && model.baseUrl.startsWithIgnoreCase("https://huggingface.co/"))
        result.repository = model.baseUrl.fromFirstOccurrenceOf("huggingface.co/", false, true)
            .upToFirstOccurrenceOf("/resolve/", false, true).toStdString();
    result.revision = model.revision.toStdString();
    result.variant = model.variant.toStdString();
    for (const auto& file : model.files)
        result.files.push_back({file.path.toStdString(), static_cast<std::uint64_t>(file.size), file.sha256.toStdString()});
    return result;
}
cydaw::base::File hubReceipt(const AiModel& model) {
    return locations::folder(Location::aiModels).getChildFile(".cymodelhub").getChildFile(model.key() + ".json");
}
bool accepted(const AiModel& model) {
    return !model.requiresAcceptance || static_cast<bool>(cydaw::base::JSON::parse(hubReceipt(model))
        .getProperty("licence", {}).getProperty("acceptedByPerson", false));
}
} // namespace

class AiModels::Job final : public cydaw::base::Thread {
public:
    enum Mode { refresh, install, select, importModel };
    Job(AiModels& owner, Mode mode, AiModel model = {}, cydaw::base::Text wanted = {},
        cydaw::base::File from = {}, bool licenceAccepted = false)
        : cydaw::base::Thread("CyDaw shared models"), owner_(owner), mode_(mode), model_(std::move(model)),
          wanted_(std::move(wanted)), from_(std::move(from)), accepted_(licenceAccepted),
          models_(owner.models_), service_(owner.serviceExecutable()) {}
    ~Job() override { stop_ = true; stopThread(30'000); }
    void cancel() { stop_ = true; }
    void run() override {
        cydaw::base::Text error, code;
        bool ok = false;
        try {
            ModelHubClient hub(nativePath(service_));
            if (mode_ == refresh) {
                std::size_t total = 0;
                auto entries = hub.list(wanted_.toStdString(), total);
                std::map<cydaw::base::Text, SharedModel> ready;
                for (const auto& model : models_) {
                    if (stop_) break;
                    const auto found = hub.check(contract(model));
                    if (found.ready() && found.model && accepted(model)) {
                        auto value = *found.model; value.entry = found.entry;
                        ready.emplace(model.id, std::move(value));
                    }
                }
                const std::scoped_lock lock(owner_.mutex_);
                if (!stop_) {
                    owner_.shared_ = std::move(ready);
                    owner_.hub_ = {true, true, {}, {}, wanted_, total, std::move(entries)};
                }
            } else {
                std::string selected;
                if (mode_ == select) {
                    const auto candidate = hub.resolve(wanted_.toStdString());
                    if (stop_) throw ModelHubError("Cancelled", "Cancelled");
                    if (!candidate) throw ModelHubError("Absent", "Model absent from CyModelHub");
                    selected = candidate->id;
                    bool compatible = false;
                    for (const auto& model : models_) {
                        if (stop_) throw ModelHubError("Cancelled", "Cancelled");
                        const auto found = hub.check(contract(model), selected);
                        if (found.status == "ready" || found.status == "unverified") {
                            model_ = model; compatible = true; break;
                        }
                    }
                    if (!compatible) throw ModelHubError("Incompatible",
                        "This catalogue entry does not match a CLAP model supported by CyDaw");
                }
                if (model_.requiresAcceptance && !accepted_ && !accepted(model_))
                    throw ModelHubError("LicenceRequired", "Read and accept this model's licence in CyDaw first");
                if (stop_) throw ModelHubError("Cancelled", "Cancelled");
                const auto found = hub.acquire(contract(model_), model_.baseUrl.toStdString(),
                    nativePath(from_.getFullPathName()), stop_, [&](const std::string& step, std::uint64_t done, std::uint64_t total) {
                        const std::scoped_lock lock(owner_.mutex_);
                        owner_.progress_.step = "hub";
                        owner_.progress_.file = cydaw::base::Text(step);
                        owner_.progress_.done = static_cast<std::int64_t>(done);
                        owner_.progress_.total = static_cast<std::int64_t>(total);
                    }, selected);
                // Application-owned licence receipt, outside the shared weights.
                auto* receipt = new cydaw::base::Object();
                receipt->setProperty("model", model_.key());
                receipt->setProperty("source", "CyModelHub");
                receipt->setProperty("path", pathText(found.entry));
                receipt->setProperty("installed", cydaw::base::Time::getCurrentTime().toISO8601(true));
                auto* licence = new cydaw::base::Object();
                licence->setProperty("name", model_.licence);
                licence->setProperty("acceptedByPerson", accepted_ || accepted(model_));
                receipt->setProperty("licence", cydaw::base::Value(licence));
                cydaw::base::Array<cydaw::base::Value> files;
                for (const auto& file : model_.files) {
                    auto* item = new cydaw::base::Object();
                    item->setProperty("path", file.path); item->setProperty("size", file.size); item->setProperty("sha256", file.sha256);
                    files.add(cydaw::base::Value(item));
                }
                receipt->setProperty("files", files);
                const auto file = hubReceipt(model_);
                if (!makeFolder(file.getParentDirectory()) || !file.replaceWithText(cydaw::base::JSON::toString(cydaw::base::Value(receipt))))
                    throw ModelHubError("ReceiptFailed", "Cannot save the application's licence receipt");
                const std::scoped_lock lock(owner_.mutex_);
                auto shared = *found.model; shared.entry = found.entry;
                owner_.shared_[model_.id] = std::move(shared);
                owner_.hub_.connected = true;
                owner_.hub_.changed = true;
                owner_.hub_.error.clear(); owner_.hub_.code.clear();
            }
            ok = !stop_;
        } catch (const ModelHubError& e) {
            code = e.code; error = e.what();
        } catch (const std::exception& e) {
            code = "ClientError"; error = e.what();
        }
        const std::scoped_lock lock(owner_.mutex_);
        owner_.progress_.running = false;
        owner_.progress_.error = error;
        if (mode_ == refresh) {
            if (!ok) {
                owner_.hub_.connected = false;
                owner_.hub_.error = error; owner_.hub_.code = code;
                owner_.hub_.changed = true;
                owner_.shared_.clear();
            }
        } else {
            owner_.finished_ = Finished {model_.id, ok, stop_.load() || code == "Cancelled", error, mode_ == select};
            if (code == "ServiceUnavailable") {
                owner_.hub_.connected = false; owner_.hub_.error = error; owner_.hub_.code = code;
            }
        }
    }
private:
    AiModels& owner_;
    Mode mode_;
    AiModel model_;
    cydaw::base::Text wanted_;
    cydaw::base::File from_;
    bool accepted_;
    std::vector<AiModel> models_;
    cydaw::base::Text service_;
    std::atomic<bool> stop_ {};
};

bool AiModels::launch(std::unique_ptr<Job> job, const cydaw::base::Text& id, cydaw::base::Text& error) {
    {
        const std::scoped_lock lock(mutex_);
        if (progress_.running) { error = ui::Ls("Une opération CyModelHub est en cours", "A CyModelHub operation is running"); return false; }
    }
    job_.reset();
    {
        const std::scoped_lock lock(mutex_);
        progress_ = {}; progress_.running = true; progress_.id = id; progress_.step = "hub";
        finished_.reset();
    }
    job_ = std::move(job);
    job_->startThread(cydaw::base::Thread::Priority::low);
    return true;
}
bool AiModels::start(const cydaw::base::Text& id, bool licenceAccepted, const cydaw::base::File& from, cydaw::base::Text& error) {
    const auto* model = find(id);
    if (!model) { error = ui::Ls("Modèle inconnu : ", "Unknown model: ") + id; return false; }
    if (model->requiresAcceptance && !licenceAccepted && !accepted(*model)) {
        error = ui::Ls("Lisez et acceptez la licence de ", "Read and accept the licence of ") + model->title + ": " + model->licencePage;
        return false;
    }
    return launch(std::make_unique<Job>(*this, from == cydaw::base::File{} ? Job::install : Job::importModel, *model,
        cydaw::base::Text{}, from, licenceAccepted), model->id, error);
}
bool AiModels::install(const cydaw::base::Text& id, bool accepted, cydaw::base::Text& error) { return start(id, accepted, {}, error); }
bool AiModels::importFrom(const cydaw::base::Text& id, const cydaw::base::File& folder, bool accepted, cydaw::base::Text& error) {
    if (!folder.isDirectory()) { error = "No model directory"; return false; }
    return start(id, accepted, folder, error);
}
bool AiModels::refreshHub(const cydaw::base::Text& query, cydaw::base::Text& error) {
    return launch(std::make_unique<Job>(*this, Job::refresh, AiModel{}, query), {}, error);
}
bool AiModels::selectShared(const cydaw::base::Text& wanted, bool accepted, cydaw::base::Text& error) {
    return launch(std::make_unique<Job>(*this, Job::select, AiModel{}, wanted, cydaw::base::File{}, accepted), wanted, error);
}
void AiModels::cancel() { if (job_) job_->cancel(); }
bool AiModels::shared(const cydaw::base::Text& id) const {
    const std::scoped_lock lock(mutex_); return shared_.find(id) != shared_.end();
}
AiModels::HubState AiModels::hubState() const { const std::scoped_lock lock(mutex_); return hub_; }
bool AiModels::takeHubChanged() { const std::scoped_lock lock(mutex_); return std::exchange(hub_.changed, false); }
void AiModels::setServiceExecutable(const cydaw::base::Text& path) {
    const std::scoped_lock lock(mutex_);
    if (serviceExecutable_ == path) return;
    serviceExecutable_ = path; shared_.clear(); hub_ = {}; hub_.changed = true;
}
cydaw::base::Text AiModels::serviceExecutable() const { const std::scoped_lock lock(mutex_); return serviceExecutable_; }
cydaw::base::File AiModels::pathForLoading(const AiModel& model, cydaw::base::Text& error) const {
    std::string id;
    {
        const std::scoped_lock lock(mutex_);
        if (auto found = shared_.find(model.id); found != shared_.end()) id = found->second.id;
    }
    if (id.empty()) {
        const auto folder = folderOf(model);
        if (folder.isDirectory()) return folder;
        error = "Model absent: " + model.id;
        return {};
    }
    try {
        ModelHubClient hub(nativePath(serviceExecutable()));
        const auto found = hub.check(contract(model), id);
        if (found.ready()) return cydaw::base::File(pathText(found.entry));
        error = "CyModelHub: " + cydaw::base::Text(found.status) + " " + cydaw::base::Text(found.detail);
    } catch (const std::exception& e) { error = e.what(); }
    return {};
}
bool AiModels::remove(const cydaw::base::Text& id, cydaw::base::Text& error) {
    if (const auto current = progress(); current.running && current.id == id) {
        error = "A model operation is running"; return false;
    }
    if (shared(id)) {
        error = ui::Ls("Modèle partagé en lecture seule : gérez-le dans CyModelHub.", "Shared model is read-only: manage it in CyModelHub.");
        return false;
    }
    const auto* model = find(id);
    if (!model) { error = "Unknown model: " + id; return false; }
    const auto folder = folderOf(*model);
    if (!folder.isDirectory()) return true;
    if (!folder.moveToTrash() && !folder.deleteRecursively()) { error = "Cannot remove " + folder.getFullPathName(); return false; }
    return true;
}
AiModels::Progress AiModels::progress() const { const std::scoped_lock lock(mutex_); return progress_; }
std::optional<AiModels::Finished> AiModels::takeFinished() {
    const std::scoped_lock lock(mutex_); return std::exchange(finished_, {});
}
} // namespace cydaw::v2
