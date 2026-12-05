// Dumps the four tile GLYPHS (white-on-transparent alpha) to glyphs.pgm (4 across). g++ -std=c++20 test_icons.cpp
#include "PullIconTex.h"
#include <cstdio>
int main(int argc, char** argv) {
    const int W = pullicon::TEX * 4, H = pullicon::TEX;
    std::vector<unsigned char> img((size_t)W * H);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
        img[(size_t)y * W + x] = (unsigned char)(pullicon::tilePixels(x / pullicon::TEX)[(size_t)y * pullicon::TEX + x % pullicon::TEX] & 255);
    FILE* f = std::fopen(argc > 1 ? argv[1] : "glyphs.pgm", "wb");
    std::fprintf(f, "P5\n%d %d\n255\n", W, H); std::fwrite(img.data(), 1, img.size(), f); std::fclose(f);
    return 0;
}
