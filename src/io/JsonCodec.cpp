#include "io/JsonCodec.hpp"
#include "solver/RoleSelection.hpp"
#include <nlohmann/json.hpp>
using json = nlohmann::json;

namespace {
Agent agent(const json& value, bool own) {
    Agent result{};
    result.kind = value.at("kind").get<int>();
    result.pos = value.at("pos").get<int>();
    if (value.contains("fuel") && !value.at("fuel").is_null()) result.fuel = value.at("fuel").get<int>();
    else if (own && result.kind == 0) throw std::invalid_argument("own Patrol fuel is missing");
    return result;
}
}

GameConfig JsonCodec::parseConfig(const std::string& text) {
    const auto input = json::parse(text);
    GameConfig c{};
    c.startsAt = input.value("startsAt", 0LL);
    c.daySeconds = input.at("daySeconds").get<std::vector<int>>();
    c.daySteps = input.at("daySteps").get<std::vector<int>>();
    c.map.height = input.at("map").at("height").get<int>();
    c.map.width = input.at("map").at("width").get<int>();
    c.map.cells = input.at("map").at("cells").get<std::vector<std::vector<int>>>();
    for (const auto& value : input.at("spots"))
        c.spots.push_back({value.at("brand").get<int>(), value.at("pos").get<int>(), value.at("stocks").get<int>()});
    c.initialAgentPositions = input.at("agents").get<std::vector<int>>();
    c.fuelLimit = input.at("fuelLimits").get<int>();
    c.players = input.at("players").get<int>();
    c.busyThreshold = input.at("busyThreshold").get<int>();
    c.jammedThreshold = input.at("jammedThreshold").get<int>();
    return c;
}

GameState JsonCodec::parseState(const std::string& text) {
    const auto input = json::parse(text);
    GameState s{};
    s.endsAt = input.value("endsAt", 0LL);
    s.day = input.at("day").get<int>();
    for (const auto& value : input.at("agents")) s.agents.push_back(agent(value, true));
    if (input.contains("others") && input.at("others").is_array()) for (const auto& value : input.at("others")) {
        OtherPlayer other{}; other.id = value.at("id").get<int>();
        for (const auto& item : value.at("agents")) other.agents.push_back(agent(item, false));
        s.others.push_back(std::move(other));
    }
    if (input.contains("traffics") && input.at("traffics").is_array()) for (const auto& value : input.at("traffics"))
        s.traffics.push_back({value.at("pos").get<int>(), value.at("status").get<int>()});
    return s;
}

std::string JsonCodec::agentTypes(const std::vector<int>& types) { return json(types).dump(); }
std::string JsonCodec::actions(const ActionPlan& actions) { return json(actions).dump(); }

std::string JsonCodec::roleSelection(const RoleSelectionReport& report) {
    auto scoreJson = [](const std::optional<OfficialScore>& score) -> json {
        if (!score) return nullptr;
        return {score->newGlobalBrands, score->dailyDistinctBrands, score->portions};
    };
    json evaluations = json::array();
    for (const auto& entry : report.evaluations)
        evaluations.push_back({{"candidate",entry.candidate},{"stage",roleStageName(entry.stage)},
            {"complete",entry.score.has_value()},{"predicted",scoreJson(entry.score)},
            {"budgetMs",entry.budgetMs},{"elapsedMs",entry.elapsedMs},
            {"measuredDays",entry.measuredDays},{"fallbackDays",entry.fallbackDays},
            {"reliable",entry.reliable}});
    const auto& selected = report.selected;
    return json{{"schemaVersion",1},{"masks",report.masks},{"evaluations",evaluations},
        {"selected",{{"candidate",selected.candidate},{"stage",roleStageName(selected.stage)},
            {"predicted",scoreJson(selected.score)},{"supplyGuard",selected.supplyGuard}}},
        {"elapsedMs",report.elapsedMs}}.dump(2);
}
