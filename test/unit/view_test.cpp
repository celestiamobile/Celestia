// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <memory>

#include <doctest.h>

#include <celestia/view.h>

TEST_CASE("Standalone views retain their normalized bounds")
{
    celestia::View view(celestia::View::ViewWindow, nullptr, 0.5f, 0, 0.5f, 1);
    const std::array expected{ 400, 0, 400, 600 };
    CHECK(view.pixelViewport(800, 600) == expected);

    celestia::View lower(celestia::View::ViewWindow, nullptr, 0, 0, 0.5f, 0.5f);
    celestia::View upper(celestia::View::ViewWindow, nullptr, 0.5f, 0.5f, 0.5f, 0.5f);
    auto a = lower.pixelViewport(1005, 751);
    auto b = upper.pixelViewport(1005, 751);
    CHECK(a[2] == b[0]);
    CHECK(a[3] == b[1]);
    CHECK(b[0] + b[2] == 1005);
    CHECK(b[1] + b[3] == 751);
}

TEST_CASE("Removing a split restores the exact parent extent")
{
    using celestia::View;
    View first(View::ViewWindow, nullptr, 0, 0, 1, 1);
    View *split, *sibling;
    first.split(View::VerticalSplit, nullptr, 0.35f, &split, &sibling);
    auto* removed = sibling;
    first.split(View::VerticalSplit, nullptr, 0.5f, &split, &sibling);
    std::unique_ptr<View> inner(split), middle(sibling);
    REQUIRE(View::remove(removed) == inner.get());
    auto viewport = middle->pixelViewport(1024, 768);
    CHECK(viewport[0] + viewport[2] == 1024);
}

TEST_CASE("Nested views share pixel boundaries on odd-sized outputs")
{
    using celestia::View;
    for (auto direction : { View::VerticalSplit, View::HorizontalSplit })
    {
        View first(View::ViewWindow, nullptr, 0, 0, 1, 1);
        View *split, *sibling;
        first.split(direction, nullptr, 0.7f, &split, &sibling);
        std::unique_ptr<View> outer(split), last(sibling);
        first.split(direction, nullptr, 0.205f, &split, &sibling);
        std::unique_ptr<View> inner(split), middle(sibling);

        const auto axis = direction == View::VerticalSplit ? 0 : 1;
        int edge = 0;
        for (auto* view : { &first, middle.get(), last.get() })
        {
            auto viewport = view->pixelViewport(1005, 1005);
            CHECK(viewport[axis] == edge);
            CHECK(viewport[axis + 2] > 0);
            edge += viewport[axis + 2];
        }
        CHECK(edge == 1005);
    }
}
