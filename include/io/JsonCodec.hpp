#pragma once
#include <string>
#include "GameState.hpp"
#include "model/GameConfig.hpp"
#include "model/Route.hpp"

struct RoleSelectionReport;

namespace JsonCodec {
GameConfig parseConfig(const std::string& json);
GameState parseState(const std::string& json);
std::string agentTypes(const std::vector<int>& types);
std::string actions(const ActionPlan& actions);
// Chỉ dùng cho file chẩn đoán telemetry; không phải payload gửi qua mạng của assignment/actions.
std::string roleSelection(const RoleSelectionReport& report);
}
