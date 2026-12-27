#pragma once
#include "raylib.h"
#include "vor.hpp"
#include <string>

namespace klib::ui {

inline void drawBoard3x3(const VorData<std::string>& core,
                             const std::string& lastDataRead,
                             int screen_width, int screen_height) {
    const char* labels[9] = {
        "BIN-IN", "READER", "PY-IN",
        "DIGITIZER", "CORE", "VIEWER",
        "PY-OUT", "PRINTER", "AUDIT-OUT"
    };

    int panelX = screen_width - 330;
    DrawRectangle(panelX - 15, 15, 330, screen_height - 30, Color{ 30, 41, 59, 235 });
    DrawRectangleLines(panelX - 15, 15, 330, screen_height - 30, Color{ 56, 189, 248, 180 });

    DrawText("3x3 MACRO-BOARD (I/O)", panelX, 30, 18, SKYBLUE);
    DrawText("1 = Active | 0 = Inactive", panelX, 54, 13, LIGHTGRAY);

    const auto& tel = core.boardTelemetry();
    int cell_size = 88;
    int gridX = panelX + 10;
    int gridY = 85;

    for (int f = 0; f < 3; ++f) {
        for (int c = 0; c < 3; ++c) {
            int idx = f * 3 + c;
            int x = gridX + c * (cell_size + 8);
            int y = gridY + f * (cell_size + 8);
            bool bit = (idx == 4) ? core.isValid() : (tel[idx] > 0 && core.isValid());

            Color background = (idx == 4)
                ? (bit ? Color{ 14, 165, 233, 255 } : Color{ 51, 65, 85, 255 })
                : (bit ? Color{ 16, 185, 129, 220 } : Color{ 30, 41, 59, 255 });

            DrawRectangle(x, y, cell_size, cell_size, background);
            DrawRectangleLines(x, y, cell_size, cell_size, (idx == 4) ? WHITE : GRAY);
            DrawText(labels[idx], x + 6, y + 8, 11, WHITE);
            DrawText(bit ? "1" : "0", x + 36, y + 34, 28, WHITE);
        }
    }

    int infoY = 390;
    uint64_t totalOps = 0;
    for (auto v : tel) totalOps += v;

    DrawText("CORE TELEMETRY:", panelX, infoY, 15, SKYBLUE);
    DrawText(TextFormat("Encrypted RAM: %zu bytes", core.bytesInRAM()), panelX, infoY + 25, 14,
             core.isValid() ? GREEN : GRAY);
    DrawText(TextFormat("Customs: %s", core.isValid() ? "VALIDATED" : "EMPTY / REJECTED"),
             panelX, infoY + 48, 14, core.isValid() ? LIME : ORANGE);
    DrawText(TextFormat("Operations: %llu", static_cast<unsigned long long>(totalOps)),
             panelX, infoY + 71, 14, LIGHTGRAY);

    DrawText("LAST OUTPUT (GET):", panelX, infoY + 130, 15, GOLD);
    DrawRectangle(panelX, infoY + 152, 295, 34, Color{ 15, 23, 42, 255 });
    DrawText(lastDataRead.c_str(), panelX + 10, infoY + 160, 16, WHITE);
}

} // namespace klib::ui
