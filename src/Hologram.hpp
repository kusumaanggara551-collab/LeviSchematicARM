#pragma once
// World-space block outlines. Signatures, offsets and render approach are from
// BedrockTools (MIT, Copyright (c) 2026 RadiantByte): github.com/QYCottage/BedrockTools
#include <android/log.h>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <pl/memory/Hook.hpp>
#include <pl/memory/Signature.hpp>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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

// Experimental ghost blocks: remember the block objects the game draws, then ask
// the game to draw them again at the structure's positions during chunk builds.
// Blocks are matched by outline color (a hash of the name, as in Mod.cpp).
using Tess = bool (*)(void *, void *, const void *, const int *, unsigned long, const void *);
using Build = void (*)(const void *, void *, bool, int, bool, const void *);
inline uintptr_t tessAddress = 0, buildAddress = 0;
inline Tess tessOriginal = nullptr;
inline Build buildOriginal = nullptr;
inline std::mutex learnMutex;
inline std::unordered_map<uint32_t, const void *> learned; // color -> block
inline std::atomic<unsigned> world{0};
thread_local bool ghostsPending = false;

inline uint32_t blockColor(const void *block) {
  auto *type = *reinterpret_cast<char *const *>(static_cast<const char *>(block) + 0x68);
  if (!type) return 0;
  const char *hashed = type + 0x88 + 0x48;
  const auto kind = *reinterpret_cast<const uint32_t *>(hashed + 0x20);
  std::string_view name;
  if (kind == 0) name = *reinterpret_cast<const std::string *>(hashed + 0x8);
  else if (kind == 1) name = *reinterpret_cast<const std::string_view *>(hashed + 0x8);
  else return 0;
  if (name == "minecraft:air") return 0;
  return 0xFF000000u | (uint32_t(std::hash<std::string_view>{}(name)) & 0x00FFFFFFu) | 0x00404040u;
}

inline void learn(const void *block) {
  thread_local std::unordered_set<const void *> known;
  thread_local unsigned generation = 0;
  if (generation != world) { known.clear(); generation = world; }
  if (!known.insert(block).second) return;
  if (const uint32_t color = blockColor(block)) {
    std::lock_guard g(learnMutex);
    learned.emplace(color, block); // first variant seen wins
  }
}

inline bool tessellate(void *self, void *tess, const void *block, const int *pos,
                       unsigned long faces, const void *bits) {
  if (block) learn(block);
  if (ghostsPending && pos) {
    ghostsPending = false; // once per 16x16x16 chunk build
    std::shared_ptr<const Boxes> list;
    { std::lock_guard g(mutex); list = boxes; }
    if (list)
      for (const auto &b : *list) {
        if ((b.x >> 4) != (pos[0] >> 4) || (b.y >> 4) != (pos[1] >> 4) || (b.z >> 4) != (pos[2] >> 4))
          continue;
        const void *ghost = nullptr;
        {
          std::lock_guard g(learnMutex);
          if (auto it = learned.find(b.color); it != learned.end()) ghost = it->second;
        }
        const int at[3] = {b.x, b.y, b.z};
        if (ghost) tessOriginal(self, tess, ghost, at, 0x3F, nullptr);
      }
  }
  return tessOriginal(self, tess, block, pos, faces, bits);
}

inline void build(const void *geometry, void *builder, bool leaves, int lighting, bool forExport,
                  const void *capabilities) {
  ghostsPending = !forExport;
  buildOriginal(geometry, builder, leaves, lighting, forExport, capabilities);
  ghostsPending = false;
}

inline void resolveGhost() {
  if (!tessAddress) {
    tessAddress = pl::memory::resolveSignature("? ? ? D5 F9 03 05 AA F4 03 04 AA 68 16 40 F9 FB 03 03 AA F5 03 00 AA F6 03 02 AA F7 03 01 AA", "libminecraftpe.so");
    if (tessAddress) tessAddress -= 32;
  }
  if (!buildAddress) buildAddress = pl::memory::resolveSignature("? ? ? A9 ? ? ? F9 ? ? ? A9 ? ? ? A9 FD 03 00 91 F5 03 05 AA F6 03 04 2A F7 03 03 2A F4 03 01 AA F3 03 00 AA ? ? ? ? ? ? ? F9 E0 03 14 AA E1 03 13 AA E2 03 1F 2A", "libminecraftpe.so");
}

inline void installGhost() {
  if (!tessAddress || !buildAddress) return;
  auto hook = [](uintptr_t target, auto *detour, auto *originalOut) {
    pl::memory::hook(reinterpret_cast<pl::memory::FuncPtr>(target),
                     reinterpret_cast<pl::memory::FuncPtr>(detour),
                     reinterpret_cast<pl::memory::FuncPtr *>(originalOut));
  };
  if (!tessOriginal) hook(tessAddress, &tessellate, &tessOriginal);
  if (tessOriginal && !buildOriginal) hook(buildAddress, &build, &buildOriginal);
  __android_log_print(ANDROID_LOG_INFO, "LeviSchematic", "ghost hooks: block=%d chunk=%d",
                      tessOriginal != nullptr, buildOriginal != nullptr);
}

inline void removeGhost() {
  auto unhook = [](uintptr_t target, auto *detour) {
    pl::memory::unhook(reinterpret_cast<pl::memory::FuncPtr>(target),
                       reinterpret_cast<pl::memory::FuncPtr>(detour));
  };
  if (buildOriginal) unhook(buildAddress, &build);
  if (tessOriginal) unhook(tessAddress, &tessellate);
  buildOriginal = nullptr;
  tessOriginal = nullptr;
}

inline void draw(void *levelRenderer, void *screen) {
  if (!levelRenderer || !screen) return;
  static void *lastLevel = nullptr; // block objects may not survive a world change
  if (levelRenderer != lastLevel) {
    lastLevel = levelRenderer;
    std::lock_guard g(learnMutex);
    learned.clear();
    ++world;
  }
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
  resolveGhost(); // optional: outlines still work without it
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
  installGhost();
  if (!hooked)
    hooked = pl::memory::hook(reinterpret_cast<pl::memory::FuncPtr>(address[0]),
                              reinterpret_cast<pl::memory::FuncPtr>(&render),
                              reinterpret_cast<pl::memory::FuncPtr *>(&original)) == 0;
  return hooked;
}

inline void remove() {
  removeGhost();
  if (hooked)
    pl::memory::unhook(reinterpret_cast<pl::memory::FuncPtr>(address[0]),
                       reinterpret_cast<pl::memory::FuncPtr>(&render));
  hooked = false;
}
} // namespace ls::holo
