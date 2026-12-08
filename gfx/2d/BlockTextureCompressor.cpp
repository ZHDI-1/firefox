/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "BlockTextureCompressor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mozilla::gfx {

namespace {

inline uint16_t PackRGB565(uint8_t r, uint8_t g, uint8_t b) {
  return uint16_t(((uint16_t(r) & 0xF8u) << 8) | ((uint16_t(g) & 0xFCu) << 3) |
                  (uint16_t(b) >> 3));
}

inline void UnpackRGB565(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b) {
  uint8_t r5 = uint8_t((c >> 11) & 0x1Fu);
  uint8_t g6 = uint8_t((c >> 5) & 0x3Fu);
  uint8_t b5 = uint8_t(c & 0x1Fu);
  r = uint8_t((r5 << 3) | (r5 >> 2));
  g = uint8_t((g6 << 2) | (g6 >> 4));
  b = uint8_t((b5 << 3) | (b5 >> 2));
}

inline int ColorDistSq(uint8_t r0, uint8_t g0, uint8_t b0, uint8_t r1,
                       uint8_t g1, uint8_t b1) {
  int dr = int(r0) - int(r1);
  int dg = int(g0) - int(g1);
  int db = int(b0) - int(b1);
  return dr * dr + dg * dg + db * db;
}

void EncodeBC1Block(const uint8_t blockBGRA[16][4], uint8_t out[8]) {
  // Bounding-box min/max color endpoints (fast & high PSNR on natural/UI tiles).
  uint8_t minR = 255, minG = 255, minB = 255;
  uint8_t maxR = 0, maxG = 0, maxB = 0;
  for (int i = 0; i < 16; ++i) {
    uint8_t b = blockBGRA[i][0];
    uint8_t g = blockBGRA[i][1];
    uint8_t r = blockBGRA[i][2];
    minR = std::min(minR, r);
    minG = std::min(minG, g);
    minB = std::min(minB, b);
    maxR = std::max(maxR, r);
    maxG = std::max(maxG, g);
    maxB = std::max(maxB, b);
  }

  // Slight inset (1/16) reduces outlier distortion on smooth gradients.
  uint8_t insetR = (maxR - minR) >> 4;
  uint8_t insetG = (maxG - minG) >> 4;
  uint8_t insetB = (maxB - minB) >> 4;
  minR = uint8_t(minR + insetR);
  minG = uint8_t(minG + insetG);
  minB = uint8_t(minB + insetB);
  maxR = uint8_t(maxR - insetR);
  maxG = uint8_t(maxG - insetG);
  maxB = uint8_t(maxB - insetB);

  uint16_t c0 = PackRGB565(maxR, maxG, maxB);
  uint16_t c1 = PackRGB565(minR, minG, minB);
  if (c0 < c1) {
    std::swap(c0, c1);
  } else if (c0 == c1 && c0 > 0) {
    // Keep 4-color opaque mode (c0 > c1) when non-black.
    c1 = uint16_t(c0 - 1);
  }

  uint8_t pal[4][3];
  UnpackRGB565(c0, pal[0][0], pal[0][1], pal[0][2]);
  UnpackRGB565(c1, pal[1][0], pal[1][1], pal[1][2]);
  if (c0 > c1) {
    for (int ch = 0; ch < 3; ++ch) {
      pal[2][ch] = uint8_t((2 * int(pal[0][ch]) + int(pal[1][ch]) + 1) / 3);
      pal[3][ch] = uint8_t((int(pal[0][ch]) + 2 * int(pal[1][ch]) + 1) / 3);
    }
  } else {
    for (int ch = 0; ch < 3; ++ch) {
      pal[2][ch] = uint8_t((int(pal[0][ch]) + int(pal[1][ch])) / 2);
      pal[3][ch] = pal[0][ch];
    }
  }

  uint32_t indices = 0;
  for (int i = 0; i < 16; ++i) {
    uint8_t b = blockBGRA[i][0];
    uint8_t g = blockBGRA[i][1];
    uint8_t r = blockBGRA[i][2];
    int bestIdx = 0;
    int bestDist = ColorDistSq(r, g, b, pal[0][0], pal[0][1], pal[0][2]);
    for (int k = 1; k < 4; ++k) {
      int d = ColorDistSq(r, g, b, pal[k][0], pal[k][1], pal[k][2]);
      if (d < bestDist) {
        bestDist = d;
        bestIdx = k;
      }
    }
    indices |= (uint32_t(bestIdx) << (2 * i));
  }

  out[0] = uint8_t(c0 & 0xFFu);
  out[1] = uint8_t(c0 >> 8);
  out[2] = uint8_t(c1 & 0xFFu);
  out[3] = uint8_t(c1 >> 8);
  out[4] = uint8_t(indices & 0xFFu);
  out[5] = uint8_t((indices >> 8) & 0xFFu);
  out[6] = uint8_t((indices >> 16) & 0xFFu);
  out[7] = uint8_t((indices >> 24) & 0xFFu);
}

void DecodeBC1Block(const uint8_t in[8], uint8_t blockBGRA[16][4]) {
  uint16_t c0 = uint16_t(in[0]) | (uint16_t(in[1]) << 8);
  uint16_t c1 = uint16_t(in[2]) | (uint16_t(in[3]) << 8);
  uint32_t indices = uint32_t(in[4]) | (uint32_t(in[5]) << 8) |
                     (uint32_t(in[6]) << 16) | (uint32_t(in[7]) << 24);

  uint8_t pal[4][3];
  UnpackRGB565(c0, pal[0][0], pal[0][1], pal[0][2]);
  UnpackRGB565(c1, pal[1][0], pal[1][1], pal[1][2]);
  if (c0 > c1) {
    for (int ch = 0; ch < 3; ++ch) {
      pal[2][ch] = uint8_t((2 * int(pal[0][ch]) + int(pal[1][ch]) + 1) / 3);
      pal[3][ch] = uint8_t((int(pal[0][ch]) + 2 * int(pal[1][ch]) + 1) / 3);
    }
  } else {
    for (int ch = 0; ch < 3; ++ch) {
      pal[2][ch] = uint8_t((int(pal[0][ch]) + int(pal[1][ch])) / 2);
      pal[3][ch] = 0;
    }
  }

  for (int i = 0; i < 16; ++i) {
    uint32_t idx = (indices >> (2 * i)) & 0x3u;
    blockBGRA[i][0] = pal[idx][2];  // B
    blockBGRA[i][1] = pal[idx][1];  // G
    blockBGRA[i][2] = pal[idx][0];  // R
    blockBGRA[i][3] = 255;          // A
  }
}

void EncodeBC3AlphaBlock(const uint8_t blockBGRA[16][4], uint8_t out[8]) {
  uint8_t minA = 255, maxA = 0;
  for (int i = 0; i < 16; ++i) {
    minA = std::min(minA, blockBGRA[i][3]);
    maxA = std::max(maxA, blockBGRA[i][3]);
  }
  uint8_t a0 = maxA;
  uint8_t a1 = minA;
  if (a0 == a1 && a0 > 0) {
    a1 = uint8_t(a0 - 1);
  }

  uint8_t pal[8];
  pal[0] = a0;
  pal[1] = a1;
  if (a0 > a1) {
    for (int k = 1; k <= 6; ++k) {
      pal[1 + k] = uint8_t(((7 - k) * int(a0) + k * int(a1) + 3) / 7);
    }
  } else {
    for (int k = 1; k <= 4; ++k) {
      pal[1 + k] = uint8_t(((5 - k) * int(a0) + k * int(a1) + 2) / 5);
    }
    pal[6] = 0;
    pal[7] = 255;
  }

  uint64_t bits = 0;
  for (int i = 0; i < 16; ++i) {
    int a = blockBGRA[i][3];
    int bestIdx = 0;
    int bestDiff = std::abs(a - int(pal[0]));
    for (int k = 1; k < 8; ++k) {
      int d = std::abs(a - int(pal[k]));
      if (d < bestDiff) {
        bestDiff = d;
        bestIdx = k;
      }
    }
    bits |= (uint64_t(bestIdx) << (3 * i));
  }

  out[0] = a0;
  out[1] = a1;
  for (int b = 0; b < 6; ++b) {
    out[2 + b] = uint8_t((bits >> (8 * b)) & 0xFFu);
  }
}

void DecodeBC3AlphaBlock(const uint8_t in[8], uint8_t blockBGRA[16][4]) {
  uint8_t a0 = in[0];
  uint8_t a1 = in[1];
  uint8_t pal[8];
  pal[0] = a0;
  pal[1] = a1;
  if (a0 > a1) {
    for (int k = 1; k <= 6; ++k) {
      pal[1 + k] = uint8_t(((7 - k) * int(a0) + k * int(a1) + 3) / 7);
    }
  } else {
    for (int k = 1; k <= 4; ++k) {
      pal[1 + k] = uint8_t(((5 - k) * int(a0) + k * int(a1) + 2) / 5);
    }
    pal[6] = 0;
    pal[7] = 255;
  }

  uint64_t bits = 0;
  for (int b = 0; b < 6; ++b) {
    bits |= (uint64_t(in[2 + b]) << (8 * b));
  }
  for (int i = 0; i < 16; ++i) {
    uint32_t idx = uint32_t((bits >> (3 * i)) & 0x7u);
    blockBGRA[i][3] = pal[idx];
  }
}

}  // namespace

/* static */
size_t BlockTextureCompressor::EncodedSize(BlockTextureFormat aFormat,
                                           uint32_t aWidth, uint32_t aHeight) {
  size_t bx = (size_t(aWidth) + 3u) / 4u;
  size_t by = (size_t(aHeight) + 3u) / 4u;
  size_t bytesPerBlock = (aFormat == BlockTextureFormat::BC1_RGB) ? 8u : 16u;
  return bx * by * bytesPerBlock;
}

/* static */
bool BlockTextureCompressor::CompressBGRA8(const uint8_t* aSrcBGRA,
                                           uint32_t aWidth, uint32_t aHeight,
                                           uint32_t aSrcStride,
                                           BlockTextureFormat aFormat,
                                           CompressedBlockTexture* aOut) {
  if (!aSrcBGRA || !aOut || aWidth == 0 || aHeight == 0 ||
      aSrcStride < aWidth * 4u) {
    return false;
  }
  const uint32_t bx = (aWidth + 3u) / 4u;
  const uint32_t by = (aHeight + 3u) / 4u;
  const size_t blockBytes = (aFormat == BlockTextureFormat::BC1_RGB) ? 8u : 16u;

  aOut->mFormat = aFormat;
  aOut->mWidth = aWidth;
  aOut->mHeight = aHeight;
  aOut->mData.resize(size_t(bx) * size_t(by) * blockBytes);

  uint8_t* dst = aOut->mData.data();
  for (uint32_t ty = 0; ty < by; ++ty) {
    for (uint32_t tx = 0; tx < bx; ++tx) {
      uint8_t block[16][4];
      for (uint32_t py = 0; py < 4; ++py) {
        uint32_t sy = std::min(ty * 4u + py, aHeight - 1u);
        const uint8_t* row = aSrcBGRA + size_t(sy) * aSrcStride;
        for (uint32_t px = 0; px < 4; ++px) {
          uint32_t sx = std::min(tx * 4u + px, aWidth - 1u);
          std::memcpy(block[py * 4 + px], row + size_t(sx) * 4u, 4);
        }
      }
      if (aFormat == BlockTextureFormat::BC1_RGB) {
        EncodeBC1Block(block, dst);
      } else {
        EncodeBC3AlphaBlock(block, dst);
        EncodeBC1Block(block, dst + 8);
      }
      dst += blockBytes;
    }
  }
  return true;
}

/* static */
bool BlockTextureCompressor::DecompressToBGRA8(
    const CompressedBlockTexture& aSrc, uint8_t* aDstBGRA,
    uint32_t aDstStride) {
  if (!aDstBGRA || aSrc.mWidth == 0 || aSrc.mHeight == 0 ||
      aDstStride < aSrc.mWidth * 4u) {
    return false;
  }
  const size_t expected =
      EncodedSize(aSrc.mFormat, aSrc.mWidth, aSrc.mHeight);
  if (aSrc.mData.size() < expected) {
    return false;
  }
  const uint32_t bx = (aSrc.mWidth + 3u) / 4u;
  const uint32_t by = (aSrc.mHeight + 3u) / 4u;
  const size_t blockBytes =
      (aSrc.mFormat == BlockTextureFormat::BC1_RGB) ? 8u : 16u;

  const uint8_t* src = aSrc.mData.data();
  for (uint32_t ty = 0; ty < by; ++ty) {
    for (uint32_t tx = 0; tx < bx; ++tx) {
      uint8_t block[16][4];
      if (aSrc.mFormat == BlockTextureFormat::BC1_RGB) {
        DecodeBC1Block(src, block);
      } else {
        DecodeBC1Block(src + 8, block);
        DecodeBC3AlphaBlock(src, block);
      }
      for (uint32_t py = 0; py < 4; ++py) {
        uint32_t dy = ty * 4u + py;
        if (dy >= aSrc.mHeight) {
          continue;
        }
        uint8_t* row = aDstBGRA + size_t(dy) * aDstStride;
        for (uint32_t px = 0; px < 4; ++px) {
          uint32_t dx = tx * 4u + px;
          if (dx >= aSrc.mWidth) {
            continue;
          }
          std::memcpy(row + size_t(dx) * 4u, block[py * 4 + px], 4);
        }
      }
      src += blockBytes;
    }
  }
  return true;
}

/* static */
double BlockTextureCompressor::ComputePSNR(const uint8_t* aRefBGRA,
                                           const uint8_t* aTestBGRA,
                                           uint32_t aWidth, uint32_t aHeight,
                                           uint32_t aStride,
                                           bool aIncludeAlpha) {
  const int channels = aIncludeAlpha ? 4 : 3;
  double sse = 0.0;
  for (uint32_t y = 0; y < aHeight; ++y) {
    const uint8_t* rRow = aRefBGRA + size_t(y) * aStride;
    const uint8_t* tRow = aTestBGRA + size_t(y) * aStride;
    for (uint32_t x = 0; x < aWidth; ++x) {
      for (int c = 0; c < channels; ++c) {
        double diff = double(rRow[x * 4 + c]) - double(tRow[x * 4 + c]);
        sse += diff * diff;
      }
    }
  }
  double count = double(aWidth) * double(aHeight) * double(channels);
  if (sse == 0.0) {
    return 99.0;
  }
  double mse = sse / count;
  return 10.0 * std::log10((255.0 * 255.0) / mse);
}

}  // namespace mozilla::gfx
