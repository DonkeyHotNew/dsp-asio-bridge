#include "target.h"

#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/common/memorystream.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace bridge::vst3 {
using namespace Steinberg;
using namespace Steinberg::Vst;
namespace {
constexpr auto noValue = std::numeric_limits<double>::quiet_NaN();

void require(bool condition, const char *error) {
    if (!condition) {
        throw std::runtime_error(error);
    }
}

class Point final : public U::Implements<U::Directly<IParamValueQueue>> {
  public:
    explicit Point(ParamID id) : id_(id) {}
    ParamID PLUGIN_API getParameterId() override { return id_; }
    int32 PLUGIN_API getPointCount() override { return std::isnan(value) ? 0 : 1; }
    tresult PLUGIN_API getPoint(int32 index, int32 &offset, ParamValue &point) override {
        if (index != 0 || !getPointCount()) {
            return kInvalidArgument;
        }
        offset = offset_;
        point = value;
        return kResultOk;
    }
    tresult PLUGIN_API addPoint(int32 offset, ParamValue point, int32 &index) override {
        value = point;
        offset_ = offset;
        index = 0;
        return kResultOk;
    }
    std::atomic<double> pending{noValue};
    double value = noValue;

  private:
    ParamID id_;
    int32 offset_{};
};
} // namespace

class Target::Changes final : public U::Implements<U::Directly<IParameterChanges>> {
  public:
    explicit Changes(const std::vector<ParameterInfo> &parameters) {
        points_.reserve(parameters.size());
        std::ranges::transform(parameters, std::back_inserter(points_),
                               [](const ParameterInfo &parameter) { return owned(new Point(parameter.id)); });
        active_.reserve(points_.size());
    }

    void clear() {
        for (auto *point : active_) {
            point->value = noValue;
        }
        active_.clear();
    }
    bool push(ParamID id, ParamValue value) {
        const auto point = find(id);
        if (point == points_.end()) {
            return false;
        }
        (*point)->pending.store(value, std::memory_order_release);
        return true;
    }
    void consume() {
        clear();
        for (const auto &point : points_) {
            const auto value = point->pending.exchange(noValue, std::memory_order_acq_rel);
            if (!std::isnan(value)) {
                int32 index{};
                point->addPoint(0, value, index);
                active_.push_back(point.get());
            }
        }
    }
    void publish() {
        for (auto *point : active_) {
            if (!std::isnan(point->value)) {
                point->pending.store(point->value, std::memory_order_release);
            }
        }
    }
    void apply(IEditController &controller) {
        for (const auto &point : points_) {
            const auto value = point->pending.exchange(noValue, std::memory_order_acq_rel);
            if (!std::isnan(value)) {
                controller.setParamNormalized(point->getParameterId(), value);
            }
        }
    }
    int32 PLUGIN_API getParameterCount() override { return static_cast<int32>(active_.size()); }
    IParamValueQueue *PLUGIN_API getParameterData(int32 index) override {
        return index >= 0 && static_cast<size_t>(index) < active_.size() ? active_[index] : nullptr;
    }
    IParamValueQueue *PLUGIN_API addParameterData(const ParamID &id, int32 &index) override {
        const auto point = find(id);
        if (point == points_.end()) {
            return nullptr;
        }
        const auto existing = std::ranges::find(active_, point->get());
        index = static_cast<int32>(existing - active_.begin());
        if (existing == active_.end()) {
            active_.push_back(point->get());
        }
        return point->get();
    }

  private:
    std::vector<IPtr<Point>>::iterator find(ParamID id) {
        return std::ranges::find_if(points_, [id](const auto &point) { return point->getParameterId() == id; });
    }
    std::vector<IPtr<Point>> points_;
    std::vector<Point *> active_;
};

class Target::Handler final : public U::Implements<U::Directly<IComponentHandler>> {
  public:
    explicit Handler(Target &target) : target_(target) {}
    tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override { return target_.performEdit(id, value); }
    tresult PLUGIN_API restartComponent(int32 flags) override { return target_.restartComponent(flags); }

  private:
    Target &target_;
};

Target::Target(const std::filesystem::path &path)
    : host_(owned(new HostApplication)) {
    std::string error;
    const auto utf8 = path.u8string();
    module_ = VST3::Hosting::Module::create({utf8.begin(), utf8.end()}, error);
    if (!module_) {
        throw std::runtime_error("Cannot load VST3: " + error);
    }
    try {
        initialize();
    } catch (...) {
        terminate();
        throw;
    }
}

void Target::initialize() {
    const auto &factory = module_->getFactory();
    factory.setHostContext(host_.get());
    const auto classes = factory.classInfos();
    const auto effect = std::ranges::find_if(classes, [](const auto &info) {
        return info.category() == kVstAudioEffectClass;
    });
    require(effect != classes.end(), "VST3 audio effect class is unavailable");
    component_ = factory.createInstance<IComponent>(effect->ID());
    require(component_ != nullptr, "VST3 audio effect class is unavailable");
    component_->setIoMode(kSimple);
    require(component_->initialize(host_.get()) == kResultOk, "Cannot initialize VST3 component");
    componentInitialized_ = true;
    processor_ = FUnknownPtr<IAudioProcessor>(component_.get());
    require(processor_ != nullptr, "VST3 effect has no audio processor");
    controller_ = FUnknownPtr<IEditController>(component_.get());
    TUID controllerId{};
    if (!controller_ && component_->getControllerClassId(controllerId) == kResultOk) {
        controller_ = factory.createInstance<IEditController>(VST3::UID(controllerId));
        separateController_ = true;
        require(controller_ && controller_->initialize(host_.get()) == kResultOk, "Cannot initialize VST3 controller");
        controllerInitialized_ = true;
        componentConnection_ = FUnknownPtr<IConnectionPoint>(component_.get());
        controllerConnection_ = FUnknownPtr<IConnectionPoint>(controller_.get());
        if (componentConnection_ && controllerConnection_) {
            require(componentConnection_->connect(controllerConnection_) == kResultOk, "Cannot connect VST3 component");
            connected_ = true;
            require(controllerConnection_->connect(componentConnection_) == kResultOk, "Cannot connect VST3 controller");
        }
    }
    if (controller_) {
        for (int32 index = 0; index < controller_->getParameterCount(); ++index) {
            ParameterInfo info{};
            if (controller_->getParameterInfo(index, info) == kResultOk) {
                parameters_.push_back(info);
            }
        }
        input_ = std::make_unique<Changes>(parameters_);
        output_ = std::make_unique<Changes>(parameters_);
        handler_ = owned(new Handler(*this));
        controller_->setComponentHandler(handler_);
    }
}

Target::~Target() { terminate(); }

void Target::terminate() {
    if (active_) {
        component_->setActive(false);
    }
    if (controller_) {
        controller_->setComponentHandler(nullptr);
    }
    if (connected_) {
        controllerConnection_->disconnect(componentConnection_);
        componentConnection_->disconnect(controllerConnection_);
    }
    if (controllerInitialized_) {
        controller_->terminate();
    }
    if (componentInitialized_) {
        component_->terminate();
    }
}

IPtr<IPlugView> Target::editor() const {
    return controller_ ? owned(controller_->createView(ViewType::kEditor)) : nullptr;
}

void Target::setup(ProcessSetup requested) {
    auto input = SpeakerArr::kStereo;
    auto output = SpeakerArr::kStereo;
    require(component_->getBusCount(kAudio, kInput) > 0 && component_->getBusCount(kAudio, kOutput) > 0,
            "VST3 effect has no main input or output");
    processor_->setBusArrangements(&input, 1, &output, 1);
    require(processor_->getBusArrangement(kInput, 0, input) == kResultOk && input == SpeakerArr::kStereo &&
            processor_->getBusArrangement(kOutput, 0, output) == kResultOk && output == SpeakerArr::kStereo,
            "VST3 effect does not accept stereo buses");
    for (const auto direction : {kInput, kOutput}) {
        const auto count = component_->getBusCount(kAudio, direction);
        auto &buses = direction == kInput ? inputs_ : outputs_;
        buses.resize(static_cast<size_t>(count));
        for (int32 index = 0; index < count; ++index) {
            component_->activateBus(kAudio, direction, index, index == 0);
        }
    }
    require(requested.maxSamplesPerBlock > 0, "Invalid VST3 block size");
    if (processor_->canProcessSampleSize(requested.symbolicSampleSize) != kResultTrue) {
        requested.symbolicSampleSize = requested.symbolicSampleSize == kSample64 ? kSample32 : kSample64;
        require(processor_->canProcessSampleSize(requested.symbolicSampleSize) == kResultTrue,
                "VST3 effect supports neither Float32 nor Float64");
    }
    if (requested.symbolicSampleSize == kSample32) {
        for (auto &buffer : buffers32_) {
            buffer.resize(static_cast<size_t>(requested.maxSamplesPerBlock));
        }
    } else {
        for (auto &buffer : buffers64_) {
            buffer.resize(static_cast<size_t>(requested.maxSamplesPerBlock));
        }
    }
    setup_ = requested;
    require(processor_->setupProcessing(setup_) == kResultOk, "Cannot prepare VST3 processing");
    require(component_->setActive(true) == kResultOk, "Cannot activate VST3 component");
    active_ = true;
}

void Target::restore(std::wstring_view parameters) {
    std::wistringstream input{std::wstring(parameters)};
    std::vector<ParameterState> values;
    std::vector<ParameterState> overrides;
    std::wstring key;
    bool restored = false;
    while (input >> std::quoted(key)) {
        if (key == L"ChunkData") {
            std::wstring base64;
            require(static_cast<bool>(input >> std::quoted(base64)), "Missing VST3 ChunkData");
            auto chunk = splitState(decodeBase64(base64));
            if (!chunk.component.empty()) {
                MemoryStream stream(chunk.component.data(), static_cast<TSize>(chunk.component.size()));
                require(component_->setState(&stream) == kResultOk, "VST3 effect rejected component state");
                if (controller_) {
                    stream.seek(0, IBStream::kIBSeekSet, nullptr);
                    controller_->setComponentState(&stream);
                }
            }
            if (separateController_ && !chunk.controller.empty()) {
                MemoryStream stream(chunk.controller.data(), static_cast<TSize>(chunk.controller.size()));
                require(controller_->setState(&stream) == kResultOk, "VST3 controller rejected its state");
            }
            values = std::move(chunk.parameters);
            restored = true;
            continue;
        }
        double value{};
        require(static_cast<bool>(input >> value) && std::isfinite(value) && value >= 0 && value <= 1,
                "Invalid VST3 parameter value");
        const auto info = std::ranges::find_if(parameters_, [&key](const ParameterInfo &parameter) {
            return key == reinterpret_cast<const wchar_t *>(parameter.title);
        });
        if (info != parameters_.end()) {
            overrides.push_back({info->id, value});
        }
    }
    if (separateController_ && !restored) {
        MemoryStream stream;
        if (component_->getState(&stream) == kResultOk) {
            stream.seek(0, IBStream::kIBSeekSet, nullptr);
            controller_->setComponentState(&stream);
        }
    }
    values.insert(values.end(), overrides.begin(), overrides.end());
    for (const auto &parameter : values) {
        if (controller_ && input_->push(parameter.id, parameter.value)) {
            controller_->setParamNormalized(parameter.id, parameter.value);
        }
    }
}

Bytes Target::state() const {
    PluginState state;
    MemoryStream component;
    if (component_->getState(&component) == kResultOk && component.getSize() > 0) {
        state.component.assign(component.getData(), component.getData() + component.getSize());
    }
    if (separateController_) {
        MemoryStream controller;
        if (controller_->getState(&controller) == kResultOk && controller.getSize() > 0) {
            state.controller.assign(controller.getData(), controller.getData() + controller.getSize());
            for (const auto &info : parameters_) {
                if (!(info.flags & ParameterInfo::kIsReadOnly)) {
                    state.parameters.push_back({info.id, controller_->getParamNormalized(info.id)});
                }
            }
        }
    }
    return joinState(state);
}

bool Target::setProcessing(bool running) {
    const auto result = processor_->setProcessing(running);
    return result == kResultOk || result == kNotImplemented;
}

tresult Target::process(ProcessData &data) {
    const auto revision = edited();
    if (input_) {
        input_->consume();
        output_->clear();
    }
    const auto result = forward(data);
    if (output_) {
        output_->publish();
    }
    if (result == kResultOk) {
        applied_.store(revision, std::memory_order_release);
    }
    return result;
}

tresult Target::forward(ProcessData &data) {
    auto target = data;
    target.symbolicSampleSize = setup_.symbolicSampleSize;
    target.inputParameterChanges = input_.get();
    target.outputParameterChanges = output_.get();
    if (!data.numSamples) {
        return processor_->process(target);
    }
    if (data.numSamples < 0 || data.numSamples > setup_.maxSamplesPerBlock ||
        data.numInputs != 1 || data.numOutputs != 1 || !data.inputs || !data.outputs ||
        data.inputs[0].numChannels != 2 || data.outputs[0].numChannels != 2) {
        return kInvalidArgument;
    }
    inputs_.front() = data.inputs[0];
    outputs_.front() = data.outputs[0];
    target.inputs = inputs_.data();
    target.outputs = outputs_.data();
    target.numInputs = static_cast<int32>(inputs_.size());
    target.numOutputs = static_cast<int32>(outputs_.size());

    const auto convert = [&]<typename Host, typename Sample>(Host *const *in, Host *const *out,
                                                             std::array<std::vector<Sample>, 4> &buffers) {
        std::array<Sample *, 2> convertedIn{buffers[0].data(), buffers[1].data()};
        std::array<Sample *, 2> convertedOut{buffers[2].data(), buffers[3].data()};
        for (size_t channel = 0; channel < 2; ++channel) {
            for (int32 sample = 0; sample < data.numSamples; ++sample) {
                convertedIn[channel][sample] = static_cast<Sample>(in[channel][sample]);
            }
        }
        if constexpr (std::is_same_v<Sample, float>) {
            inputs_.front().channelBuffers32 = convertedIn.data();
            outputs_.front().channelBuffers32 = convertedOut.data();
        } else {
            inputs_.front().channelBuffers64 = convertedIn.data();
            outputs_.front().channelBuffers64 = convertedOut.data();
        }
        const auto result = processor_->process(target);
        if (result == kResultOk) {
            for (size_t channel = 0; channel < 2; ++channel) {
                for (int32 sample = 0; sample < data.numSamples; ++sample) {
                    out[channel][sample] = static_cast<Host>(convertedOut[channel][sample]);
                }
            }
        }
        return result;
    };
    tresult result = kInvalidArgument;
    if (target.symbolicSampleSize == data.symbolicSampleSize) {
        result = processor_->process(target);
    } else if (target.symbolicSampleSize == kSample32) {
        result = convert(data.inputs[0].channelBuffers64, data.outputs[0].channelBuffers64, buffers32_);
    } else {
        result = convert(data.inputs[0].channelBuffers32, data.outputs[0].channelBuffers32, buffers64_);
    }
    data.outputs[0].silenceFlags = outputs_.front().silenceFlags;
    return result;
}

void Target::flush() {
    ProcessData data;
    data.symbolicSampleSize = setup_.symbolicSampleSize;
    data.processMode = setup_.processMode;
    process(data);
}

void Target::updateController() {
    if (output_) {
        output_->apply(*controller_.get());
    }
}

tresult Target::performEdit(ParamID id, ParamValue value) {
    if (!input_ || !std::isfinite(value) || value < 0 || value > 1 || !input_->push(id, value)) {
        return kInvalidArgument;
    }
    edited_.fetch_add(1, std::memory_order_release);
    return kResultOk;
}
tresult Target::restartComponent(int32 flags) {
    if (controller_ && (flags & kParamValuesChanged)) {
        for (const auto &info : parameters_) {
            if (!(info.flags & ParameterInfo::kIsReadOnly)) {
                performEdit(info.id, controller_->getParamNormalized(info.id));
            }
        }
    }
    return kResultOk;
}
} // namespace bridge::vst3
