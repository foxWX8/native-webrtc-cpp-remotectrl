#pragma once

#include "core/Logger.h"
#include "services/SettingsService.h"

#include <nlohmann/json.hpp>

#include <string>

namespace remote::services {

class DiagnosticsService final
{
public:
    DiagnosticsService(
        const remote::core::Logger &logger,
        const SettingsService &settings);

    nlohmann::json buildRedactedReport(
        const nlohmann::json &sessionSummary,
        const nlohmann::json &statsSummary) const;

    std::string exportReportToDisk(
        const nlohmann::json &sessionSummary,
        const nlohmann::json &statsSummary) const;

private:
    const remote::core::Logger &logger_;
    const SettingsService &settings_;
};

} // namespace remote::services
