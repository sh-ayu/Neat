// Host test for the pure camera math: g++ -std=c++20 -I src tests/ProjectionTest.cpp && ./a.out
#include "Projection.hpp"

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

    if (failures) return EXIT_FAILURE;
    std::printf("ProjectionTest: all checks passed\n");
}
