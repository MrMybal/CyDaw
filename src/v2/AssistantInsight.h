#pragma once

#include <cymcp/insight.hpp>
#if CYMCP_INSIGHT_ENABLED
#include <CyInsightLib/CyInsight.hpp>
#endif
#include <cstdlib>

namespace cydaw::v2 {
// One application-owned session, created before producers and destroyed after
// their workers. No dynamic arguments, scripts, URIs or results enter traces.
class AssistantInsight {
public:
    AssistantInsight()
    {
#if CYMCP_INSIGHT_ENABLED
        const auto* path = std::getenv("CYDAW_TRACE_FILE");
        if (path && *path) {
            cyi::Config config;
            config.file = path; // CyInsightLib accepts UTF-8 paths on every platform.
            std::string error;
            if (!session_.Start(config, error))
                std::fputs("CyDaw: trace capture unavailable\n", stderr);
        }
#endif
        CYMCP_INSIGHT_THREAD_NAME("CyDaw/Main");
    }
private:
#if CYMCP_INSIGHT_ENABLED
    cyi::Session session_;
#endif
};
} // namespace cydaw::v2
