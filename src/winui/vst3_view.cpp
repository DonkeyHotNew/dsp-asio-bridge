#include "pch.h"
#include "ResponseWindow.xaml.h"
#include "controller_strings.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Documents.h>

#include <algorithm>
#include <memory>
#include <utility>

namespace winrt::DspAsioBridge::implementation {
namespace {
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using Automation::AutomationProperties;
using bridge::ui::DeviceTask;
namespace vst3 = bridge::vst3;
namespace fs = std::filesystem;
using ShellString = std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)>;

std::optional<fs::path> pickPlugin(HWND owner, bool folder) {
    auto dialog = winrt::create_instance<IFileOpenDialog>(CLSID_FileOpenDialog);
    FILEOPENDIALOGOPTIONS options{};
    winrt::check_hresult(dialog->GetOptions(&options));
    winrt::check_hresult(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                                          (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST)));
    winrt::check_hresult(dialog->SetTitle(folder ? bridge::i18n::text(L"MessageSelectAVST3PlugInFolder") : bridge::i18n::text(L"MessageSelectAPlugInFile")));
    if (!folder) {
        const COMDLG_FILTERSPEC filter{bridge::i18n::text(L"MessageVST3PlugInsVst3"), L"*.vst3"};
        winrt::check_hresult(dialog->SetFileTypes(1, &filter));
    }
    PWSTR rawPath{};
    const auto commonFolder = SHGetKnownFolderPath(FOLDERID_ProgramFilesCommon, 0, nullptr, &rawPath);
    const ShellString common(rawPath, CoTaskMemFree);
    if (SUCCEEDED(commonFolder)) {
        const auto path = fs::path(common.get()) / L"VST3";
        winrt::com_ptr<IShellItem> directory;
        if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, __uuidof(IShellItem), directory.put_void()))) {
            dialog->SetDefaultFolder(directory.get());
        }
    }
    const auto result = dialog->Show(owner);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        return {};
    }
    winrt::check_hresult(result);
    winrt::com_ptr<IShellItem> item;
    winrt::check_hresult(dialog->GetResult(item.put()));
    rawPath = nullptr;
    winrt::check_hresult(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath));
    const ShellString selected(rawPath, CoTaskMemFree);
    return fs::path(selected.get());
}

Button slotButton(const wchar_t *name, const wchar_t *glyph, const wchar_t *id, bool enabled) {
    FontIcon icon;
    icon.FontFamily(Media::FontFamily(L"Segoe Fluent Icons"));
    icon.Glyph(glyph);
    icon.FontSize(12);
    Button button;
    button.Width(32);
    button.Height(32);
    button.Padding(Thickness{0});
    button.Content(icon);
    button.IsEnabled(enabled);
    AutomationProperties::SetName(button, name);
    AutomationProperties::SetAutomationId(button, id);
    ToolTipService::SetToolTip(button, winrt::box_value(winrt::hstring{name}));
    return button;
}
} // namespace

void MainWindow::initializeVst3() {
    try {
        auto [chain, migration] = vst3::load(vst3::settingsPath());
        vst3Chain_ = std::move(chain);
        vst3Migration_ = std::move(migration);
    } catch (const std::exception &) {
        vst3Issue_ = bridge::i18n::text(L"MessageCouldNotReadVst3Ini");
        EmptyVst3Hint().Visibility(Visibility::Collapsed);
    }
    GlobalBypassSwitch().Toggled([this](auto const &, auto const &) { toggleGlobalBypass(); });
    updatingVst3Ui_ = true;
    GlobalBypassSwitch().IsOn(vst3Chain_ && vst3Chain_->bypass);
    updatingVst3Ui_ = false;
    const auto choosePlugin = [this](bool folder) {
        DispatcherQueue().TryEnqueue([weak = get_weak(), folder] {
            if (const auto window = weak.get()) {
                window->addVst3(folder);
            }
        });
    };
    AddVst3File().Click([choosePlugin](auto const &, auto const &) { choosePlugin(false); });
    AddVst3Bundle().Click([choosePlugin](auto const &, auto const &) { choosePlugin(true); });
    ClearVst3Button().Click([this](auto const &, auto const &) { clearVst3(); });
    CleanLegacyVst3Button().Click([this](auto const &, auto const &) {
        if (editingVst3_) {
            saveVst3(*vst3Chain_);
        }
    });
    ResponseButton().Click([this](auto const &, auto const &) { openResponse(); });
    GlobalBypassSwitch().IsEnabled(vst3Chain_.has_value());
    refreshVst3Migration();
    updateVst3Controls();
    refreshVst3Status();
}

void MainWindow::updateVst3Controls() {
    const auto task = devices_.task();
    const bool editable = vst3Chain_ && task != DeviceTask::Streaming && task != DeviceTask::Calibrating &&
                          task != DeviceTask::Stopping && !devices_.offlineEditorOpen();
    if (editingVst3_ != editable) {
        editingVst3_ = editable;
        refreshVst3Slots();
        refreshVst3Status();
    }
    AddVst3Button().IsEnabled(editable);
    ClearVst3Button().IsEnabled(editable && vst3Chain_->size() != 0);
    CleanLegacyVst3Button().IsEnabled(editable);
    for (size_t index = 0; index < vst3EditorButtons_.size(); ++index) {
        const auto &slot = vst3Chain_->slots[index];
        const bool canOpen = task == DeviceTask::Idle || (task == DeviceTask::Streaming && slot.enabled);
        const auto available = canOpen && devices_.hasEditor(slot.path);
        if (vst3EditorButtons_[index].IsEnabled() != available) {
            vst3EditorButtons_[index].IsEnabled(available);
        }
    }
}

void MainWindow::reloadVst3State() {
    if (!vst3Chain_) {
        return;
    }
    try {
        const auto settings = vst3::settingsPath();
        std::error_code error;
        const auto stamped = fs::last_write_time(settings, error);
        if (error || vst3WriteTime_ == stamped) {
            return;
        }
        auto [chain, migration] = vst3::load(settings);
        vst3WriteTime_ = stamped;
        const auto changed = !std::ranges::equal(vst3Chain_->slots, chain.slots, [](const auto &left, const auto &right) {
            return left.path == right.path && left.enabled == right.enabled;
        });
        vst3Chain_ = std::move(chain);
        vst3Migration_ = std::move(migration);
        if (GlobalBypassSwitch().IsOn() != vst3Chain_->bypass) {
            updatingVst3Ui_ = true;
            GlobalBypassSwitch().IsOn(vst3Chain_->bypass);
            updatingVst3Ui_ = false;
        }
        if (changed) {
            refreshVst3Slots();
        }
        refreshVst3Migration();
    } catch (const std::exception &) {
        // Keep the displayed chain if the file cannot be read, and retry at the next update.
    }
}

void MainWindow::refreshVst3Migration() {
    ResponseButton().IsEnabled(vst3Chain_ && !vst3Migration_.blocksStart(vst3Chain_->bypass));
    const auto &names = vst3Migration_.discardedDlls;
    std::wstring message;
    for (const auto &name : names) {
        if (!message.empty()) {
            message += L", ";
        }
        message += name;
    }
    LegacyVst3Names().Text(message);
    LegacyVst3Warning().IsOpen(!names.empty());
    LegacyVst3Warning().Visibility(names.empty() ? Visibility::Collapsed : Visibility::Visible);
}

bool MainWindow::canStartVst3() {
    try {
        auto loaded = vst3::load(vst3::settingsPath());
        const bool blocked = loaded.migration.blocksStart(loaded.chain.bypass);
        vst3Migration_ = std::move(loaded.migration);
        refreshVst3Migration();
        if (blocked) {
            deviceIssue_ = DeviceIssue::LegacyVst2Enabled;
            return false;
        }
        return true;
    } catch (const std::exception &) {
        deviceIssue_ = bridge::i18n::text(L"MessageCouldNotReadVst3Ini");
        return false;
    }
}

void MainWindow::refreshVst3Slots() {
    const auto list = Vst3SlotsListView();
    auto items = list.Items();
    items.Clear();
    vst3EditorButtons_.clear();
    const auto count = vst3Chain_->size();
    list.Visibility(count ? Visibility::Visible : Visibility::Collapsed);
    EmptyVst3Hint().Visibility(count ? Visibility::Collapsed : Visibility::Visible);
    ClearVst3Button().IsEnabled(editingVst3_ && count != 0);
    const auto resources = Vst3Body().Resources();
    const auto secondary = resources.Lookup(winrt::box_value(L"Vst3SecondaryText")).as<Style>();
    const auto cardStyle = resources.Lookup(winrt::box_value(L"Vst3SlotCard")).as<Style>();
    for (size_t index = 0; index < count; ++index) {
        const auto &slot = vst3Chain_->slots[index];
        devices_.detectEditor(slot.path);
        Grid row;
        row.MinHeight(32);
        row.ColumnSpacing(10);
        for (const auto width : {GridLength{26, GridUnitType::Pixel}, GridLength{1, GridUnitType::Auto},
                                 GridLength{1, GridUnitType::Star}, GridLength{1, GridUnitType::Auto}}) {
            ColumnDefinition column;
            column.Width(width);
            row.ColumnDefinitions().Append(column);
        }
        TextBlock number;
        number.Style(secondary);
        number.VerticalAlignment(VerticalAlignment::Center);
        number.FontFamily(Media::FontFamily(L"Segoe UI Variable Text"));
        number.FontSize(14);
        Documents::Typography::SetNumeralAlignment(number, FontNumeralAlignment::Tabular);
        AutomationProperties::SetAutomationId(number, L"Vst3SlotNumber");
        number.Text((index < 9 ? L"0" : L"") + std::to_wstring(index + 1));

        CheckBox enabled;
        enabled.MinWidth(20);
        enabled.Width(20);
        enabled.MinHeight(32);
        enabled.Height(32);
        enabled.Padding(Thickness{0});
        enabled.Margin(Thickness{0});
        enabled.VerticalAlignment(VerticalAlignment::Center);
        enabled.VerticalContentAlignment(VerticalAlignment::Center);
        enabled.IsChecked(winrt::box_value(slot.enabled).as<Windows::Foundation::IReference<bool>>());
        enabled.IsEnabled(editingVst3_);
        AutomationProperties::SetName(enabled, bridge::i18n::text(L"MessageEnable") + slot.path.filename().wstring());
        AutomationProperties::SetAutomationId(enabled, L"Vst3SlotEnabled");
        const auto setEnabled = [this, index](const Windows::Foundation::IInspectable &control, const RoutedEventArgs &) {
            if (editingVst3_ && index < vst3Chain_->size()) {
                auto next = *vst3Chain_;
                next.slots[index].enabled = control.as<CheckBox>().IsChecked().Value();
                saveVst3(std::move(next));
            }
        };
        enabled.Checked(setEnabled);
        enabled.Unchecked(setEnabled);

        Grid plugin;
        plugin.ColumnSpacing(8);
        plugin.VerticalAlignment(VerticalAlignment::Center);
        ColumnDefinition nameColumn;
        nameColumn.Width({1, GridUnitType::Auto});
        nameColumn.MaxWidth(176);
        ColumnDefinition pathColumn;
        pathColumn.Width({1, GridUnitType::Star});
        plugin.ColumnDefinitions().Append(nameColumn);
        plugin.ColumnDefinitions().Append(pathColumn);
        TextBlock name;
        name.Text(slot.path.stem().native());
        name.VerticalAlignment(VerticalAlignment::Center);
        name.FontWeight(Windows::UI::Text::FontWeight{600});
        name.TextTrimming(TextTrimming::CharacterEllipsis);
        TextBlock path;
        path.Style(secondary);
        path.Text(slot.path.native());
        path.TextTrimming(TextTrimming::CharacterEllipsis);
        ToolTipService::SetToolTip(plugin, winrt::box_value(path.Text()));
        Grid::SetColumn(path, 1);
        plugin.Children().Append(name);
        plugin.Children().Append(path);

        StackPanel actions;
        actions.Orientation(Orientation::Horizontal);
        actions.VerticalAlignment(VerticalAlignment::Center);
        actions.Spacing(6);
        const auto editorName = bridge::i18n::text(L"MessageOpenEditorFor") + slot.path.stem().wstring();
        const auto task = devices_.task();
        const bool canOpen = task == DeviceTask::Idle || (task == DeviceTask::Streaming && slot.enabled);
        auto editor = slotButton(editorName.c_str(), L"\uE8A7", L"Vst3OpenEditor",
                                 canOpen && devices_.hasEditor(slot.path));
        editor.Click([this, index](auto const &, auto const &) {
            vst3Issue_ = devices_.openEditor(index, hwnd_) ? L"" : bridge::i18n::text(L"MessageTheVST3EditorIsCurrentlyUnavailable");
            reloadVst3State();
            updateVst3Controls();
            refreshVst3Status();
        });
        auto up = slotButton(bridge::i18n::text(L"MessageMoveUp"), L"\uE70E", L"Vst3MoveUp", editingVst3_ && index > 0);
        auto down = slotButton(bridge::i18n::text(L"MessageMoveDown"), L"\uE70D", L"Vst3MoveDown", editingVst3_ && index + 1 < count);
        auto remove = slotButton(bridge::i18n::text(L"MessageRemovePlugIn"), L"\uE74D", L"Vst3Remove", editingVst3_);
        const auto moveSlot = [this, index](size_t destination) {
            if (editingVst3_ && index < vst3Chain_->size() && destination < vst3Chain_->size()) {
                auto next = *vst3Chain_;
                std::swap(next.slots[index], next.slots[destination]);
                saveVst3(std::move(next));
            }
        };
        up.Click([moveSlot, index](auto const &, auto const &) {
            if (index > 0) {
                moveSlot(index - 1);
            }
        });
        down.Click([moveSlot, index](auto const &, auto const &) { moveSlot(index + 1); });
        remove.Click([this, index](auto const &, auto const &) {
            if (editingVst3_ && index < vst3Chain_->size()) {
                auto next = *vst3Chain_;
                next.slots.erase(next.slots.begin() + static_cast<std::ptrdiff_t>(index));
                saveVst3(std::move(next));
            }
        });
        vst3EditorButtons_.push_back(editor);
        actions.Children().Append(editor);
        actions.Children().Append(up);
        actions.Children().Append(down);
        actions.Children().Append(remove);
        Grid::SetColumn(enabled, 1);
        Grid::SetColumn(plugin, 2);
        Grid::SetColumn(actions, 3);
        row.Children().Append(number);
        row.Children().Append(enabled);
        row.Children().Append(plugin);
        row.Children().Append(actions);
        Border card;
        card.Style(cardStyle);
        card.Child(row);
        items.Append(card);
    }
}

void MainWindow::refreshVst3Status() {
    auto message = vst3Issue_.empty() ? devices_.editorIssue() : vst3Issue_;
    if (message.empty() && vst3Chain_) {
        size_t enabled = 0;
        for (const auto &slot : vst3Chain_->slots) {
            if (slot.enabled) {
                ++enabled;
                if (!vst3::isPluginAvailable(slot.path)) {
                    message = bridge::i18n::text(L"MessagePlugInUnavailable") + slot.path.native();
                    break;
                }
            }
        }
        if (message.empty()) {
            const auto mode = enabled == 0 ? bridge::i18n::text(L"MessagePassthrough") :
                              vst3Chain_->bypass ? bridge::i18n::text(L"MessageGlobalBypassEnabled") : bridge::i18n::text(L"MessageProcessingThroughXT");
            message = bridge::i18n::text(L"MessageActivePlugIns") + std::to_wstring(enabled) + L" · " + mode;
        }
    }
    Vst3Status().Text(message);
    ToolTipService::SetToolTip(Vst3Status(), winrt::box_value(winrt::hstring{message}));
}

bool MainWindow::saveVst3(vst3::Chain chain) {
    try {
        vst3::save(vst3::settingsPath(), chain);
        vst3Chain_ = std::move(chain);
        vst3Migration_ = {};
        vst3Issue_.clear();
        if (std::holds_alternative<DeviceIssue>(deviceIssue_)) {
            deviceIssue_ = std::wstring{};
            updateDeviceControls();
        }
        refreshVst3Migration();
        if (editingVst3_) {
            refreshVst3Slots();
        }
        refreshVst3Status();
        return true;
    } catch (const std::exception &) {
        vst3Issue_ = bridge::i18n::text(L"MessageCouldNotSaveVst3Ini");
        if (editingVst3_) {
            refreshVst3Slots();
        }
        refreshVst3Status();
        return false;
    }
}

void MainWindow::toggleGlobalBypass() {
    if (updatingVst3Ui_ || !vst3Chain_ || GlobalBypassSwitch().IsOn() == vst3Chain_->bypass) {
        return;
    }
    const auto bypass = GlobalBypassSwitch().IsOn();
    try {
        if (devices_.task() == DeviceTask::Streaming && vst3Migration_.blocksStart(bypass)) {
            vst3Issue_ = bridge::i18n::text(L"LegacyVst2Message");
        } else {
            vst3::saveBypass(vst3::settingsPath(), bypass);
            vst3Chain_->bypass = bypass;
            if (vst3Migration_.discardedDlls.empty()) {
                vst3Migration_.hasLegacyCrossfeed = false;
            }
            vst3Issue_.clear();
            devices_.setGlobalBypass(bypass);
        }
    } catch (const std::exception &) {
        vst3Issue_ = bridge::i18n::text(L"MessageCouldNotSaveVst3Ini");
    }
    if (vst3Chain_->bypass != bypass) {
        updatingVst3Ui_ = true;
        GlobalBypassSwitch().IsOn(vst3Chain_->bypass);
        updatingVst3Ui_ = false;
    }
    refreshVst3Migration();
    refreshVst3Status();
}

void MainWindow::addVst3(bool folder) {
    try {
        auto path = pickPlugin(reinterpret_cast<HWND>(hwnd_), folder);
        if (!path || !editingVst3_) {
            return;
        }
        if (vst3::isPluginAvailable(*path)) {
            auto next = *vst3Chain_;
            next.slots.push_back({std::move(*path), true, {}});
            saveVst3(std::move(next));
            return;
        }
        vst3Issue_ = bridge::i18n::text(L"MessageSelectAnX64VST3PlugInFile");
    } catch (const winrt::hresult_error &) {
        vst3Issue_ = bridge::i18n::text(L"MessageCouldNotOpenThePlugInPicker");
    } catch (const std::exception &) {
        vst3Issue_ = bridge::i18n::text(L"MessageCouldNotAddThePlugIn");
    }
    refreshVst3Status();
}

winrt::fire_and_forget MainWindow::clearVst3() {
    const auto lifetime = get_strong();
    ContentDialog dialog;
    dialog.XamlRoot(RootLayout().XamlRoot());
    dialog.Title(winrt::box_value(bridge::i18n::text(L"MessageClearThePlugInChain")));
    dialog.PrimaryButtonText(bridge::i18n::text(L"MessageClear"));
    dialog.CloseButtonText(bridge::i18n::text(L"MessageCancel"));
    dialog.DefaultButton(ContentDialogButton::Close);
    try {
        if (co_await dialog.ShowAsync() == ContentDialogResult::Primary && editingVst3_) {
            auto next = *vst3Chain_;
            next.slots.clear();
            next.dspLatencyFrames = 0;
            saveVst3(std::move(next));
        }
    } catch (const winrt::hresult_error &) {
        vst3Issue_ = bridge::i18n::text(L"MessageCouldNotOpenTheConfirmationDialog");
        refreshVst3Status();
    }
}

void MainWindow::openResponse() {
    try {
        if (!responseWindow_) {
            const auto &stream = devices_.telemetry();
            const auto rate = devices_.task() == DeviceTask::Streaming &&
                              stream.state == bridge::ui::EngineState::Running ? stream.format.sampleRate : 96000u;
            auto window = winrt::make<ResponseWindow>(reinterpret_cast<HWND>(hwnd_), rate);
            window.Closed([weak = get_weak()](auto const &, auto const &) {
                if (auto main = weak.get()) main->responseWindow_ = nullptr;
            });
            responseWindow_ = window;
        }
        const auto presenter = responseWindow_.AppWindow().Presenter().as<Microsoft::UI::Windowing::OverlappedPresenter>();
        if (presenter.State() == Microsoft::UI::Windowing::OverlappedPresenterState::Minimized) presenter.Restore();
        responseWindow_.Activate();
    } catch (const winrt::hresult_error &) {
        vst3Issue_ = bridge::i18n::text(L"MessageCouldNotOpenTheFrequencyResponsePlot");
        refreshVst3Status();
    }
}
} // namespace winrt::DspAsioBridge::implementation
