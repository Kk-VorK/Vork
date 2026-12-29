#include "raylib.h"
#include "vork/core/vor.hpp"
#include "vork/core/viewer_bipyramid.hpp"
#include "vork/core/viewer_board.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

using namespace vork;

static std::string sanitize(std::string s) {
    auto begin = std::find_if_not(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c); });
    auto end = std::find_if_not(s.rbegin(), s.rend(), [](unsigned char c) { return std::isspace(c); }).base();
    s = (begin < end) ? std::string(begin, end) : std::string{};
    if (!s.empty()) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    }
    return s;
}

int main() {
    const int width = 1100, height = 700;
    InitWindow(width, height, "VorCore 3D - Bipyramid and 3x3 Macro-Board");
    SetTargetFPS(60);

    VorData<std::string> core;
    Camera3D camera{ { 4.2f, 2.8f, 4.2f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, 45.0f, CAMERA_PERSPECTIVE };

    std::string input, message = "Type text and press ENTER", output = "---";
    float angle = 0.0f;
    bool rotate = true;

    while (!WindowShouldClose()) {
        int key = GetCharPressed();
        while (key > 0) {
            if (key >= 32 && key <= 125 && input.size() < 28) input.push_back(static_cast<char>(key));
            key = GetCharPressed();
        }
        if (IsKeyPressed(KEY_BACKSPACE) && !input.empty()) input.pop_back();

        if (IsKeyPressed(KEY_ENTER) && !input.empty()) {
            std::string clean = sanitize(input);
            message = (clean.size() >= 2 && core.setter(clean, InputPort::Digitizer))
                ? "[SET + CUSTOMS] Data validated and encrypted in RAM."
                : (core.clearCore(), "[CUSTOMS] Rejected (min 2 letters).");
            input.clear();
        }
        if (IsKeyPressed(KEY_F2)) {
            std::string tmp;
            message = core.getter(tmp, OutputPort::Viewer) ? (output = tmp, "[GET] Decrypted in Viewer.") : "[GET] Empty.";
        }
        if (IsKeyPressed(KEY_F4)) { core.clearCore(); output = "---"; message = "[NULLER] RAM cleared."; }
        if (IsKeyPressed(KEY_DELETE)) { core.safeDestructor(); output = "---"; message = "[DESTRUCTOR] Released."; }
        if (IsKeyPressed(KEY_SPACE)) rotate = !rotate;

        if (rotate) {
            angle += 0.45f * GetFrameTime();
            camera.position.x = 4.6f * std::cos(angle);
            camera.position.z = 4.6f * std::sin(angle);
        }

        BeginDrawing();
        ClearBackground(Color{ 15, 23, 42, 255 });

        ui::drawBipyramid3D(core, camera);
        ui::drawBoard3x3(core, output, width, height);

        DrawRectangle(15, height - 110, width - 360, 95, Color{ 30, 41, 59, 235 });
        DrawText(("DIGITIZER > " + input + "_").c_str(), 28, height - 96, 16, WHITE);
        DrawText("[ENTER] Set  [F2] Get  [F4] Nuller  [DEL] Destructor  [SPACE] Rotate", 28, height - 62, 12, LIGHTGRAY);
        DrawText(message.c_str(), 28, height - 38, 13, YELLOW);
        EndDrawing();
    }
    CloseWindow();
    return 0;
}
