#include "pch.h"
#include "controller_strings.h"
#include "ResponseWindow.xaml.h"
#include <winrt/Microsoft.UI.Xaml.Shapes.h>
#include <winrt/Microsoft.UI.Xaml.Documents.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace winrt::DspAsioBridge::implementation {
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using Windows::Foundation::Point;
namespace {
constexpr double left = 48., right = 16., top = 14., bottom = 30.;
Visibility visible(bool value) { return value ? Visibility::Visible : Visibility::Collapsed; }
Media::SolidColorBrush color(unsigned argb) {
    return Media::SolidColorBrush(Windows::UI::Color{static_cast<uint8_t>(argb >> 24), static_cast<uint8_t>(argb >> 16),
                                                    static_cast<uint8_t>(argb >> 8), static_cast<uint8_t>(argb)});
}
std::wstring decimal(double value, int precision, bool trim = false) {
    auto text = std::format(L"{:.{}f}", std::abs(value), precision);
    if (trim && text.find(L'.') != text.npos) {
        text.erase(text.find_last_not_of(L'0') + 1);
        if (text.back() == L'.') text.pop_back();
    }
    std::replace(text.begin(), text.end(), L'.', bridge::i18n::decimalSeparator());
    return value < 0 && text.find_first_of(L"123456789") != text.npos ? L"−" + text : text;
}
std::wstring frequency(double hz, bool detail) {
    return hz >= 1000 ? decimal(hz / 1000, detail ? 2 : 1, true) + bridge::i18n::text(L"MessageKHz") :
                        decimal(hz, detail && hz < 100 ? 1 : 0, true) + bridge::i18n::text(L"MessageHz");
}
void linePosition(const Shapes::Line &line, double x1, double y1, double x2, double y2) {
    line.X1(x1); line.Y1(y1); line.X2(x2); line.Y2(y2);
}
}

void ResponseWindow::styleSegments() {
    const bool light = Layout().ActualTheme() == ElementTheme::Light;
    const auto style = [light](const Button &button, bool active) {
        button.Background(color(active ? (light ? 0x1f0067c0u : 0x2960cdffu) : 0u));
        button.BorderBrush(color(active ? (light ? 0x730067c0u : 0x7360cdffu) : 0u));
    };
    style(Mono(), !stereo_);
    style(Stereo(), stereo_);
    style(AutoScale(), !fixed_);
    style(FixedScale(), fixed_);
    Legend().Visibility(visible(stereo_));
}

double ResponseWindow::plotY(double db, double height) const {
    return top + (upper_ - db) / (upper_ - lower_) * height;
}

void ResponseWindow::draw() {
    const auto axes = Axes().Children();
    axes.Clear();
    if (!data_) {
        Traces().Visibility(Visibility::Collapsed);
        Summary().Text(running_ || !timer_ ? bridge::i18n::text(L"MessageMeasuringFrequencyResponse") : bridge::i18n::text(L"MessageCouldNotMeasureTheChainSFrequency"));
        Details().Text(L"");
        showCursor();
        return;
    }
    const auto &data = *data_;
    Summary().Text(data.mode == "bypass" ? bridge::i18n::text(L"MessageGlobalBypassFlatAt000DB") :
                   data.mode == "passthrough" ? bridge::i18n::text(L"MessageEmptyChainFlatAt000DB") :
                   bridge::i18n::text(L"MessagePeak") + decimal(data.peak, 2) + bridge::i18n::text(L"MessageDBAt") + frequency(data.peakHz, false) +
                   bridge::i18n::text(L"MessageMin") + decimal(data.minimum, 2) + bridge::i18n::text(L"MessageDBAt") + frequency(data.minHz, false));
    auto details = bridge::i18n::text(L"MessageActivePlugIns") + std::to_wstring(data.slots) + L" · " + frequency(data.rate, false);
    if (data.latency) details += bridge::i18n::text(L"MessageLatency") + std::to_wstring(data.latency) + bridge::i18n::text(L"MessageFrames");
    Details().Text(details);
    const double width = Plot().ActualWidth() - left - right;
    const double height = Plot().ActualHeight() - top - bottom;
    if (width <= 0 || height <= 0) return;
    auto low = std::min(0., data.minimum), high = std::max(0., data.peak);
    for (const auto &p : data.points) {
        low = std::min({low, p.left, p.right});
        high = std::max({high, p.left, p.right});
    }
    int step = 4;
    lower_ = -12;
    upper_ = 12;
    if (!fixed_) {
        const auto intervals = [&](int spacing) {
            return std::ceil((high + 1) / spacing) - std::floor((low - 1) / spacing);
        };
        for (const int candidate : {2, 4, 6, 10, 12, 20}) {
            step = candidate;
            if (intervals(step) <= 10) break;
        }
        // Extremely large positive gains can exceed ten intervals even at 20 dB.
        while (intervals(step) > 10) step *= 2;
        lower_ = step * std::floor((low - 1) / step);
        upper_ = step * std::ceil((high + 1) / step);
    }
    const auto x = [width](double hz) { return left + std::log10(hz / 20.) / 3. * width; };
    const bool light = Layout().ActualTheme() == ElementTheme::Light;
    const auto grid = color(light ? 0x16000000 : 0x10ffffff);
    const auto zero = color(light ? 0x47000000 : 0x47ffffff);
    const auto ink = color(light ? 0xff535960 : 0xffa5abb2);
    const auto zeroInk = color(light ? 0xff33383d : 0xffcfd4da);
    const auto gridLine = [&](double x1, double y1, double x2, double y2, bool origin = false) {
        Shapes::Line line;
        linePosition(line, x1, y1, x2, y2);
        line.Stroke(origin ? zero : grid);
        line.StrokeThickness(origin ? 1.2 : 1.);
        axes.Append(line);
    };
    const auto label = [&](std::wstring const &text, double atX, double atY, bool end, bool origin = false) {
        TextBlock block;
        block.Text(text);
        block.FontFamily(Media::FontFamily(L"Segoe UI Variable Text"));
        block.FontSize(12);
        Documents::Typography::SetNumeralAlignment(block, FontNumeralAlignment::Tabular);
        block.Foreground(origin ? zeroInk : ink);
        block.Measure({100, 40});
        const auto size = block.DesiredSize();
        Canvas::SetLeft(block, atX - size.Width * (end ? 1 : 0.5));
        Canvas::SetTop(block, atY - size.Height / 2.);
        axes.Append(block);
    };
    for (const int hz : {20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000}) {
        gridLine(x(hz), top, x(hz), top + height);
        label(hz < 1000 ? std::to_wstring(hz) : std::to_wstring(hz / 1000) + L"k", x(hz), top + height + 15, false);
    }
    for (int db = static_cast<int>(std::ceil(lower_ / step)) * step; db <= upper_; db += step) {
        const auto y = plotY(db, height);
        gridLine(left, y, left + width, y, db == 0);
        label((db > 0 ? L"+" : L"") + decimal(db, 0), left - 8, y, true, db == 0);
    }
    Media::RectangleGeometry clip;
    clip.Rect({static_cast<float>(left - 1), static_cast<float>(top), static_cast<float>(width + 2), static_cast<float>(height)});
    Traces().Clip(clip);
    Media::PointCollection l, r, fill;
    const auto y0 = static_cast<float>(plotY(0, height));
    fill.Append({static_cast<float>(left), y0});
    for (const auto &p : data.points) {
        const auto px = static_cast<float>(x(p.hz));
        Point lp{px, static_cast<float>(plotY(p.left, height))};
        l.Append(lp);
        if (stereo_) r.Append({px, static_cast<float>(plotY(p.right, height))});
        else fill.Append(lp);
    }
    fill.Append({static_cast<float>(left + width), y0});
    LeftTrace().Points(l);
    RightTrace().Points(r);
    Area().Points(fill);
    Area().Visibility(visible(!stereo_));
    RightTrace().Visibility(visible(stereo_));
    Traces().Visibility(Visibility::Visible);
    VerticalGuide().Stroke(zero);
    HorizontalGuide().Stroke(zero);
    showCursor();
}

void ResponseWindow::showCursor() {
    const double width = Plot().ActualWidth() - left - right;
    const double edge = Plot().ActualHeight() - bottom;
    const bool inside = data_ && pointer_ && width > 0 && pointer_->X >= left && pointer_->X <= left + width &&
                        pointer_->Y >= top && pointer_->Y <= edge;
    CursorLines().Visibility(visible(inside));
    Pill().Visibility(visible(inside));
    if (!inside) return;
    const double px = pointer_->X;
    const auto hz = std::clamp(20. * std::pow(1000., (px - left) / width), 20., 20000.);
    const auto &points = data_->points;
    const auto upper = std::lower_bound(points.begin() + 1, points.end(), hz,
        [](const auto &point, double freq) { return point.hz < freq; });
    const auto &a = *(upper - 1), &b = *upper;
    const auto t = std::log(hz / a.hz) / std::log(b.hz / a.hz);
    const auto l = std::lerp(a.left, b.left, t), r = std::lerp(a.right, b.right, t);
    const auto y = plotY(l, edge - top);
    linePosition(VerticalGuide(), px, top, px, edge);
    linePosition(HorizontalGuide(), left, y, left + width, y);
    HorizontalGuide().Visibility(visible(y >= top && y <= edge));
    const auto dot = [&](const Shapes::Ellipse &marker, double db, bool shown) {
        const auto py = plotY(db, edge - top);
        marker.Visibility(visible(shown && py >= top && py <= edge));
        Canvas::SetLeft(marker, px - 4); Canvas::SetTop(marker, py - 4);
    };
    dot(LeftDot(), l, true);
    dot(RightDot(), r, stereo_);
    Pill().HorizontalAlignment(px > left + width * 2 / 3 ? HorizontalAlignment::Left : HorizontalAlignment::Right);
    Readout().Text(frequency(hz, true) + (stereo_ ? L" · L " : L" · ") + decimal(l, 2) + bridge::i18n::text(L"MessageDB") +
                   (stereo_ ? L" · R " + decimal(r, 2) + bridge::i18n::text(L"MessageDB") : L""));
}
} // namespace winrt::DspAsioBridge::implementation
