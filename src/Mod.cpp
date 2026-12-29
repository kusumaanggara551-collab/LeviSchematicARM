#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <pl/Mod.hpp>
#include <pl/ModMenu.hpp>
#include "Hologram.hpp"
#include "Structure.hpp"

namespace {
namespace fs = std::filesystem;
namespace mm = pl::modmenu;
constexpr const char *kModule = "levischematic.hud";
const char *const kButtons[][2] = {
    {"ls.up", "Y+"},     {"ls.down", "Y-"},    {"ls.pan_x", "X>"},
    {"ls.pan_z", "Zv"},  {"ls.view", "View"},  {"ls.next", "File"},
    {"ls.holo", "Holo"}, {"ls.place", "Place"}, {"ls.mode", "All/1"},
    {"ls.axis", "Axis"}, {"ls.minus", "-"},     {"ls.plus", "+"}};

class SchematicMod {
  ll::mod::NativeMod &self = *ll::mod::NativeMod::current();
  std::recursive_mutex lock; // menu calls may re-enter from enable()
  std::optional<ls::Structure> s;
  std::vector<fs::path> files;
  size_t file = 0;
  int layer = 0, panX = 0, panZ = 0, page = 0;
  bool listView = false, shown = true;
  float scale = 1.0f;
  std::string status, holoNote;
  bool holoOn = false, oneLayer = false;
  int origin[3] = {0, 0, 0}, axis = 0;

  // Rebuilds the list of outlined blocks that the render thread draws.
  void publish() {
    std::shared_ptr<ls::holo::Boxes> list;
    if (s && holoOn && shown) {
      list = std::make_shared<ls::holo::Boxes>();
      auto empty = [&](int x, int y, int z) {
        return x < 0 || y < 0 || z < 0 || x >= s->sx || y >= s->sy || z >= s->sz || s->at(x, y, z) < 0;
      };
      for (int x = 0; x < s->sx; ++x)
        for (int y = oneLayer ? layer : 0; y < (oneLayer ? layer + 1 : s->sy); ++y)
          for (int z = 0; z < s->sz; ++z) {
            if (empty(x, y, z)) continue;
            // In full view, skip blocks buried on all six sides.
            if (!oneLayer && !empty(x - 1, y, z) && !empty(x + 1, y, z) && !empty(x, y - 1, z) &&
                !empty(x, y + 1, z) && !empty(x, y, z - 1) && !empty(x, y, z + 1))
              continue;
            list->push_back({origin[0] + x, origin[1] + y, origin[2] + z, colorOf(s->names[s->at(x, y, z)])});
          }
    }
    std::lock_guard g(ls::holo::mutex);
    ls::holo::boxes = std::move(list);
  }

  // Puts the structure's lowest corner at the player's feet (first person).
  bool place() {
    std::lock_guard g(ls::holo::mutex);
    if (!ls::holo::seen) return false;
    origin[0] = int(std::floor(ls::holo::camera[0]));
    origin[1] = int(std::floor(ls::holo::camera[1] - 1.6f));
    origin[2] = int(std::floor(ls::holo::camera[2]));
    return true;
  }

  void holoPress(std::string_view id) {
    if (id == "ls.holo") {
      if (const char *missing = ls::holo::resolve()) holoNote = std::string("Not found: ") + missing;
      else if (!ls::holo::install()) holoNote = "Render hook failed";
      else {
        holoOn = !holoOn;
        holoNote = holoOn ? "Holo on: tap Place" : "Holo off";
      }
    } else if (id == "ls.place") {
      holoNote = place() ? "Placed" : "Turn Holo on inside a world first";
    } else if (id == "ls.mode") oneLayer = !oneLayer;
    else if (id == "ls.axis") axis = (axis + 1) % 3;
    else if (id == "ls.plus") ++origin[axis];
    else if (id == "ls.minus") --origin[axis];
  }

  void open() {
    s.reset();
    layer = panX = panZ = page = 0;
    files.clear();
    std::error_code ec;
    for (fs::directory_iterator it(self.getDataDir(), ec), end; !ec && it != end; it.increment(ec))
    {
        auto ext = it->path().extension().string();
        for (auto &c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".mcstructure") files.push_back(it->path());
      }
    std::sort(files.begin(), files.end());
    if (files.empty()) { status = "Put a .mcstructure in this mod's data folder"; return; }
    file %= files.size();
    try {
      s = ls::Structure::load(files[file].string());
      status = files[file].filename().string();
    } catch (const std::exception &e) {
      status = std::string("Load failed: ") + e.what();
      self.getLogger().error("{}", status);
    }
  }

  static uint32_t colorOf(const std::string &n) {
    return 0xFF000000u | (uint32_t(std::hash<std::string>{}(n)) & 0x00FFFFFFu) | 0x00404040u;
  }
  static std::string shortName(const std::string &n) {
    return n.substr(n.find(':') + 1);
  }

  void draw() {
    std::vector<mm::DrawCommand> out;
    const float k = scale;
    auto text = [&](float x, float y, const std::string &t, uint32_t c = 0xFFFFFFFF) {
      out.push_back({.type = mm::DrawCommandType::Text, .x = x * k, .y = y * k, .color = c, .size = 24 * k, .text = t});
    };
    auto rect = [&](float x, float y, float w, float h, uint32_t c) {
      out.push_back({.type = mm::DrawCommandType::RectFilled, .x = x * k, .y = y * k, .w = w * k, .h = h * k, .color = c});
    };
    if (shown) {
      rect(20, 80, 420, 580, 0xB0000000);
      text(30, 610, holoNote + (oneLayer ? " | 1 layer" : " | all") + " | axis " + "XYZ"[axis]);
      text(30, 634, "At " + std::to_string(origin[0]) + " " + std::to_string(origin[1]) + " " + std::to_string(origin[2]));
      text(30, 90, status);
      if (s && listView) {
        std::vector<std::pair<int, std::string>> m;
        for (auto &[name, n] : s->materials) m.push_back({n, name});
        std::sort(m.rbegin(), m.rend());
        const int per = 14, pages = std::max(1, (int(m.size()) + per - 1) / per);
        page %= pages;
        text(30, 120, "Materials " + std::to_string(page + 1) + "/" + std::to_string(pages));
        for (int i = 0; i < per && page * per + i < int(m.size()); ++i) {
          auto &[n, name] = m[page * per + i];
          text(30, 154 + i * 30.0f, std::to_string(n) + "  " + name +
                               (n >= 64 ? " (" + std::to_string(n / 64) + " st + " + std::to_string(n % 64) + ")" : ""));
        }
      } else if (s) {
        text(30, 120, "Layer " + std::to_string(layer + 1) + "/" + std::to_string(s->sy) +
                          "  from X " + std::to_string(panX) + " Z " + std::to_string(panZ));
        std::map<int, int> used;
        for (int x = 0; x < 24 && panX + x < s->sx; ++x)
          for (int z = 0; z < 24 && panZ + z < s->sz; ++z) {
            int i = s->at(panX + x, layer, panZ + z);
            if (i < 0) continue;
            ++used[i];
            rect(30 + x * 12.0f, 154 + z * 12.0f, 11, 11, colorOf(s->names[i]));
          }
        int row = 0;
        for (auto &[i, n] : used) {
          if (row == 4) break;
          text(30, 460 + row++ * 30.0f, shortName(s->names[i]) + " x" + std::to_string(n), colorOf(s->names[i]));
        }
      }
    }
    mm::submitDrawCommands(kModule, out);
  }

  void press(std::string_view id) {
    std::lock_guard<std::recursive_mutex> g(lock);
    holoPress(id);
    if (id == "ls.next") { ++file; open(); }
    else if (id == "ls.view") listView = !listView;
    else if (s) {
      if (id == "ls.up") layer = std::min(layer + 1, s->sy - 1);
      else if (id == "ls.down") layer = std::max(layer - 1, 0);
      else if (id == "ls.pan_x") { if (listView) ++page; else panX = panX + 24 < s->sx ? panX + 24 : 0; }
      else if (id == "ls.pan_z") panZ = panZ + 24 < s->sz ? panZ + 24 : 0;
    }
    publish();
    draw();
  }

public:
  bool load() {
    std::error_code ec;
    fs::create_directories(self.getDataDir(), ec);
    ls::holo::resolve(); // early, before other mods hook the game
    return !ec;
  }
  bool enable() {
    std::lock_guard<std::recursive_mutex> g(lock);
    bool ok = mm::ModuleBuilder(kModule, "LeviSchematic Mobile")
                  .modId(self.getId())
                  .description(".mcstructure layer guide and material list")
                  .defaultEnabled(true)
                  .onToggle([this](std::string_view, bool on) {
                    std::lock_guard<std::recursive_mutex> g2(lock);
                    shown = on;
                    publish();
                    draw();
                  })
                  .config("scale", "HUD size", mm::ConfigType::SliderFloat, "1.0", "0.5", "2.0")
                  .onConfigChanged([this](std::string_view, std::string_view key, std::string_view v) {
                    std::lock_guard<std::recursive_mutex> g2(lock);
                    if (key != "scale") return;
                    scale = std::clamp(std::strtof(std::string(v).c_str(), nullptr), 0.5f, 2.0f);
                    draw();
                  })
                  .registerModule();
    for (auto &b : kButtons)
      ok = ok && mm::ButtonBuilder(b[0], b[1])
                     .moduleId(kModule)
                     .label(b[1])
                     .onEvent([this](std::string_view id, mm::ButtonEvent e, float) {
                       if (e == mm::ButtonEvent::Click) press(id);
                     })
                     .registerButton();
    open();
    draw();
    return ok;
  }
  bool disable() {
    for (auto &b : kButtons) mm::unregisterButton(b[0]);
    mm::unregisterModule(kModule);
    std::lock_guard g(ls::holo::mutex);
    ls::holo::boxes.reset();
    return true;
  }
  bool unload() {
    ls::holo::remove();
    return disable();
  }
};

SchematicMod &theMod() {
  static SchematicMod mod;
  return mod;
}
} // namespace

PL_REGISTER_MOD(SchematicMod, theMod())
