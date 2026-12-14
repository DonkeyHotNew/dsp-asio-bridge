#pragma once

#include <string>
#include <vector>

namespace bridge::ui {
struct ResponsePoint {
    double hz{}, left{}, right{};
};
struct ChainResponse {
    std::string mode;
    unsigned rate{}, slots{}, latency{};
    double peak{}, peakHz{}, minimum{}, minHz{}, maxDifference{};
    std::vector<ResponsePoint> points;
};
ChainResponse parseResponse(const std::vector<std::string> &lines, unsigned rate);
} // namespace bridge::ui
