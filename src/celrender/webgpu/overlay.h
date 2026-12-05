// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include <celengine/overlay.h>
#include <celengine/scriptgraphics.h>

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;

class OverlayRenderer final : public Overlay, public engine::ScriptGraphics
{
public:
    explicit OverlayRenderer(Context&);
    ~OverlayRenderer() override;
    std::shared_ptr<TextureFont> loadFont(const std::filesystem::path&, std::string& error) override;
    std::unique_ptr<Texture> loadTexture(const std::filesystem::path&, Texture::AddressMode,
                                         Texture::MipMapMode, std::string& error) override;
    bool setMetrics(int dpi, float textScale, std::string& error);
    bool render(const RenderTarget&, std::string& error);
    void begin() override;
    void beginFrame() override;
    engine::ScriptGraphics* scriptGraphics() override { return this; }
    void draw(Primitive, std::span<const Vertex>, const Parameters&) override;
    void color(const std::array<float, 4>&) override;
    void clip(const Clip&) override;
    bool textureParameter(unsigned int name, int value) override;
    void end() override;
    void setColor(float r, float g, float b, float a) override;
    void setColor(const Color&) override;
    void setColor(const Color&, float alpha) override;
    void drawRectangle(const Rect&) const override;
    std::unique_ptr<ImageOverlay> createImageOverlay(const std::filesystem::path&) const override;
#ifdef USE_FFMPEG
    std::unique_ptr<VideoOverlay> createVideoOverlay(const std::filesystem::path&) const override;
#endif

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
