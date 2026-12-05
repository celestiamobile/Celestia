#include <algorithm>
#include <utility>
#include <celmath/mathlib.h>
#include "imageoverlay.h"
#include "rectangle.h"
#include "render.h"
#include "texture.h"

namespace
{
class GLImageOverlay final : public ImageOverlay::Backend
{
public:
    GLImageOverlay(const std::filesystem::path& f, Renderer* r) :
        texture(LoadTextureFromFile(f.is_relative() ? "images" / f : f,
                                Texture::EdgeClamp,
                                Texture::NoMipMaps,
                                // The HUD pass writes without sRGB encoding, so skip the decode too.
                                Texture::LinearColorspace)),
        renderer(r) {}

    int width() const override { return texture != nullptr ? texture->getWidth() : 0; }
    int height() const override { return texture != nullptr ? texture->getHeight() : 0; }
    void draw(const celestia::Rect& rectangle) override
    {
        if (renderer == nullptr || texture == nullptr)
            return;
        auto rect = rectangle;
        rect.tex = texture.get();
        renderer->drawRectangle(rect, FisheyeOverrideMode::Disabled, renderer->getOrthoProjectionMatrix());
    }

private:
    std::unique_ptr<Texture> texture;
    Renderer* renderer;
};
}

ImageOverlay::ImageOverlay(const std::filesystem::path& f, Renderer* r) :
    ImageOverlay(std::make_unique<GLImageOverlay>(f, r)) {}

ImageOverlay::ImageOverlay(std::unique_ptr<Backend> value) : backend(std::move(value)) {}

void ImageOverlay::setColor(const Color& c)
{
    colors.fill(c);
}

void ImageOverlay::setColor(std::span<Color, 4> c)
{
    std::copy(c.begin(), c.end(), colors.begin());
}

void ImageOverlay::render(float curr_time, int width, int height)
{
    if (backend == nullptr || backend->width() <= 0 || backend->height() <= 0 || (curr_time >= start + duration))
        return;

    // Honor explicit width/height set via setSize(); fall back to the
    // texture's intrinsic dimensions when either is non-positive.
    float xSize = overrideWidth  > 0.0f ? overrideWidth  : static_cast<float>(backend->width());
    float ySize = overrideHeight > 0.0f ? overrideHeight : static_cast<float>(backend->height());

    float fwidth  = static_cast<float>(width);
    float fheight = static_cast<float>(height);

    // center overlay image horizontally if offsetX = 0
    float left = (fwidth * (1.0f + offsetX) - xSize) / 2.0f;
    // center overlay image vertically if offsetY = 0
    float bottom = (fheight * (1.0f + offsetY) - ySize) / 2.0f;

    if (fitscreen)
    {
        float coeffx = xSize / fwidth;  // overlay pict width/view window width ratio
        float coeffy = ySize / fheight; // overlay pict height/view window height ratio
        xSize /= coeffx;                // new overlay picture width size to fit viewport
        ySize /= coeffy;                // new overlay picture height to fit viewport

        left = (fwidth - xSize) / 2.0f; // to be sure overlay pict is centered in viewport
        bottom = 0.0f;                  // overlay pict locked at bottom of screen
    }

    float alpha = 1.0f;
    if (curr_time > start + fadeafter)
    {
        alpha = std::clamp(start + duration - curr_time, 0.0f, 1.0f);
    }

    celestia::Rect r(left, bottom, xSize, ySize);
    for (size_t i = 0; i < colors.size(); i++)
    {
        r.colors[i] = Color(colors[i], colors[i].alpha() * alpha);
    }
    r.hasColors = true;
    backend->draw(r);
}
