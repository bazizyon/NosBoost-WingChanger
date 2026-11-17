#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace Render {
    struct Sheet {
        int Width = 0;
        int Height = 0;
        std::vector<uint32_t> Pixels;
        void Reset(int W, int H) {
            Width = W;
            Height = H;
            Pixels.assign(static_cast<size_t>(W) * H, 0);
        }
    };

    using Overrides = std::map<uint32_t, std::string>;

    bool Open();
    int LoopMs(int Effect);
    bool Draw(int Effect, const Overrides& Textures, Sheet& Out, int First, int Count, int Columns, int CellW, int CellH,
              int LoopMs, float Fill = 0.92f);
    void ForgetTextures();
    std::vector<uint8_t> EncodePng(const Sheet& Image);
}
