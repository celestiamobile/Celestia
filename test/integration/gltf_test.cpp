#include <bit>
#include <numbers>

#include <doctest.h>

#include <celengine/geometrytraits.h>
#include <celengine/gltf.h>
#include <celengine/gltfanimation.h>
#include <celengine/texturetraits.h>
#include <celmodel/model.h>

using namespace celestia::engine;

TEST_CASE("glTF opt-in clip playback follows simulation time for picking and bounds")
{
    auto paths = std::make_shared<TexturePaths>();
    GeometryTraits geometry({}, paths);
    GeometryInfo info;
    info.path = "gltf/cubesat.gltf";
    info.isNormalized = false;
    info.animation = MeshAnimation{ "missing" };
    CHECK_FALSE(geometry.decode(info));
    info.animation = MeshAnimation{ "deploy", 100.0, 2.0, false };
    auto model = geometry.decode(info);
    REQUIRE(model);
    auto clip = (*model)->animation;
    REQUIRE(clip);
    CHECK(clip->clipTime(99.0) == clip->clipTime(100.0));
    CHECK(clip->clipTime(105.0) == clip->clipTime(110.0));
    std::vector<Eigen::Affine3d> pose;
    clip->evaluate(102.5, pose);
    REQUIRE(pose.size() == 5);
    CHECK(clip->cullingRadius < 10.0f);
    auto tip = pose[2] * Eigen::Vector3d::UnitX();
    CHECK(tip.x() == doctest::Approx(0.3 + std::sqrt(0.5)));
    CHECK(tip.z() == doctest::Approx(0.3 - std::sqrt(0.5)));
    auto cpu = geometry.upload(std::move(*model));
    CHECK(cpu->animationRadius() > 1.5f);
    Eigen::ParametrizedLine<double, 3> ray({ 1.5, 0.0, 3.0 }, -Eigen::Vector3d::UnitZ());
    double distance = 0.0;
    CHECK_FALSE(cpu->pick(ray, distance, 99.0));
    CHECK(cpu->pick(ray, distance, 105.0));
    CHECK(distance == doctest::Approx(2.675));
    CHECK(cpu->pick(ray, distance, 110.0));
    CHECK_FALSE(cpu->pick(ray, distance, 100.0));
    Eigen::ParametrizedLine<double, 3> closeRay({ 1.5, 0.0, 0.1 }, Eigen::Vector3d::UnitZ());
    REQUIRE(cpu->pick(closeRay, distance, 105.0));
    CHECK(distance == doctest::Approx(0.175));

    info.isNormalized = true;
    info.animation = MeshAnimation{ "", 100.0, 2.0, true };
    auto loop = geometry.decode(info);
    REQUIRE(loop);
    clip = (*loop)->animation;
    REQUIRE(clip);
    clip->evaluate(102.5, pose);
    const auto midway = pose[2];
    clip->evaluate(107.5, pose);
    CHECK(pose[2].isApprox(midway));
    for (double t : { 99.0, 100.0, 102.5, 104.99, 105.0 })
    {
        clip->evaluate(t, pose);
        for (unsigned int i = 0; i < (*loop)->getMeshCount(); ++i)
        {
            auto box = (*loop)->getMesh(i)->getBoundingBox().cast<double>();
            for (int j = 0; j < 8; ++j)
            {
                auto point = clip->meshPose(i, pose) * box.corner(static_cast<Eigen::AlignedBox3d::CornerType>(j));
                CHECK(point.norm() <= clip->cullingRadius);
            }
        }
    }
}

TEST_CASE("glTF animated vertex positions retain small local spans in float shaders")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/transform.gltf";
    info.isNormalized = false;
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    cmod::Animation clip;
    clip.nodes.resize(1);
    clip.nodes[0].parent = 1;
    clip.nodes[0].rest.setIdentity();
    clip.order = { 0 };
    clip.meshNodes.assign(model->getMeshCount(), 0);
    for (unsigned i = 0; i < model->getMeshCount(); ++i)
        model->getMesh(i)->transform({ 0.0f, 16000016.0f, 0.0f }, 0.0625f);
    REQUIRE(clip.prepareMeshes(*model));
    std::vector<Eigen::Affine3d> pose;
    clip.evaluate(0.0, pose);
    auto box = model->getMesh(0)->getBoundingBox();
    auto transform = clip.meshPose(0, pose).cast<float>();
    CHECK(box.sizes().y() > 0);
    CHECK(box.min().y() == 0.0f);
    CHECK(transform.translation().y() > 100000.0f);
}

TEST_CASE("glTF normalization preserves small meshes at a shared distant sibling offset")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/cubesat.gltf";
    info.isNormalized = false;
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    REQUIRE(model->getMeshCount() >= 2);
    cmod::Animation clip;
    clip.nodes.resize(3);
    clip.order = { 0, 1, 2 };
    clip.meshNodes.assign(model->getMeshCount(), 1);
    clip.meshNodes.back() = 2;
    for (auto i : clip.order)
    {
        auto& node = clip.nodes[i];
        node.parent = i == 0 ? clip.nodes.size() : 0;
        node.rest.setIdentity();
        if (i != 0)
            node.rest.translation().setConstant(1e18);
    }
    clip.origin.setConstant(1e18);
    std::vector<Eigen::Affine3d> pose;
    clip.evaluate(0.0, pose);
    CHECK(pose[1].translation().isZero());
    CHECK(pose[2].translation().isZero());
}

TEST_CASE("glTF nested hinges preserve reach and synchronize unequal channel durations")
{
    using Animation = cmod::Animation;
    using Track = Animation::Track;
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/cubesat.gltf";
    info.isNormalized = false;
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    Animation clip;
    clip.rate = 1.0;
    clip.duration = 4.0;
    clip.loop = true;
    clip.nodes.resize(24);
    clip.meshNodes.assign(model->getMeshCount(), 0);
    for (std::size_t i = 0; i < clip.nodes.size(); ++i)
    {
        auto& node = clip.nodes[i];
        node.parent = i + 1;
        node.rest.setIdentity();
        node.scale.setOnes();
        node.rotation.setIdentity();
        if (i % 2 == 0)
            node.rest.rotate(Eigen::AngleAxisd(std::numbers::pi / 4, Eigen::Vector3d::UnitZ()));
        else
            node.tracks[Animation::Rotation] = std::make_unique<Track>(Track{
                Track::Linear, { 0.0, 1.0 }, { Eigen::Vector4d::UnitW(), Eigen::Vector4d::UnitY() } });
        clip.order.push_back(clip.nodes.size() - i - 1);
    }
    clip.nodes.back().tracks[Animation::Translation] = std::make_unique<Track>(Track{
        Track::Linear, { 0.0, 4.0 }, { Eigen::Vector4d::Zero(), Eigen::Vector4d::UnitX() * 4.0 } });
    REQUIRE(clip.prepareMeshes(*model));
    CHECK(clip.cullingRadius < 10.0f);
    std::vector<Eigen::Affine3d> pose;
    clip.evaluate(6.5, pose);
    CHECK(pose.front().translation().x() == doctest::Approx(2.5));
    CHECK(pose.back().linear()(0, 0) == doctest::Approx(-1.0));
    for (std::size_t i = 1; i < clip.nodes.size(); i += 2)
    {
        clip.nodes[i].tracks[Animation::Rotation].reset();
        clip.nodes[i].rest.rotate(Eigen::AngleAxisd(-std::numbers::pi / 4, Eigen::Vector3d::UnitZ()));
    }
    REQUIRE(clip.prepareMeshes(*model));
    CHECK(clip.cullingRadius < 10.0f);
    clip.nodes.back().tracks[Animation::Translation].reset();
    clip.nodes.back().rest.translation().setConstant(1e18);
    clip.origin.setConstant(1e18);
    clip.evaluate(0.0, pose);
    CHECK(pose.front().linear().col(0).norm() > 0.05);
    CHECK(pose.front().translation().norm() < 1.0);
    clip.nodes.back().tracks[Animation::Rotation].reset();
    clip.nodes.back().rest.setIdentity();
    auto& wrapper = clip.nodes[clip.nodes.size() - 2];
    wrapper.rest.translation().setConstant(1e9);
    wrapper.rest.linear() *= 1e-9;
    clip.origin.setConstant(1e9);
    clip.scale = 1e9;
    clip.evaluate(0.0, pose);
    CHECK(pose.front().linear().col(0).norm() > 0.05);
    CHECK(pose.front().translation().norm() < 1.0);
    clip.nodes[12].rest.linear().col(2).setZero();
    std::vector<int> winding;
    for (double t : { 0.61, 0.62 })
    {
        clip.evaluate(t, pose, &winding);
        CHECK(winding[13] == 1);
        CHECK(winding[12] == 0);
        CHECK(winding.front() == 0);
    }
}

TEST_CASE("glTF stepped and cubic tracks preserve key boundaries and scale tangents by duration")
{
    using Animation = cmod::Animation;
    using Track = Animation::Track;
    Track step{ Track::Step, { 1.0, 3.0 }, { Eigen::Vector4d::Zero(), Eigen::Vector4d::Ones() } };
    CHECK(step.sample(2.99, Animation::Scale).x() == 0.0);
    CHECK(step.sample(3.0, Animation::Scale).x() == 1.0);
    Track cubic{ Track::Cubic, { 1.0, 3.0 }, std::vector<Eigen::Vector4d>(6, Eigen::Vector4d::Zero()) };
    cubic.values[2].x() = 4.0;
    cubic.values[3].x() = -4.0;
    Track flipped{ Track::Linear, { 0.0, 1.0 }, { Eigen::Vector4d::UnitW(), -Eigen::Vector4d::UnitW() } };
    CHECK(flipped.sample(0.5, Animation::Rotation).w() == doctest::Approx(1.0));
    CHECK(cubic.sample(0.0, Animation::Translation).x() == 0.0);
    CHECK(cubic.sample(2.0, Animation::Translation).x() == doctest::Approx(2.0));
    CHECK(cubic.range().max().x() >= 2.0);
    cubic.values[1].w() = 1.0;
    cubic.values[4].w() = 1.0;
    CHECK(cubic.sample(2.0, Animation::Rotation).norm() == doctest::Approx(1.0));
}

TEST_CASE("glTF resolves external buffers and flattens instances in their rest pose")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/cubesat.gltf";
    info.isNormalized = false;
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    REQUIRE(model->getMeshCount() == 4);
    CHECK(model->getPrimitiveCount() == 48);
    bool left = false;
    bool right = false;
    for (unsigned i = 0; i < model->getMeshCount(); ++i)
    {
        const auto* mesh = model->getMesh(i);
        auto center = mesh->getBoundingBox().center().eval();
        left |= std::abs(center.x() + 0.3f) < 0.001f;
        right |= std::abs(center.x() - 0.3f) < 0.001f;
    }
    CHECK(left);
    CHECK(right);
}

TEST_CASE("glTF animation uses static rest sizing even when a distant panel unfolds")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/flat.gltf";
    info.isNormalized = true;
    auto rest = LoadGltf(info, paths);
    REQUIRE(rest);
    auto reference = rest->getMesh(0)->getBoundingBox().cast<double>();
    for (auto clip : { "hold", "stretch", "step", "show" })
    {
        info.animation = MeshAnimation{ clip };
        auto model = LoadGltf(info, paths);
        REQUIRE(model);
        REQUIRE(model->isNormalized());
        auto animation = model->animation;
        std::vector<Eigen::Affine3d> pose;
        animation->evaluate(2.0, pose);
        auto box = model->getMesh(0)->getBoundingBox().cast<double>();
        box.transform(animation->meshPose(0, pose));
        CHECK(box.min().isApprox(reference.min(), 1e-6));
        CHECK(box.max().isApprox(reference.max(), 1e-6));
        if (info.animation->clip == "show")
        {
            auto panel = pose[4].translation().norm();
            CHECK(panel > 10.0);
            CHECK(panel <= animation->cullingRadius);
        }
    }
}

TEST_CASE("glTF preserves anisotropically scaled faces and excludes translated collapsed faces")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/transform.gltf";
    info.isNormalized = false;
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    REQUIRE(model->getMeshCount() == 2);
    CHECK(model->getMesh(1)->getBoundingBox().max().isApprox(Eigen::Vector3f(0, 1, 1)));
    auto bounds = model->getMesh(0)->getBoundingBox();
    CHECK(bounds.min().isZero());
    CHECK(bounds.max().isApprox(Eigen::Vector3f(0, 1, 1)));
}

TEST_CASE("glTF normalizes distant rotated meshes using only nondegenerate triangles")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/precision.gltf";
    info.isNormalized = true;
    info.center = Eigen::Vector3f(0.25f, 0, 0);
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    REQUIRE(model->getMeshCount() == 4);
    CHECK(model->isNormalized());
    CHECK(model->getPrimitiveCount() == 4);
    CHECK(model->getVertexCount() == 12);
    auto first = model->getMesh(0)->getBoundingBox();
    auto rotated = model->getMesh(1)->getBoundingBox();
    CHECK(first.min().isApprox(Eigen::Vector3f(-1.25f, -0.5f, -0.5f)));
    CHECK(first.max().isApprox(Eigen::Vector3f(-0.25f, -0.5f, 0.5f)));
    CHECK(rotated.max().isApprox(Eigen::Vector3f(-1.25f, 0.5f, 0.5f)));
    CHECK(model->getMesh(2)->getBoundingBox().min().x() == doctest::Approx(-0.25f));
    CHECK(model->getMesh(3)->getBoundingBox().min().x() == doctest::Approx(-0.75f));
}

TEST_CASE("glTF retains sub-ULP child translations and geometry at a distant origin")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/distant.gltf";
    info.isNormalized = true;
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    REQUIRE(model->getMeshCount() == 2);
    CHECK(model->getMesh(0)->getBoundingBox().center().x() == doctest::Approx(-0.5f));
    CHECK(model->getMesh(1)->getBoundingBox().center().x() == doctest::Approx(0.5f));
}

TEST_CASE("glTF rejects non-finite material parameters before material sorting")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/invalid-material.gltf";
    CHECK_FALSE(LoadGltf(info, paths));
}

TEST_CASE("glTF skips collapsed instances and discards tangents without normals")
{
    auto paths = std::make_shared<TexturePaths>();
    GeometryInfo info;
    info.path = "gltf/flat.gltf";
    info.isNormalized = false;
    auto model = LoadGltf(info, *paths);
    REQUIRE(model);
    REQUIRE(model->getMeshCount() == 3);
    auto* material = model->getMaterial(0);
    REQUIRE(material->pbr);
    CHECK(material->pbr->unlit);
    CHECK(material->pbr->doubleSided);
    CHECK(material->pbr->alphaCutoff == 0.5f);
    CHECK(material->opacity == 0.5f);
    CHECK(material->getMap(cmod::TextureSemantic::NormalMap) == celestia::util::TextureHandle::Invalid);
    CHECK(material->getMap(cmod::TextureSemantic::EmissiveMap) == celestia::util::TextureHandle::Invalid);
    CHECK(model->getMesh(2)->getBoundingBox().center().x() == doctest::Approx(-4.0f));
    auto* mesh = model->getMesh(0);
    REQUIRE(mesh->getVertexCount() == 6);
    const auto& desc = mesh->getVertexDescription();
    auto tangent = desc.getAttribute(cmod::VertexAttributeSemantic::Tangent).offsetWords;
    auto normal = desc.getAttribute(cmod::VertexAttributeSemantic::Normal).offsetWords;
    auto* rotated = model->getMesh(1);
    REQUIRE(rotated->getVertexCount() == 6);
    CHECK(rotated->getBoundingBox().center().norm() == doctest::Approx(4.0f));
    for (unsigned i = 0; i < mesh->getVertexCount(); ++i)
    {
        auto* vertex = mesh->getVertexData() + i * mesh->getVertexStrideWords();
        CHECK(std::bit_cast<float>(vertex[normal + 2]) == 1.0f);
        CHECK(std::bit_cast<float>(vertex[tangent + 3]) == 0.0f);
        auto* projected = rotated->getVertexData() + i * rotated->getVertexStrideWords();
        CHECK(std::bit_cast<float>(projected[normal]) == doctest::Approx(0.8f));
        CHECK(std::bit_cast<float>(projected[normal + 2]) == doctest::Approx(0.6f));
    }

    TextureTraits textures(paths, nullptr, TextureResolution::medres);
    TextureInfo texture;
    REQUIRE(textures.getInfo(model->getMaterial(0)->getMap(cmod::TextureSemantic::DiffuseMap), texture));
    auto decoded = textures.decode(texture);
    REQUIRE(decoded);
    REQUIRE(decoded->image);
    CHECK(decoded->image->getFormat() == PixelFormat::sLuminance);
}

TEST_CASE("GLB preserves material factors, packed data channels and embedded images")
{
    auto paths = std::make_shared<TexturePaths>();
    GeometryTraits geometry({}, paths);
    TextureTraits textures(paths, nullptr, TextureResolution::medres);
    GeometryInfo info;
    info.path = "gltf/pbr-probe.glb";
    auto model = geometry.decode(info);
    REQUIRE(model);
    REQUIRE((*model)->isNormalized());
    const auto* material = (*model)->getMaterial(0);
    REQUIRE(material);
    REQUIRE(material->pbr);
    CHECK(material->opacity == 1.0f);
    CHECK(material->pbr->metallic == doctest::Approx(0.8));
    CHECK(material->pbr->roughness == doctest::Approx(0.6));
    CHECK(material->pbr->doubleSided);
    auto checkImage = [&](celestia::util::TextureHandle handle, PixelFormat format)
    {
        TextureInfo texture;
        REQUIRE(textures.getInfo(handle, texture));
        REQUIRE(texture.encoded);
        auto decoded = textures.decode(texture);
        REQUIRE(decoded);
        REQUIRE(decoded->image);
        CHECK(decoded->image->getFormat() == format);
    };
    checkImage(material->getMap(cmod::TextureSemantic::DiffuseMap), PixelFormat::sRGBA);
    checkImage(material->pbr->metallicRoughnessMap, PixelFormat::RGBA);
    checkImage(material->pbr->occlusionMap, PixelFormat::RGBA);
    checkImage(material->getMap(cmod::TextureSemantic::NormalMap), PixelFormat::RGBA);
    checkImage(material->getMap(cmod::TextureSemantic::EmissiveMap), PixelFormat::sRGBA);

    info.path = "gltf/embedded-image.glb";
    model = geometry.decode(info);
    REQUIRE(model);
    bool found = false;
    for (unsigned i = 0; i < (*model)->getMaterialCount(); ++i)
    {
        auto handle = (*model)->getMaterial(i)->getMap(cmod::TextureSemantic::DiffuseMap);
        if (handle != celestia::util::TextureHandle::Invalid)
        {
            checkImage(handle, PixelFormat::sRGBA);
            found = true;
        }
    }
    CHECK(found);
    info.path = "gltf/pbr-missing-uv.glb";
    auto missingUV = geometry.decode(info);
    REQUIRE(missingUV);
    checkImage((*missingUV)->getMaterial(0)->getMap(cmod::TextureSemantic::DiffuseMap), PixelFormat::sRGBA);
}

TEST_CASE("GLB image payloads survive pending decodes but not model eviction")
{
    auto paths = std::make_shared<TexturePaths>();
    TextureTraits textures(paths, nullptr, TextureResolution::medres);
    GeometryInfo info;
    info.path = "gltf/pbr-probe.glb";
    auto model = LoadGltf(info, *paths);
    REQUIRE(model);
    auto handle = model->getMaterial(0)->getMap(cmod::TextureSemantic::DiffuseMap);
    TextureInfo pending;
    REQUIRE(textures.getInfo(handle, pending));
    std::weak_ptr payload = pending.encoded;
    model.reset();
    CHECK(textures.decode(pending).has_value());
    pending.encoded.reset();
    CHECK(payload.expired());
    model = LoadGltf(info, *paths);
    REQUIRE(model);
    REQUIRE(textures.getInfo(handle, pending));
    CHECK(textures.decode(pending).has_value());
}

TEST_CASE("glTF mesh textures fit a single GPU texture even for odd dimensions")
{
    auto image = std::make_unique<Image>(PixelFormat::RGB, 5, 1);
    for (int x = 0; x < 5; ++x)
        image->getPixelRow(0)[3 * x] = static_cast<std::byte>(x * 10);
    auto resized = fitMeshTexture(std::move(image), 2);
    REQUIRE(resized);
    REQUIRE(resized->getWidth() == 2);
    REQUIRE(resized->getHeight() == 1);
    CHECK(std::to_integer<int>(resized->getPixelRow(0)[0]) == 5);
    CHECK(std::to_integer<int>(resized->getPixelRow(0)[3]) == 30);
}

TEST_CASE("glTF bakes independent texture transforms and emissive strength")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/samplers.gltf";
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    const auto& emission = model->getMaterial(0)->emissive;
    CHECK(emission.red() == 2.0f);
    CHECK(emission.green() == 1.0f);
    CHECK(emission.blue() == 0.5f);

    auto* mesh = model->getMesh(0);
    REQUIRE(mesh->getVertexCount() == 4);
    const auto& desc = mesh->getVertexDescription();
    auto base = desc.getAttribute(cmod::VertexAttributeSemantic::Texture1).offsetWords;
    auto emissive = desc.getAttribute(cmod::VertexAttributeSemantic::Texture3).offsetWords;
    // UV0 is constant; UV1 at the third corner is (1, 1).
    auto* vertex = mesh->getVertexData() + 2 * mesh->getVertexStrideWords();
    CHECK(std::bit_cast<float>(vertex[base]) == doctest::Approx(0.2f));
    CHECK(std::bit_cast<float>(vertex[base + 1]) == doctest::Approx(0.3f));
    CHECK(std::bit_cast<float>(vertex[emissive]) == doctest::Approx(0.625f));
    CHECK(std::bit_cast<float>(vertex[emissive + 1]) == doctest::Approx(0.375f));
}

TEST_CASE("glTF color slots override PNG linear gamma before filtering")
{
    auto paths = std::make_shared<TexturePaths>();
    TextureTraits textures(paths, nullptr, TextureResolution::medres);
    GeometryInfo info;
    info.path = "gltf/samplers.gltf";
    auto model = LoadGltf(info, *paths);
    REQUIRE(model);
    for (auto semantic : { cmod::TextureSemantic::DiffuseMap, cmod::TextureSemantic::EmissiveMap })
    {
        TextureInfo texture;
        REQUIRE(textures.getInfo(model->getMaterial(0)->getMap(semantic), texture));
        auto decoded = textures.decode(texture);
        REQUIRE(decoded);
        REQUIRE(decoded->image);
        CHECK(decoded->image->getFormat() == PixelFormat::sRGB);
        texture.flags |= TextureFlags::LinearColorspace;
        auto data = textures.decode(texture);
        REQUIRE(data);
        CHECK(data->image->getFormat() == PixelFormat::RGB);
    }
}

TEST_CASE("glTF oversized sRGB maps average light, not encoded bytes")
{
    for (auto format : { PixelFormat::sRGBA, PixelFormat::RGBA })
    {
        auto image = std::make_unique<Image>(format, 2, 1);
        for (int i = 0; i < 8; ++i)
            image->getPixels()[i] = i < 4 ? std::byte{0} : std::byte{255};
        auto result = fitMeshTexture(std::move(image), 1);
        REQUIRE(result);
        CHECK(result->getFormat() == format);
        for (int i = 0; i < 3; ++i)
            CHECK(std::to_integer<int>(result->getPixels()[i]) == (format == PixelFormat::sRGBA ? 188 : 128));
        CHECK(std::to_integer<int>(result->getPixels()[3]) == 128);
    }
}

TEST_CASE("glTF opaque primitives precede blends even with opaque alpha factors")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/cubesat.gltf";
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    auto material = *model->getMaterial(0);
    material.pbr->blend = true;
    material.opacity = 1.0f;
    model->getMesh(0)->getGroup(0)->materialIndex = model->getMaterialCount();
    model->addMaterial(material);
    model->uniquifyMaterials();
    model->sortMeshes();
    auto last = model->getMeshCount() - 1;
    REQUIRE(last > 0);
    for (unsigned i = 0; i <= last; ++i)
    {
        auto index = model->getMesh(i)->getGroup(0)->materialIndex;
        CHECK(model->getMaterial(index)->pbr->blend == (i == last));
    }
}

TEST_CASE("glTF shared quantized primitives have independent bounds and opaque RGB defaults")
{
    TexturePaths paths;
    GeometryInfo info;
    info.path = "gltf/shared.gltf";
    info.isNormalized = false;
    auto model = LoadGltf(info, paths);
    REQUIRE(model);
    REQUIRE(model->getMeshCount() == 2);
    for (unsigned i = 0; i < 2; ++i)
    {
        const auto* mesh = model->getMesh(i);
        REQUIRE(mesh->getVertexCount() == 3);
        CHECK(mesh->getBoundingBox().center().z() == (i == 0 ? -0.25f : 0.25f));
        const auto& desc = mesh->getVertexDescription();
        auto color = desc.getAttribute(cmod::VertexAttributeSemantic::Color0).offsetWords;
        auto tangent = desc.getAttribute(cmod::VertexAttributeSemantic::Tangent).offsetWords;
        for (auto index : mesh->getGroup(0)->indices)
        {
            REQUIRE(index < mesh->getVertexCount());
            auto* vertex = mesh->getVertexData() + index * mesh->getVertexStrideWords();
            CHECK(std::bit_cast<float>(vertex[tangent + 3]) == -1.0f);
            CHECK(std::bit_cast<float>(vertex[color + 3]) == 1.0f);
            CHECK(std::bit_cast<float>(vertex[color]) == (i == 0 && index == 0 ? 1.0f : 0.0f));
            CHECK(std::bit_cast<float>(vertex[color + 1]) == (i == 0 && index == 2 ? 1.0f : 0.0f));
            CHECK(std::bit_cast<float>(vertex[color + 2]) == (i == 0 && index != 1 ? 0.0f : 0.5f));
        }
    }
}

TEST_CASE("glTF luminance expansion skips padding between rows")
{
    for (auto format : { PixelFormat::sLuminance, PixelFormat::sLumAlpha })
    {
        Image image(format, 3, 2);
        std::fill_n(image.getPixels(), image.getSize(), std::byte{0});
        auto* row = image.getPixelRow(1);
        row[0] = std::byte{123};
        row[1] = std::byte{45};
        auto pixels = image.hasAlpha() ? expandLuminanceAlphaToRGBA(image.getPixels(), 3, 2)
                                       : expandLuminanceToRGBA(image.getPixels(), 3, 2);
        CHECK(std::to_integer<int>(pixels[12]) == 123);
        CHECK(std::to_integer<int>(pixels[15]) == (image.hasAlpha() ? 45 : 255));
    }
}

TEST_CASE("glTF metallic and roughness differences survive material deduplication")
{
    cmod::Model model;
    cmod::Material material;
    material.pbr.emplace();
    model.addMaterial(material);
    material.pbr->metallic = 0;
    model.addMaterial(material);
    material.pbr->roughness = 0.25f;
    model.addMaterial(material);
    model.addMaterial(material);
    model.uniquifyMaterials();
    CHECK(model.getMaterialCount() == 3);
}
