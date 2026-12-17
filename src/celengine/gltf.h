#pragma once

#include <memory>

namespace cmod { class Model; }

namespace celestia::engine
{
class TexturePaths;
struct GeometryInfo;
std::unique_ptr<cmod::Model> LoadGltf(const GeometryInfo&, TexturePaths&);
}
