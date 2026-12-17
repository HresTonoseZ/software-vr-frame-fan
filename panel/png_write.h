// Minimal PNG writer (RGBA8, uncompressed deflate) for panel snapshots.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

// `rgba` is top row first, width*height*4 bytes.
bool write_png(const std::string& path, const std::vector<uint8_t>& rgba, int width, int height);
