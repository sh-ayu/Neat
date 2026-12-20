// Host test for the pure camera math: g++ -std=c++20 -I src tests/ProjectionTest.cpp && ./a.out
#include "RenderView.hpp"

#include <cstdio>
#include <cstdlib>

using namespace neat::android;

static int failures = 0;
static void check(bool ok, char const* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}
static bool near(float a, float b, float tolerance = 1e-3f) { return std::abs(a - b) <= tolerance; }

int main() {
    // Yaw 0 looks toward +Z; positive yaw turns toward -X; positive pitch looks down.
    auto basis = basisFromRotation(0, 0, false);
    check(basis && near(basis->forward.z, 1) && near(basis->forward.x, 0), "yaw 0 faces +Z");
    basis = basisFromRotation(0, 90, false);
    check(basis && near(basis->forward.x, -1), "yaw 90 faces -X");
    basis = basisFromRotation(30, 0, false);
    check(basis && basis->forward.y < 0, "positive pitch looks down");
    auto front = basisFromRotation(30, 0, true);
    check(front && near(front->forward.z, -1, 0.2f) && front->forward.y > 0, "front view looks back at the player");
    check(!basisFromRotation(90, 0, false), "straight down has no basis");

    basis = basisFromRotation(0, 0, false);
    auto centre = project({0, 0, 5}, *basis, 70, 800, 450);
    check(centre && near(centre->x, 400) && near(centre->y, 225) && near(centre->depth, 5), "point ahead is centred");
    auto above = project({0, 1, 5}, *basis, 70, 800, 450);
    check(above && above->y < 225, "higher point is higher on screen");
    auto right = project({-1, 0, 5}, *basis, 70, 800, 450);
    check(right && right->x > 400, "-X is to the right when facing +Z");
    check(!project({0, 0, -5}, *basis, 70, 800, 450), "point behind is hidden");
    check(!project({50, 0, 5}, *basis, 70, 800, 450), "point outside the view is hidden");

    check(near(labelScale(450, 70, 0.5f), 0.94f), "near labels clamp to 0.94");
    check(near(labelScale(450, 70, 100), 0.62f), "far labels clamp to 0.62");
    auto full = healthColor(1), empty = healthColor(0);
    check(full.g > full.r && empty.r > empty.g, "green at full health, red when empty");

    RenderView frame{};
    frame.projection[0] = 0.803333f;
    frame.projection[5] = 1.428148f;
    frame.projection[11] = -1;
    check(!frame.valid(), "reject empty view");
    for (int i = -180; i <= 180; i += 3) {
        auto const c = *basisFromRotation(15, float(i), false);
        auto [f,r,u] = c;
        frame.view = {r.x,u.x,-f.x,0, r.y,u.y,-f.y,0, r.z,u.z,-f.z,0, 0,0,0,1};
        Matrix inverse{r.x,r.y,r.z,0, u.x,u.y,u.z,0, -f.x,-f.y,-f.z,0, 0,0,0,1};
        auto live = inverseBasis(inverse);
        auto fast = live ? project(f*10, *live, 70, 1920, 1080) : std::nullopt;
        check(fast && near(fast->x,960) && near(fast->y,540), "inverse view follows rapid turns");
        inverse[3] = 1;
        check(!inverseBasis(inverse), "invalid inverse discarded");
        check(frame.valid(), "frame accepted");
        auto center = frame.screen(f*10, 1920, 1080);
        check(center && near(center->x,960) && near(center->y,540), "fast turn follows frame");
        check(!frame.screen(f*(-10),1920,1080), "behind camera");
        auto side = frame.screen(f*10+r+u,1920,1080);
        check(side && near(side->x,1037.12f,0.01f) && near(side->y,462.88f,0.01f), "offset projection");
    }
    frame.projection[11] = 0;
    check(!frame.valid(), "reject UI projection");
    frame.projection[11] = -1;
    frame.view[0] = NAN;
    check(!frame.valid(), "reject non-finite view");
    if (failures) return EXIT_FAILURE;
    std::printf("ProjectionTest: all checks passed\n");
}
