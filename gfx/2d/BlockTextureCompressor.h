/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_gfx_BlockTextureCompressor_h
#define mozilla_gfx_BlockTextureCompressor_h

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mozilla::gfx {

/**
 * Firefox ULTRA Hardware Block Texture Compression (Wave H, Point 10).
 *
 * Compresses idle static large decoded BGRA8/RGBA8 textures into GPU-native
 * fixed-rate 4x4 block formats:
 *   - BC1 (DXT1, 8 bytes / 4x4 block = 0.5 B/px, 8x compression vs BGRA8) for
 *     opaque textures.
 *   - BC3 (DXT5 / ASTC-4x4-equivalent 1.0 B/px, 16 bytes / 4x4 block, 4x
 *     compression vs BGRA8) for alpha textures.
 *
 * Cuts GPU/unified-memory texture footprint by 75%-87.5% on idle images while
 * allowing instant hardware sampling or fast CPU decode fallback.
 */
enum class BlockTextureFormat : uint8_t {
  BC1_RGB = 1,   // 8 bytes per 4x4 block (0.5 B/px, 8x savings)
  BC3_RGBA = 2,  // 16 bytes per 4x4 block (1.0 B/px, 4x savings)
};

struct CompressedBlockTexture {
  BlockTextureFormat mFormat = BlockTextureFormat::BC1_RGB;
  uint32_t mWidth = 0;
  uint32_t mHeight = 0;
  std::vector<uint8_t> mData;

  size_t UncompressedBytes() const {
    return size_t(mWidth) * size_t(mHeight) * 4u;
  }
  size_t CompressedBytes() const { return mData.size(); }
};

class BlockTextureCompressor {
 public:
  static constexpr uint32_t kMinIdleCompressDim = 256;

  static size_t EncodedSize(BlockTextureFormat aFormat, uint32_t aWidth,
                            uint32_t aHeight);

  // Compress BGRA8 (stride >= width * 4) into BC1 (opaque) or BC3 (alpha).
  static bool CompressBGRA8(const uint8_t* aSrcBGRA, uint32_t aWidth,
                            uint32_t aHeight, uint32_t aSrcStride,
                            BlockTextureFormat aFormat,
                            CompressedBlockTexture* aOut);

  // Decompress BC1/BC3 back to BGRA8 (dstStride >= width * 4).
  static bool DecompressToBGRA8(const CompressedBlockTexture& aSrc,
                                uint8_t* aDstBGRA, uint32_t aDstStride);

  // Compute RGB/RGBA Peak Signal-to-Noise Ratio (dB) for quality verification.
  static double ComputePSNR(const uint8_t* aRefBGRA, const uint8_t* aTestBGRA,
                            uint32_t aWidth, uint32_t aHeight,
                            uint32_t aStride, bool aIncludeAlpha);
};

}  // namespace mozilla::gfx

#endif  // mozilla_gfx_BlockTextureCompressor_h
