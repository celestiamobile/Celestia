// SPDX-License-Identifier: GPL-2.0-or-later

#include "context.h"

#include <algorithm>
#include <iostream>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace celestia::webgpu
{

std::optional<wgpu::SurfaceConfiguration>
surfaceConfiguration(const wgpu::Surface& surface, const wgpu::Adapter& adapter)
{
    wgpu::SurfaceCapabilities caps;
    if (surface.GetCapabilities(adapter, &caps) != wgpu::Status::Success ||
        !(caps.usages & wgpu::TextureUsage::RenderAttachment))
        return std::nullopt;

    // Respect surface preference, but avoid a second sRGB conversion on output.
    for (auto format : std::span(caps.formats, caps.formatCount))
    {
        if (format != wgpu::TextureFormat::BGRA8Unorm && format != wgpu::TextureFormat::RGBA8Unorm)
            continue;
        wgpu::SurfaceConfiguration config;
        config.format = format;
        if (caps.usages & wgpu::TextureUsage::CopySrc)
            config.usage |= wgpu::TextureUsage::CopySrc;
        return config;
    }
    return std::nullopt;
}

wgpu::Instance
Context::createInstance()
{
    constexpr auto feature = wgpu::InstanceFeatureName::TimedWaitAny;
    wgpu::InstanceDescriptor descriptor;
    descriptor.requiredFeatureCount = 1;
    descriptor.requiredFeatures = &feature;
    return wgpu::CreateInstance(&descriptor);
}

std::optional<Context>
Context::create(wgpu::BackendType backend)
{
    return create(createInstance(), nullptr, backend);
}

std::optional<Context>
Context::create(wgpu::Instance instance, const wgpu::Surface& surface, wgpu::BackendType backend,
                std::span<const wgpu::FeatureName> features)
{
    if (!instance)
        return std::nullopt;

    Context context;
    context.instance = std::move(instance);
    wgpu::RequestAdapterOptions options;
    options.backendType = backend;
    options.compatibleSurface = surface;
    auto adapterRequest = context.instance.RequestAdapter(&options, wgpu::CallbackMode::WaitAnyOnly,
        [&](wgpu::RequestAdapterStatus status, wgpu::Adapter adapter, wgpu::StringView message)
        {
            if (status == wgpu::RequestAdapterStatus::Success)
                context.adapter = std::move(adapter);
            else
                std::cerr << "Dawn adapter request failed: " << std::string_view(message) << '\n';
        });
    if (context.instance.WaitAny(adapterRequest, UINT64_MAX) != wgpu::WaitStatus::Success || !context.adapter)
        return std::nullopt;
    // Some Dawn backends do not filter adapters by compatibleSurface.
    if (surface && !surfaceConfiguration(surface, context.adapter))
        return std::nullopt;

    std::vector<wgpu::FeatureName> required;
    constexpr auto bc = wgpu::FeatureName::TextureCompressionBC;
    if (context.adapter.HasFeature(bc))
        required.push_back(bc);
    constexpr auto floatDepth = wgpu::FeatureName::Depth32FloatStencil8;
    if (context.adapter.HasFeature(floatDepth))
        required.push_back(floatDepth);
    for (auto feature : features)
        if (std::find(required.begin(), required.end(), feature) == required.end())
            required.push_back(feature);

    wgpu::DeviceDescriptor deviceDescriptor;
    deviceDescriptor.requiredFeatureCount = required.size();
    deviceDescriptor.requiredFeatures = required.data();
    deviceDescriptor.SetUncapturedErrorCallback([](const wgpu::Device&, wgpu::ErrorType, wgpu::StringView message)
    {
        std::cerr << "Dawn device error: " << std::string_view(message) << '\n';
    });
    auto deviceRequest = context.adapter.RequestDevice(&deviceDescriptor, wgpu::CallbackMode::WaitAnyOnly,
        [&](wgpu::RequestDeviceStatus status, wgpu::Device device, wgpu::StringView message)
        {
            if (status == wgpu::RequestDeviceStatus::Success)
                context.device = std::move(device);
            else
                std::cerr << "Dawn device request failed: " << std::string_view(message) << '\n';
        });
    if (context.instance.WaitAny(deviceRequest, UINT64_MAX) != wgpu::WaitStatus::Success || !context.device)
        return std::nullopt;

    return context;
}

} // namespace celestia::webgpu
