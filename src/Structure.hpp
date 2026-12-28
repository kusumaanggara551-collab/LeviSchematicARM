#pragma once
// Minimal reader for Bedrock .mcstructure (uncompressed little-endian NBT).
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace ls {
struct Tag {
  int type = 0;
  int64_t num = 0;
  std::string str;
  std::vector<Tag> list;
  std::vector<int> ints; // int lists and int arrays, stored compactly
  std::map<std::string, Tag> obj;
  const Tag &at(const std::string &k) const { return obj.at(k); }
};

class Reader {
  const std::vector<char> &d;
  size_t p = 0;
  size_t nodes = 0;
  void need(size_t n) { if (n > d.size() - p) throw std::runtime_error("truncated file"); }
  uint64_t le(int n) {
    need(n);
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v |= uint64_t(uint8_t(d[p++])) << (8 * i);
    return v;
  }
  std::string text() {
    size_t n = le(2);
    need(n);
    std::string s(d.data() + p, n);
    p += n;
    return s;
  }
  size_t count() {
    auto n = int32_t(le(4));
    if (n < 0 || size_t(n) > d.size()) throw std::runtime_error("bad length");
    return n;
  }
  Tag value(int type, int depth) {
    if (depth > 64 || ++nodes > 500000) throw std::runtime_error("file too complex");
    Tag t;
    t.type = type;
    switch (type) {
    case 1: t.num = int8_t(le(1)); break;
    case 2: t.num = int16_t(le(2)); break;
    case 3: t.num = int32_t(le(4)); break;
    case 4: t.num = int64_t(le(8)); break;
    case 5: le(4); break;
    case 6: le(8); break;
    case 7: { size_t n = count(); need(n); p += n; break; }
    case 8: t.str = text(); break;
    case 9: {
      int et = int(le(1));
      size_t n = count();
      if (et == 0 && n) throw std::runtime_error("bad list");
      if (et == 3) {
        need(n * 4);
        for (size_t i = 0; i < n; ++i) t.ints.push_back(int32_t(le(4)));
      } else
        for (size_t i = 0; i < n; ++i) t.list.push_back(value(et, depth + 1));
      break;
    }
    case 10:
      while (int ct = int(le(1))) {
        auto k = text();
        t.obj[k] = value(ct, depth + 1);
      }
      break;
    case 11: {
      size_t n = count();
      need(n * 4);
      for (size_t i = 0; i < n; ++i) t.ints.push_back(int32_t(le(4)));
      break;
    }
    case 12: { size_t n = count(); need(n * 8); p += n * 8; break; }
    default: throw std::runtime_error("unknown tag");
    }
    return t;
  }
public:
  explicit Reader(const std::vector<char> &data) : d(data) {}
  Tag root() {
    if (le(1) != 10) throw std::runtime_error("not an mcstructure");
    text();
    return value(10, 0);
  }
};

// Which item (and how many) one block costs. Count 0 means nothing to gather.
inline std::pair<std::string, int> itemFor(const std::string &full, const Tag *states) {
  std::string n = full.substr(full.find(':') + 1);
  auto state = [&](const char *key) -> int {
    if (!states) return 0;
    auto it = states->obj.find(key);
    if (it == states->obj.end()) return 0;
    const auto &s = it->second.str;
    if (s.rfind("two", 0) == 0) return 1;
    if (s.rfind("three", 0) == 0) return 2;
    if (s.rfind("four", 0) == 0) return 3;
    return int(it->second.num);
  };
  if (n == "water" || n == "flowing_water") return {"water_bucket", state("liquid_depth") == 0};
  if (n == "lava" || n == "flowing_lava") return {"lava_bucket", state("liquid_depth") == 0};
  if (n == "bubble_column") return {"water_bucket", 1};
  for (const char *none : {"air", "structure_void", "fire", "soul_fire", "portal", "end_portal",
                           "end_gateway", "piston_arm_collision", "sticky_piston_arm_collision",
                           "moving_block", "frosted_ice"})
    if (n == none) return {n, 0};
  if (state("upper_block_bit") || state("head_piece_bit")) return {n, 0};
  int count = 1;
  if (n == "snow_layer") count = state("height") + 1;
  if (n == "sea_pickle") count = state("cluster_count") + 1;
  if (n == "turtle_egg") count = state("turtle_egg_count") + 1;
  if (n.ends_with("candle")) count = state("candles") + 1;
  if (auto at = n.find("double_"); at != std::string::npos && n.find("slab") != std::string::npos) {
    n.erase(at, 7);
    count = 2;
  }
  static const std::map<std::string, std::string> alias = {
      {"redstone_wire", "redstone"}, {"unpowered_repeater", "repeater"},
      {"powered_repeater", "repeater"}, {"unpowered_comparator", "comparator"},
      {"powered_comparator", "comparator"}, {"unlit_redstone_torch", "redstone_torch"},
      {"lit_redstone_lamp", "redstone_lamp"}, {"lit_furnace", "furnace"},
      {"farmland", "dirt"}, {"grass_path", "dirt"}, {"powder_snow", "powder_snow_bucket"}};
  if (auto a = alias.find(n); a != alias.end()) n = a->second;
  return {n, count};
}

struct Structure {
  int sx = 0, sy = 0, sz = 0;
  std::vector<int> cells;         // palette index, -1 = empty
  std::vector<std::string> names; // palette block names
  std::map<std::string, int> materials;

  static bool air(const std::string &n) {
    return n == "minecraft:air" || n == "minecraft:structure_void";
  }
  int at(int x, int y, int z) const { return cells[(size_t(x) * sy + y) * sz + z]; }

  static Structure load(const std::string &path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("cannot open file");
    auto len = in.tellg();
    if (len <= 0 || len > 16 * 1024 * 1024) throw std::runtime_error("empty or over 16 MB");
    std::vector<char> data(len);
    in.seekg(0);
    in.read(data.data(), len);

    Tag root = Reader(data).root();
    Structure s;
    const auto &size = root.at("size").ints;
    if (size.size() != 3) throw std::runtime_error("bad size");
    for (auto &v : size)
      if (v < 1 || v > 2048) throw std::runtime_error("bad size");
    s.sx = size[0];
    s.sy = size[1];
    s.sz = size[2];
    const auto &st = root.at("structure");
    std::vector<std::pair<std::string, int>> items;
    for (auto &b : st.at("palette").at("default").at("block_palette").list) {
      s.names.push_back(b.at("name").str);
      auto states = b.obj.find("states");
      items.push_back(itemFor(s.names.back(), states == b.obj.end() ? nullptr : &states->second));
    }
    const auto &layers = st.at("block_indices").list;
    const size_t volume = size_t(s.sx) * s.sy * s.sz;
    if (layers.empty() || layers.size() > 2) throw std::runtime_error("bad block layers");
    for (size_t l = 0; l < layers.size(); ++l) {
      const auto &ids = layers[l].ints;
      if (ids.size() != volume) throw std::runtime_error("size mismatch");
      for (int i : ids) {
        if (i < -1 || i >= int(s.names.size())) throw std::runtime_error("bad palette index");
        // Layer 1 only matters for liquids (waterlogged blocks).
        const bool counted = i >= 0 && (l == 0 || items[i].first.ends_with("_bucket"));
        if (counted && items[i].second > 0) s.materials[items[i].first] += items[i].second;
        if (l == 0) s.cells.push_back(i >= 0 && air(s.names[i]) ? -1 : i);
      }
    }
    return s;
  }
};
} // namespace ls
