#include "io/JsonReader.hpp"
#include "io/JsonCodec.hpp"
#include <iostream>
#include <nlohmann/json.hpp>
using json = nlohmann::json;

GameConfig JsonReader::readGameConfig() {
    json input; std::cin >> input;
    return JsonCodec::parseConfig(input.dump());
}
GameState JsonReader::readGameState() {
    json input; std::cin >> input;
    return JsonCodec::parseState(input.dump());
}
