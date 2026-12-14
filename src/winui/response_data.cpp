#include "pch.h"
#include "response_data.h"

#include <charconv>
#include <cmath>
#include <stdexcept>

namespace bridge::ui {
namespace {
void requireField(bool ok) {
    if (!ok) throw std::runtime_error("Invalid measurement response");
}

template<typename T>
T number(std::string_view text) {
    T result{};
    const auto end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, result);
    requireField(ec == std::errc{} && ptr == end && std::isfinite(static_cast<double>(result)));
    return result;
}
} // namespace

ChainResponse parseResponse(const std::vector<std::string> &lines, unsigned rate) {
    requireField(lines.size() >= 12 && lines[9] == "freq_hz left_db right_db");
    const auto field = [&](size_t index, std::string_view prefix) {
        const std::string_view line = lines[index];
        requireField(line.starts_with(prefix));
        return line.substr(prefix.size());
    };
    ChainResponse data;
    data.rate = number<unsigned>(field(0, "sample_rate="));
    data.mode = field(1, "mode=");
    data.slots = number<unsigned>(field(2, "active_slots="));
    data.latency = number<unsigned>(field(3, "latency_frames="));
    data.peak = number<double>(field(4, "peak_db="));
    data.peakHz = number<double>(field(5, "peak_freq_hz="));
    data.minimum = number<double>(field(6, "min_db="));
    data.minHz = number<double>(field(7, "min_freq_hz="));
    data.maxDifference = number<double>(field(8, "max_lr_diff_db="));
    requireField(data.rate == rate && (data.mode == "active" || data.mode == "bypass" || data.mode == "passthrough") &&
                 data.minimum >= -120 && data.minimum <= data.peak && data.peak < 6200);
    for (size_t i = 10; i < lines.size(); ++i) {
        const std::string_view line = lines[i];
        const auto a = line.find(' ');
        const auto b = line.find(' ', a == line.npos ? a : a + 1);
        requireField(b != line.npos);
        ResponsePoint point{number<double>(line.substr(0, a)), number<double>(line.substr(a + 1, b - a - 1)),
                            number<double>(line.substr(b + 1))};
        requireField(point.hz >= 20 && point.hz <= 20000 && (data.points.empty() || data.points.back().hz < point.hz)
                     && point.left >= -120 && point.left < 6200 && point.right >= -120 && point.right < 6200);
        data.points.push_back(point);
    }
    requireField(data.points.front().hz == 20 && data.points.back().hz == 20000);
    return data;
}
} // namespace bridge::ui
