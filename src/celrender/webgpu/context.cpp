// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "context.h"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string_view>
#include <utility>

namespace celestia::render::webgpu
{

namespace
{

std::string
messageText(wgpu::StringView message)
{
    return message.data == nullptr ? std::string{} : std::string(std::string_view(message));
}

template<typename T>
struct RequestResult
{
    T value;
    std::string error;
};

} // namespace

struct Context::Diagnostics
{
    std::atomic<bool> lost{ false };
    std::atomic<bool> failed{ false };
    std::mutex mutex;
    std::vector<std::string> errors;

    void report(std::string message)
    {
        failed.store(true);
        std::lock_guard lock(mutex);
        std::fprintf(stderr, "WebGPU: %s\n", message.c_str());
        errors.push_back(std::move(message));
    }
};

Context::Context() : m_diagnostics(std::make_shared<Diagnostics>()) {}

Context::~Context()
{
    if (m_device != nullptr)
        m_device.Destroy();
}

std::unique_ptr<Context>
Context::create(const Options& options, std::string& error)
{
    error.clear();
    auto context = std::unique_ptr<Context>(new Context());
    constexpr auto timedWait = wgpu::InstanceFeatureName::TimedWaitAny;
    wgpu::InstanceDescriptor instanceDescriptor;
    instanceDescriptor.requiredFeatureCount = 1;
    instanceDescriptor.requiredFeatures = &timedWait;
    context->m_instance = wgpu::CreateInstance(&instanceDescriptor);
    if (context->m_instance == nullptr)
    {
        error = "Could not create the WebGPU instance.";
        return nullptr;
    }

    wgpu::RequestAdapterOptions adapterOptions;
    adapterOptions.backendType = options.backend;
    adapterOptions.powerPreference = options.powerPreference;
    auto adapterResult = std::make_shared<RequestResult<wgpu::Adapter>>();
    auto adapterFuture = context->m_instance.RequestAdapter(
        &adapterOptions, wgpu::CallbackMode::WaitAnyOnly,
        [adapterResult](wgpu::RequestAdapterStatus status, wgpu::Adapter adapter,
                        wgpu::StringView message)
        {
            if (status == wgpu::RequestAdapterStatus::Success)
                adapterResult->value = std::move(adapter);
            else
                adapterResult->error = "WebGPU adapter request failed: " + messageText(message);
        });
    if (!context->wait(adapterFuture, error))
        return nullptr;
    if (adapterResult->value == nullptr)
    {
        error = adapterResult->error;
        return nullptr;
    }
    context->m_adapter = std::move(adapterResult->value);
    wgpu::AdapterInfo info;
    if (context->m_adapter.GetInfo(&info) != wgpu::Status::Success)
    {
        error = "Could not query the WebGPU adapter.";
        return nullptr;
    }
    context->m_adapterName = messageText(info.device);
    context->m_backend = info.backendType;
    if (info.backendType == wgpu::BackendType::Null ||
        info.adapterType == wgpu::AdapterType::CPU)
    {
        error = "A hardware WebGPU adapter is required.";
        return nullptr;
    }

    wgpu::DeviceDescriptor descriptor;
    descriptor.label = "Celestia WebGPU";
    const char* dumpShaders = "dump_shaders";
    wgpu::DawnTogglesDescriptor toggles;
    toggles.enabledToggleCount = 1;
    toggles.enabledToggles = &dumpShaders;
    if (options.dumpShaders)
        descriptor.nextInChain = &toggles;
    std::vector<wgpu::FeatureName> features;
    if (options.enableBCCompression && context->m_adapter.HasFeature(wgpu::FeatureName::TextureCompressionBC))
        features.push_back(wgpu::FeatureName::TextureCompressionBC);
    if (options.enableDualSourceBlending && context->m_adapter.HasFeature(wgpu::FeatureName::DualSourceBlending))
        features.push_back(wgpu::FeatureName::DualSourceBlending);
    descriptor.requiredFeatureCount = features.size();
    descriptor.requiredFeatures = features.data();
    descriptor.SetUncapturedErrorCallback(
        [](const wgpu::Device&, wgpu::ErrorType, wgpu::StringView message, Diagnostics* diagnostics)
        {
            diagnostics->report(messageText(message));
        }, context->m_diagnostics.get());
    descriptor.SetDeviceLostCallback(
        wgpu::CallbackMode::AllowSpontaneous,
        [diagnostics = context->m_diagnostics](const wgpu::Device&,
                                              wgpu::DeviceLostReason reason,
                                              wgpu::StringView message)
        {
            diagnostics->lost.store(true);
            if (reason == wgpu::DeviceLostReason::Destroyed ||
                reason == wgpu::DeviceLostReason::CallbackCancelled)
                return;
            diagnostics->report("Device lost: " + messageText(message));
        });
    auto deviceResult = std::make_shared<RequestResult<wgpu::Device>>();
    auto deviceFuture = context->m_adapter.RequestDevice(
        &descriptor, wgpu::CallbackMode::WaitAnyOnly,
        [deviceResult](wgpu::RequestDeviceStatus status, wgpu::Device device,
                       wgpu::StringView message)
        {
            if (status == wgpu::RequestDeviceStatus::Success)
                deviceResult->value = std::move(device);
            else
                deviceResult->error = "WebGPU device request failed: " + messageText(message);
        });
    if (!context->wait(deviceFuture, error))
        return nullptr;
    if (deviceResult->value == nullptr)
    {
        error = deviceResult->error;
        return nullptr;
    }
    context->m_device = std::move(deviceResult->value);
    if (options.dumpShaders)
        context->m_device.SetLoggingCallback([](wgpu::LoggingType, wgpu::StringView message)
        {
            std::fprintf(stderr, "%s\n", messageText(message).c_str());
        });
    context->m_queue = context->m_device.GetQueue();
    if (context->m_device.GetLimits(&context->m_limits) != wgpu::Status::Success)
    {
        error = "Could not query the WebGPU device limits.";
        return nullptr;
    }
    return context;
}

bool
Context::wait(wgpu::Future future, std::string& error) const
{
    error.clear();
    constexpr std::uint64_t timeoutNanoseconds = 30'000'000'000;
    auto status = m_instance.WaitAny(future, timeoutNanoseconds);
    if (status != wgpu::WaitStatus::Success)
    {
        error = "WebGPU wait failed (status " +
                std::to_string(static_cast<unsigned int>(status)) + ").";
        return false;
    }
    return true;
}

bool
Context::healthy() const
{
    return !m_diagnostics->lost.load() && !m_diagnostics->failed.load();
}

std::vector<std::string>
Context::takeErrors()
{
    m_instance.ProcessEvents();
    std::lock_guard lock(m_diagnostics->mutex);
    return std::exchange(m_diagnostics->errors, {});
}

} // namespace celestia::render::webgpu
