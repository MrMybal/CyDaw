#include "AssistantGateway.h"
#include "AssistantOperations.h"
#include "AssistantInsight.h"
#include <fstream>
#include <iostream>
#include <set>
#if CYMCP_INSIGHT_ENABLED
#include <CyInsightLib/Trace.hpp>
#endif
using cymcp::Json;
using namespace cydaw::v2;
namespace {
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F&& call) {
    try { call(); } catch (const cymcp::Error&) { return; }
    throw std::runtime_error("Expected a rejected operation");
}
Json invoke(const AssistantGateway& g, const char* tool, Json args = Json::object(), const cymcp::CallContext& c = {})
{ return g.tools()->invoke(tool, args, c); }
Json call(const AssistantGateway& g, const std::string& tool, Json args = Json::object(), const cymcp::CallContext& c = {})
{ return invoke(g, "cy_tools_call", {{"name", assistantToolName(tool)}, {"arguments", args}}, c); }
struct Fixture {
    std::shared_ptr<std::atomic_bool> edits = std::make_shared<std::atomic_bool>(false);
    std::atomic_int calls{0};
    std::shared_ptr<cymcp::Registry> registry = makeAssistantRegistry(
        [this](const std::string& name, const Json& args, const cymcp::CallContext& c) -> Json {
            c.cancellation.check(); ++calls;
            if (name == "list_tracks") return {{"tracks", Json::array()}, {"total", 0}, {"nextOffset", nullptr}};
            if (name == "set_tempo") return {{"tempo", args.at("bpm")}, {"numerator", 4}, {"denominator", 4}};
            if (name == "dj") return {{"log", "private error one\ncontext\nprivate ERROR two\nend"}};
            throw cymcp::Error("UnexpectedCall", "Unexpected test dispatch");
        }, edits);
    AssistantGateway gateway;
    explicit Fixture(bool code) : gateway(registry, AssistantGatewayOptions{code, {}, {}}) {}
};
void discovery(bool code) {
    Fixture f(code); auto& g = f.gateway;
    check(g.tools()->size() == (code ? 6 : 5), "Only gateway tools in bootstrap");
    check(g.tools()->describe().dump().find("Set the session tempo") == std::string::npos, "No business schemas in bootstrap");
    auto groups = invoke(g, "cy_tools_search", {{"view", "categories"}});
    check(groups.at("total_functions") == f.registry->size(), "All operations counted");
    check(groups.at("total_categories") >= 10, "Meaningful categories");
    std::size_t sum = 0;
    for (const auto& group : groups.at("categories")) sum += group.at("functions").get<std::size_t>();
    check(sum == f.registry->size(), "Category counts match registry");
    std::set<std::string> found; Json query = Json::object();
    do {
        auto page = invoke(g, "cy_tools_search", query);
        for (const auto& tool : page.at("tools")) {
            check(!tool.contains("inputSchema"), "Metadata only"); found.insert(tool.at("name"));
        }
        if (!page.contains("nextCursor")) break;
        query["cursor"] = page.at("nextCursor");
    } while (true);
    check(found.size() == f.registry->size(), "All functions discoverable");
    for (const auto* tool : {"render.render_arrangement", "render.render_status", "render.cancel_render",
                             "clips.add_midi_clips", "clips.add_notes", "clips.list_notes",
                             "automation.add_automation", "automation.list_automation", "session.save_project_copy",
                             "devices.new_sampler", "devices.sampler_status", "session.set_master_gain"})
        check(found.contains(tool), "Production tools are discoverable");
    check(assistantReadOnly("render_status", Json::object()) && assistantReadOnly("list_notes", Json::object())
        && assistantReadOnly("sampler_status", Json::object()) && !assistantReadOnly("new_sampler", Json::object())
        && !assistantReadOnly("cancel_render", Json::object()) && !assistantReadOnly("render_arrangement", Json::object())
        && !assistantReadOnly("add_midi_clips", Json::object()) && !assistantReadOnly("save_project_copy", Json::object()),
        "Production edit policy");
    const auto render = invoke(g, "cy_tools_describe", {{"name", "render.render_arrangement"}});
    check(render.at("inputSchema").at("properties").contains("ranges")
        && !render.at("inputSchema").at("properties").contains("async"), "Native exports always return a job");
    auto tracks = invoke(g, "cy_tools_search", {{"category", "tracks"}, {"query", "mixer"}});
    check(!tracks.at("tools").empty(), "Category plus full description search");
    for (const auto& tool : tracks.at("tools")) check(tool.at("category") == "tracks", "Exact category filter");
    check(invoke(g, "cy_tools_describe", {{"name", "session.set_tempo"}}).at("inputSchema").at("required") == Json::array({"bpm"}), "Original schema");
    check(f.calls == 0, "Discovery does not execute operations");
    auto effects = call(g, "list_factory_effects", {{"limit", 2}});
    check(effects.at("effects").size() == 2 && effects.at("nextOffset") == 2, "Simple offline call");
}
void grep(bool code) {
    Fixture f(code); cymcp::CallContext alice; alice.principal = "alice";
    auto page = invoke(f.gateway, "cy_tools_call", {{"name", "catalog.list_factory_effects"}, {"arguments", {{"limit", 50}}},
        {"grep", {{"text", "name"}, {"limit", 1}, {"context_lines", 1}, {"ignore_case", true}}}}, alice);
    check(page.at("matches").size() == 1, "One native match per page");
    check(page.at("matches")[0].contains("before") && page.at("matches")[0].contains("after"), "Grep context");
    const auto uri = page.at("resource").at("uri");
    Json query = {{"uri", uri}, {"text", "name"}, {"limit", 1}, {"context_lines", 1}, {"ignore_case", true}};
    int matches = 1;
    while (!page.at("complete").get<bool>()) {
        query["cursor"] = page.at("nextCursor");
        page = invoke(f.gateway, "cy_resources_grep", query, alice);
        matches += static_cast<int>(page.at("matches").size());
    }
    check(matches > 2, "Pagination uses retained result");
    cymcp::CallContext bob; bob.principal = "bob";
    rejects([&] { invoke(f.gateway, "cy_resources_read", {{"uri", uri}}, bob); });
    f.edits->store(true);
    auto mutation = invoke(f.gateway, "cy_tools_call", {{"name", "session.set_tempo"}, {"arguments", {{"bpm", 123}}},
        {"grep", {{"text", "tempo"}, {"limit", 1}, {"context_lines", 1}}}}, alice);
    invoke(f.gateway, "cy_resources_grep", {{"uri", mutation.at("resource").at("uri")}, {"text", "123"}}, alice);
    check(f.calls == 1, "Retained mutation never replayed");
    rejects([&] { invoke(f.gateway, "cy_tools_call", {{"name", "session.set_tempo"}, {"arguments", {{"bpm", 124}}}, {"grep", {{"text", ""}}}}, alice); });
    check(f.calls == 1, "Invalid grep rejected before mutation");
}
void documentation(bool code) {
    Fixture f(code);
    rejects([&] { invoke(f.gateway, "cy_tools_search", {{"view", "documentation"}}); });
    auto folder = std::filesystem::temp_directory_path() / ("cydaw-doc-" + cymcp::random_token());
    std::filesystem::create_directories(folder);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code e; std::filesystem::remove_all(path, e); } } cleanup{folder};
    auto file = folder / "guide.md";
    { std::ofstream out(file); out << "first immutable guide"; }
    AssistantGatewayOptions options; options.codeMode = code; options.gateway.page_size = 2;
    for (const auto* format : {"markdown", "cydoc", "html", "pdf", "openapi", "custom"}) {
        cymcp::DocumentationLink link; link.id = format; link.title = format;
        link.uri = std::string("cydaw://documentation/") + format;
        link.kind = std::string(format) == "markdown" ? "ai" : "app"; link.format = format;
        options.gateway.documentation.push_back(link);
    }
    options.documents.emplace("cydaw://documentation/markdown", file);
    AssistantGateway g(f.registry, options);
    { std::ofstream out(file); out << "later immutable guide"; }
    Json query = {{"view", "documentation"}}; std::size_t count = 0;
    do {
        auto page = invoke(g, "cy_tools_search", query);
        check(page.at("total_documents") == 6, "All configured formats indexed");
        count += page.at("documentation").size();
        if (!page.contains("nextCursor")) break;
        query["cursor"] = page.at("nextCursor");
    } while (true);
    check(count == 6, "Documentation pagination");
    check(invoke(g, "cy_tools_search", {{"view", "documentation"}, {"kind", "ai"}}).at("documentation")[0].at("readable") == true, "Explicit readable AI resource");
    auto text = invoke(g, "cy_resources_read", {{"uri", "cydaw://documentation/markdown"}}).dump();
    check(text.find("later immutable guide") != std::string::npos, "Deferred document read");
    { std::ofstream out(file); out << "third immutable guide"; }
    check(invoke(g, "cy_resources_read", {{"uri", "cydaw://documentation/markdown"}}).dump() == text, "Immutable resource snapshot");
    check(invoke(g, "cy_tools_search", {{"view", "documentation"}, {"query", "pdf"}}).at("documentation")[0].at("readable") == false, "Index does not fetch links");
}
void security(bool code) {
    Fixture f(code);
    rejects([&] { call(f.gateway, "set_tempo", {{"bpm", 123}}); });
    rejects([&] { call(f.gateway, "dj", {{"action", "status"}, {"show", true}}); });
    check(f.calls == 0, "Policy preserved through gateway"); f.edits->store(true);
    rejects([&] { call(f.gateway, "set_tempo", {{"bpm", "invalid"}}); });
    rejects([&] { call(f.gateway, "set_tempo", {{"bpm", 123}, {"unexpected", true}}); });
    check(f.calls == 0, "Input schemas remain authoritative");
    cymcp::CallContext cancelled; cancelled.cancellation.cancel();
    rejects([&] { call(f.gateway, "list_tracks", Json::object(), cancelled); });
    check(f.calls == 0, "Cancellation propagated");
    check(call(f.gateway, "set_tempo", {{"bpm", 123}}).at("tempo") == 123, "Edit gate still works");
}
void codeMode(bool code) {
    Fixture f(code);
    auto execute = [&](const std::string& source) { return invoke(f.gateway, "cy_tools_execute", {{"code", source}}); };
    if (!code) { rejects([&] { execute("return 1;"); }); return; }
    auto result = execute("const tracks=await tools.call('tracks.list_tracks',{}); const effects=await tools.call('catalog.list_factory_effects',{limit:2}); return {tracks:tracks.total,effects:effects.effects.map(e=>e.key)};");
    check(result.at("calls") == 2 && result.at("result").at("effects").size() == 2, "Embedded API chain");
    check(execute("return {node:typeof process, require:typeof require, fetch:typeof fetch};").at("result") == Json({{"node", "undefined"}, {"require", "undefined"}, {"fetch", "undefined"}}), "No implicit host runtime");
    rejects([&] { execute("await tools.call('session.set_tempo',{bpm:125});"); });
    f.edits->store(true);
    rejects([&] { execute("await tools.call('session.set_tempo',{bpm:125}); throw new Error('stop');"); });
    check(f.calls == 2, "Completed mutation not replayed after script error");
    check(execute("const p=await tools.call('catalog.list_factory_effects',{limit:5},{grep:{text:'name',limit:1,context_lines:1}}); return p.matches.length;").at("result") == 1, "Grep before VM transfer");
}
void parallel(bool code) {
    Fixture f(code); std::vector<std::future<void>> workers;
    for (int i=0; i<8; ++i) workers.push_back(std::async(std::launch::async, [&, i] {
        cymcp::CallContext c; c.principal = "worker-" + std::to_string(i);
        for (int j=0; j<5; ++j) {
            if (code) check(invoke(f.gateway,"cy_tools_execute",{{"code","return (await tools.call('tracks.list_tracks',{})).total;"}},c).at("result")==0,"Concurrent VM");
            else check(call(f.gateway,"list_tracks",Json::object(),c).at("total")==0,"Concurrent gateway");
        }
    }));
    for (auto& worker:workers) worker.get();
    check(f.calls==40,"Concurrent requests accounted for");
}
void insight(bool code) {
#if CYMCP_INSIGHT_ENABLED
    auto path=std::filesystem::temp_directory_path()/("cydaw-trace-"+cymcp::random_token()+".cytrace");
    { cyi::Session session; cyi::Config config; config.file=cymcp::path_utf8(path);
      std::string error; check(session.Start(config,error),"Start shared trace session");
      { CYMCP_INSIGHT_SCOPE("CyDaw/Test/SharedSession"); Fixture f(code); call(f.gateway,"dj",{{"action","status"}}); }
      session.Stop(); }
    struct Visitor:cyi::TraceVisitor {
        bool host{},sdk{};
        void Site(const cyi::SiteInfo& site) override {
            host|=site.name=="CyDaw/Test/SharedSession"; sdk|=site.name.find("Registry")!=std::string::npos;
            check(site.name.find("private")==std::string::npos,"Static trace labels");
        }
        void Event(const cyi::TraceEvent& event) override {
            check(event.payload.empty() && event.text.find("private")==std::string::npos,"No arguments or results in traces");
        }
    } visitor;
    cyi::TraceSummary summary; std::string error;
    check(cyi::ReadTrace(cymcp::path_utf8(path),visitor,summary,error,false),"Read capture"); std::filesystem::remove(path);
    check(visitor.host&&visitor.sdk&&summary.complete&&!summary.scope_errors,"Host and SDK share a valid session");
#else
    int evaluated=0; CYMCP_INSIGHT_SCOPE(++evaluated);
    check(evaluated==0,"Disabled trace arguments not evaluated"); (void)code;
#endif
}
}
int main(int argc,char** argv) {
    try {
        check(argc==2,"Provide test suite");
        const std::map<std::string,void(*)(bool)> suites{{"discovery",discovery},{"grep",grep},{"documentation",documentation},
            {"security",security},{"code",codeMode},{"parallel",parallel},{"insight",insight}};
        suites.at(argv[1])(false);
#if defined(CYMCP_HAS_CODE_MODE)
        suites.at(argv[1])(true);
#else
        auto r=makeAssistantRegistry(); AssistantGatewayOptions o; o.codeMode=true;
        rejects([&] { AssistantGateway unavailable(r,o); });
#endif
        std::cout<<argv[1]<<" passed\n"; return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
