#pragma once
// World-space block outlines. Signatures, offsets and render approach are from
// BedrockTools (MIT, Copyright (c) 2026 RadiantByte): github.com/QYCottage/BedrockTools
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <pl/memory/Hook.hpp>
#include <pl/memory/Signature.hpp>
#include <vector>

namespace ls::holo {
struct Box { int x, y, z; uint32_t color; };
using Boxes = std::vector<Box>;

inline std::mutex mutex;
inline std::shared_ptr<const Boxes> boxes;
inline float camera[3];
inline bool seen = false; // true once a world frame has been rendered

using Begin = void (*)(void *, void *, int, int, int);
using Color = void (*)(void *, float, float, float, float);
using Vertex = void (*)(void *, float, float, float);
using Mesh = void (*)(void *, void *, void *, char *);
using Render = void (*)(void *, void *, void *);
inline uintptr_t address[5];
inline Render original = nullptr;
inline bool hooked = false;

template <class T> T &field(void *base, size_t offset) {
  return *reinterpret_cast<T *>(static_cast<std::byte *>(base) + offset);
}

inline void draw(void *levelRenderer, void *screen) {
  if (!levelRenderer || !screen) return;
  void *player = field<void *>(levelRenderer, 0x440);
  if (!player) return;
  std::shared_ptr<const Boxes> list;
  float cam[3];
  {
    std::lock_guard g(mutex);
    std::memcpy(camera, static_cast<std::byte *>(player) + 0x61C, sizeof(camera));
    std::memcpy(cam, camera, sizeof(cam));
    seen = true;
    list = boxes;
  }
  if (!list) return;
  void *tess = field<void *>(screen, 0xB0);
  auto *shader = field<std::byte *>(screen, 0x30);
  auto *material = static_cast<std::byte *>(player) + 0x1090;
  if (!tess || !shader || !field<void *>(material, 0)) return;

  Boxes near; // only nearby blocks, to protect the frame rate
  for (const auto &b : *list) {
    const float dx = b.x - cam[0], dy = b.y - cam[1], dz = b.z - cam[2];
    if (dx * dx + dy * dy + dz * dz < 32.0f * 32.0f) near.push_back(b);
    if (near.size() == 2000) break;
  }
  if (near.empty()) return;

  float saved[4];
  const float white[4] = {1, 1, 1, 1};
  std::memcpy(saved, shader, sizeof(saved));
  std::memcpy(shader, white, sizeof(white));
  shader[0x10] = std::byte{1};

  const auto color = reinterpret_cast<Color>(address[2]);
  const auto vertex = reinterpret_cast<Vertex>(address[3]);
  reinterpret_cast<Begin>(address[1])(tess, nullptr, 4, int(near.size()) * 24, 0); // 4 = lines
  for (const auto &b : near) {
    color(tess, ((b.color >> 16) & 255) / 255.0f, ((b.color >> 8) & 255) / 255.0f,
          (b.color & 255) / 255.0f, 1.0f);
    const float p[3] = {b.x - cam[0], b.y - cam[1], b.z - cam[2]};
    // 12 edges: from each corner, step along every axis whose bit is still 0.
    for (int c = 0; c < 8; ++c)
      for (int bit = 1; bit < 8; bit <<= 1) {
        if (c & bit) continue;
        for (int end : {c, c | bit})
          vertex(tess, p[0] + 0.05f + 0.9f * !!(end & 1), p[1] + 0.05f + 0.9f * !!(end & 2),
                 p[2] + 0.05f + 0.9f * !!(end & 4));
      }
  }
  alignas(8) char data[0x58]{};
  reinterpret_cast<Mesh>(address[4])(screen, tess, material, data);

  // Ghost faces: see-through quads drawn with the block selection overlay material.
  auto *overlay = static_cast<std::byte *>(player) + 0x1030;
  if (field<void *>(overlay, 0)) {
    // Corner numbers per face; bit 0 = +X, bit 1 = +Y, bit 2 = +Z.
    static const int faces[6][4] = {{0, 1, 3, 2}, {4, 6, 7, 5}, {0, 4, 5, 1},
                                    {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 5, 7, 3}};
    reinterpret_cast<Begin>(address[1])(tess, nullptr, 1, int(near.size()) * 48, 0); // 1 = quads
    for (const auto &b : near) {
      color(tess, ((b.color >> 16) & 255) / 255.0f, ((b.color >> 8) & 255) / 255.0f,
            (b.color & 255) / 255.0f, 0.35f);
      auto corner = [&](int c) {
        vertex(tess, b.x - cam[0] + 0.05f + 0.9f * !!(c & 1), b.y - cam[1] + 0.05f + 0.9f * !!(c & 2),
               b.z - cam[2] + 0.05f + 0.9f * !!(c & 4));
      };
      for (const auto &face : faces) {
        for (int i = 0; i < 4; ++i) corner(face[i]);
        for (int i = 3; i >= 0; --i) corner(face[i]); // both sides visible
      }
    }
    alignas(8) char faceData[0x58]{};
    reinterpret_cast<Mesh>(address[4])(screen, tess, overlay, faceData);
  }

  std::memcpy(shader, saved, sizeof(saved));
  shader[0x10] = std::byte{1};
}

inline void render(void *levelRenderer, void *screen, void *view) {
  original(levelRenderer, screen, view);
  draw(levelRenderer, screen);
}

// Call early so other mods have not yet patched the functions. Safe to repeat.
inline const char *resolve() {
  static const char *const patterns[5] = {
      "? ? ? D1 ? ? ? FD ? ? ? 6D ? ? ? 6D ? ? ? 6D ? ? ? A9 ? ? ? F9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 57 D0 3B D5 F3 03 00 AA",
      "? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 FD 03 00 91 ? ? ? 39 ? ? ? 39 08 01 09 2A",
      "? ? ? 52 ? ? ? 39 04 01 27 1E 00 08 24 1E 21 08 24 1E 42 08 24 1E 63 08 24 1E 08 00 38 1E",
      "? ? ? A9 FD 43 01 91 5B D0 3B D5 68 17 40 F9 E8 17 00 F9 08 90 42 B9 09 94 42 B9 1F 01 09 6B",
      "? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 FD 03 00 91 ? ? ? D1 57 D0 3B D5 F6 03 00 AA E0 03 01 AA ? ? ? F9 F4 03 03 AA F5 03 02 AA"};
  static const char *const names[5] = {"RenderLevel", "TessBegin", "TessColor", "TessVertex", "RenderMesh"};
  for (int i = 0; i < 5; ++i) {
    if (!address[i]) {
      address[i] = pl::memory::resolveSignature(patterns[i], "libminecraftpe.so");
      if (address[i] && i == 3) address[i] -= 32;
    }
    if (!address[i]) return names[i];
  }
  return nullptr;
}

inline bool install() {
  if (!hooked)
    hooked = pl::memory::hook(reinterpret_cast<pl::memory::FuncPtr>(address[0]),
                              reinterpret_cast<pl::memory::FuncPtr>(&render),
                              reinterpret_cast<pl::memory::FuncPtr *>(&original)) == 0;
  return hooked;
}

inline void remove() {
  if (hooked)
    pl::memory::unhook(reinterpret_cast<pl::memory::FuncPtr>(address[0]),
                       reinterpret_cast<pl::memory::FuncPtr>(&render));
  hooked = false;
}
} // namespace ls::holo
