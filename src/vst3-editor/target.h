#pragma once

#include "state.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"

#include <array>
#include <atomic>
#include <memory>

namespace bridge::vst3 {
class Target final {
  public:
    explicit Target(const std::filesystem::path &path);
    ~Target();
    Steinberg::IPtr<Steinberg::IPlugView> editor() const;
    void setup(Steinberg::Vst::ProcessSetup requested);
    void restore(std::wstring_view parameters);
    Bytes state() const;
    bool setProcessing(bool running);
    bool supports(Steinberg::int32 width) const { return processor_->canProcessSampleSize(width) == Steinberg::kResultTrue; }
    Steinberg::tresult process(Steinberg::Vst::ProcessData &data);
    void flush();
    void updateController();
    Steinberg::uint32 latency() const { return processor_->getLatencySamples(); }
    Steinberg::uint32 tail() const { return processor_->getTailSamples(); }
    std::uint64_t edited() const { return edited_.load(std::memory_order_acquire); }
    std::uint64_t applied() const { return applied_.load(std::memory_order_acquire); }

    Steinberg::tresult performEdit(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value);

  private:
    class Changes;
    class Handler;
    Steinberg::tresult restartComponent(Steinberg::int32 flags);
    void initialize();
    void terminate();
    Steinberg::tresult forward(Steinberg::Vst::ProcessData &data);

    Steinberg::IPtr<Steinberg::Vst::HostApplication> host_;
    VST3::Hosting::Module::Ptr module_;
    Steinberg::IPtr<Steinberg::Vst::IComponent> component_;
    Steinberg::FUnknownPtr<Steinberg::Vst::IAudioProcessor> processor_;
    Steinberg::IPtr<Steinberg::Vst::IEditController> controller_;
    Steinberg::FUnknownPtr<Steinberg::Vst::IConnectionPoint> componentConnection_, controllerConnection_;
    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> handler_;
    bool componentInitialized_ = false;
    bool separateController_ = false;
    bool controllerInitialized_ = false;
    bool connected_ = false;
    bool active_ = false;
    Steinberg::Vst::ProcessSetup setup_{};
    std::vector<Steinberg::Vst::ParameterInfo> parameters_;
    std::unique_ptr<Changes> input_, output_;
    std::array<std::vector<float>, 4> buffers32_;
    std::array<std::vector<double>, 4> buffers64_;
    std::vector<Steinberg::Vst::AudioBusBuffers> inputs_, outputs_;
    std::atomic<std::uint64_t> edited_{}, applied_{};
};
} // namespace bridge::vst3
