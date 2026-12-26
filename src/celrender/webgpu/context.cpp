// SPDX-License-Identifier: GPL-2.0-or-later

#include "context.h"

#include <iostream>
#include <string_view>
#include <utility>

namespace celestia::webgpu
{

std::optional<Context>
Context::create(wgpu::BackendType backend)
{
    constexpr auto feature = wgpu::InstanceFeatureName::TimedWaitAny;
    wgpu::InstanceDescriptor descriptor;
    descriptor.requiredFeatureCount = 1;
    descriptor.requiredFeatures = &feature;
    Context context;
    context.instance = wgpu::CreateInstance(&descriptor);
    if (!context.instance)
        return std::nullopt;

    wgpu::RequestAdapterOptions options;
    options.backendType = backend;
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

    wgpu::DeviceDescriptor deviceDescriptor;
    constexpr auto bc = wgpu::FeatureName::TextureCompressionBC;
    if (context.adapter.HasFeature(bc))
    {
        deviceDescriptor.requiredFeatureCount = 1;
        deviceDescriptor.requiredFeatures = &bc;
    }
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
