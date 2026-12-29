#include <raylib.h>
#include <array>
#include <string>
#include "vork/sys/vortex.hpp"

Vector3 toRaylib(const vork::R3& v) {
    return Vector3{
        static_cast<float>(v.x().value()),
        static_cast<float>(v.z().value()),
        static_cast<float>(v.y().value())
    };
}

int main() {
    vork::VorData<std::string> vor;
    auto coords = vork::VorData<std::string>::octahedronGeometry(2.5);

    const std::array<const char*, 9> labels = {
        "0: Constructor (N Pole)", "1: Digitizer", "2: Reader",
        "3: N Eq.", "4: S Eq.", "5: Viewer",
        "6: Printer", "7: Nuller (Center)", "8: Destructor (S Pole)"
    };

    InitWindow(1024, 768, "vork::VorData - 3D State Octahedron");
    SetTargetFPS(30);

    Camera3D camera{};
    camera.position   = Vector3{ 6.0f, 5.0f, 6.0f };
    camera.target     = Vector3{ 0.0f, 0.0f, 0.0f };
    camera.up         = Vector3{ 0.0f, 1.0f, 0.0f };
    camera.fovy       = 45.0f;
    camera.projection = CAMERA_PERSPECTIVE;

    while (!WindowShouldClose()) {
        if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) {
            UpdateCamera(&camera, CAMERA_FREE);
        }

        // Interactive keyboard controls to trigger Vor states
        if (IsKeyPressed(KEY_ONE))   { vor.turnAllOff(); vor.constructor(); }
        if (IsKeyPressed(KEY_TWO))   { vor.turnAllOff(); vor.assign("Raspi5_VORK"); }
        if (IsKeyPressed(KEY_THREE)) { vor.viewer(); }
        if (IsKeyPressed(KEY_FOUR))  { vor.printer("/tmp/vortice_out.txt"); }
        if (IsKeyPressed(KEY_FIVE))  { vor.turnAllOff(); vor.nuller(); }
        if (IsKeyPressed(KEY_SIX))   { vor.turnAllOff(); vor.destructor(); }

        BeginDrawing();
        ClearBackground(Color{ 18, 20, 28, 255 });

        BeginMode3D(camera);
            DrawGrid(12, 1.0f);

            // Structural edges from the Center (7) and Poles (0, 8) to the equator
            for (std::size_t i = 1; i <= 6; ++i) {
                DrawLine3D(toRaylib(coords[0]), toRaylib(coords[i]), DARKGRAY);
                DrawLine3D(toRaylib(coords[8]), toRaylib(coords[i]), DARKGRAY);
                DrawLine3D(toRaylib(coords[7]), toRaylib(coords[i]), Color{ 50, 60, 80, 255 });
            }

            // Draws the 9 nodes: lit in gold/cyan, off in dark gray
            for (std::size_t i = 0; i < 9; ++i) {
                bool active = vor.isActive(i);
                Color c = active ? (i == 7 ? ORANGE : SKYBLUE) : Color{ 70, 75, 90, 255 };
                float r = active ? 0.28f : 0.16f;
                DrawSphere(toRaylib(coords[i]), r, c);
            }
        EndMode3D();

        DrawText("Keys: [1] Constructor  [2] Assign  [3] Viewer  [4] Printer  [5] Nuller  [6] Destructor", 20, 20, 17, RAYWHITE);
        for (std::size_t i = 0; i < 9; ++i) {
            Color tc = vor.isActive(i) ? GREEN : GRAY;
            DrawText(labels[i], 20, 55 + static_cast<int>(i) * 22, 16, tc);
        }

        EndDrawing();
    }

    CloseWindow();
    return 0;
}
