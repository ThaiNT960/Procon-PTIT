#include "map/Map.hpp"
#include <stdexcept>

Map::Map(int height, int width, const std::vector<std::vector<int>>& cells)
    : height(height), width(width), cells(cells) {
    if (height <= 0 || width <= 0 || height > 32 || width > 32 ||
        cells.size() != static_cast<size_t>(height))
        throw std::invalid_argument("invalid map dimensions");
    for (const auto& row : cells) {
        if (row.size() != static_cast<size_t>(width))
            throw std::invalid_argument("invalid map row width");
        for (int terrain : row)
            if (terrain < 0 || terrain > 3)
                throw std::invalid_argument("invalid terrain");
    }
}

bool Map::isInside(int x, int y) const {
    return x >= 0 && x < width && y >= 0 && y < height;
}

bool Map::isInside(Position pos) const {
    return isInside(pos.x, pos.y);
}

bool Map::canMove(int x, int y) const {
    if (!isInside(x, y)) return false;
    // Địa hình 3 là ao hồ (lake/pond), theo đề bài không thể di chuyển vào.
    return cells[y][x] != 3;
}

bool Map::canMove(Position pos) const {
    return canMove(pos.x, pos.y);
}

int Map::getCell(int x, int y) const {
    if (!isInside(x, y)) return -1;
    return cells[y][x];
}

int Map::getCell(Position pos) const {
    return getCell(pos.x, pos.y);
}

int Map::getHeight() const {
    return height;
}

int Map::getWidth() const {
    return width;
}

Position Map::posToCoordinate(int pos) const {
    if (width == 0) return {0, 0};
    return {pos % width, pos / width};
}

int Map::coordinateToPos(Position position) const {
    return position.y * width + position.x;
}

Position Map::nextPosition(Position current, int direction) const {
    // 6 hướng trên lưới lục giác (0: trên-trái, 1: trên-phải, 2: phải, 3: dưới-phải, 4: dưới-trái, 5: trái)
    // Offset phụ thuộc vào hàng y là chẵn hay lẻ (hàng chẵn lệch sang phải - even-r)
    static const int dx_even[6] = { 0,  1, 1,  1,  0, -1};
    static const int dy_even[6] = {-1, -1, 0,  1,  1,  0};

    static const int dx_odd[6]  = {-1,  0, 1,  0, -1, -1};
    static const int dy_odd[6]  = {-1, -1, 0,  1,  1,  0};
    if (direction < 0 || direction >= 6) {
        return current;
    }

    bool isOdd = (current.y % 2 != 0);
    int nx = current.x + (isOdd ? dx_odd[direction] : dx_even[direction]);
    int ny = current.y + (isOdd ? dy_odd[direction] : dy_even[direction]);

    return {nx, ny};
}

bool Map::isValidCell(int cell) const {
    return cell >= 0 && cell < width * height;
}

int Map::neighbor(int cell, int direction) const {
    if (!isValidCell(cell) || direction < 0 || direction > 5) return -1;
    auto next = nextPosition(posToCoordinate(cell), direction);
    return canMove(next) ? coordinateToPos(next) : -1;
}

std::vector<int> Map::trafficStatuses(const std::vector<Traffic>& traffic) const {
    std::vector<int> result(width * height, 0);
    std::vector<bool> seen(result.size(), false);
    for (const auto& entry : traffic) {
        if (!isValidCell(entry.pos) || entry.status < 0 || entry.status > 2 || seen[entry.pos])
            throw std::invalid_argument("invalid or duplicate traffic entry");
        result[entry.pos] = entry.status;
        seen[entry.pos] = true;
    }
    return result;
}

MovementCost Map::movementCost(int source, int kind, const std::vector<int>& traffic) const {
    if (!isValidCell(source) || !canMove(posToCoordinate(source)) || (kind != 0 && kind != 1))
        throw std::invalid_argument("invalid movement source or agent kind");
    const int terrain = getCell(posToCoordinate(source));
    const int status = source < static_cast<int>(traffic.size()) ? traffic[source] : 0;
    if (status < 0 || status > 2) throw std::invalid_argument("invalid traffic status");
    const int roadSteps[] = {1, 2, 4};
    return {terrain == 0 ? 2 : terrain == 2 ? 3 : roadSteps[status],
            kind == 1 ? 0 : terrain == 0 ? 1 : 2};
}
