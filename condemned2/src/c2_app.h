// condemned2 - Condemned 2: Bloodshot (Xbox 360) on the Nintendo Switch.
//
// The app shell follows condemned-nx (Condemned 1), which follows ds2-nx; everything tied to the game itself
// (archives, hooks, recompile hints) is Condemned 2's own.
//
// Where the game is, next to the NRO (sdmc:/switch/condemned2-nx/ on the console):
//   game/     the extracted disc: default.xex, default.archcfg, autoexec.cfg, Layer01.Arch02, Layer02.Arch02,
//             game/ (loose videos and materials)   (tools/stage_sd.py makes it from your ISO)
//
// One disc, no title update: the recompiled code is the retail default.xex (Title ID 534507EF, version 0.0.0.1,
// built 2008-02-17, sha256 554b2ae2...0310fd).

#pragma once

#include "c2_menu.h"
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/rex_app.h>
#include <rex/runtime.h>
#include <rex/system.h>
#include <rex/system/util/xdbf_utils.h>
#include <rex/ui/overlay/achievement_notification.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

#include <fmt/format.h>

#include "c2_cpu.h"
#if C2_DEKO3D
#include "c2_gpu.h"
#endif

#if defined(__SWITCH__)
#include <rex/ui/switch_apm.h>
#endif

// Handheld GPU clock. Up to 460 MHz through Horizon's own performance profiles (not an overclock), as ds2-nx and
// ds3-nx do. 614 and 768 MHz (the console's docked rate) only through a clock sysmodule's override (sys-clk /
// Horizon OC); without one the game stays at 460. The game is GPU-bound in handheld (the GPU busy ~95 % of each
// frame at 460 MHz), so this is the setting that moves the frame rate without touching the image. Default 768: with
// a clock sysmodule the docked rate in the hands too (more battery and heat), without one simply 460.
REXCVAR_DEFINE_INT32(c2_gpu_portatil_mhz, 768, "C2",
                     "GPU in handheld mode: 384 or 460 MHz through Horizon's performance profiles, 614 or 768 MHz "
                     "through sys-clk / Horizon OC when installed; 0 = leave it (307.2 MHz stock)")
    .range(0, 768);

// CPU clock for the session. The game is CPU-bound (its main thread fills a core at Horizon's default 1020 MHz in
// handheld); 1785 MHz is the console's own boost rate, the one commercial games use while loading, available on Erista
// and Mariko alike. Asked of sys-clk / Horizon OC when one is running (its override), set through clkrst otherwise,
// and given back at exit. 0 = leave the clock alone.
REXCVAR_DEFINE_INT32(c2_cpu_mhz, 1785, "C2",
                     "CPU clock while the game runs: 1224, 1428, 1581 or 1785 MHz; 0 = leave it (options menu)")
    .range(0, 1785);

REXCVAR_DEFINE_STRING(c2_game_dir, "", "C2", "Extracted disc folder. Empty: game/ next to the executable.");

class C2App : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<C2App>(new C2App(ctx, "c2", PPCImageConfig));
  }

 protected:
#if C2_DEKO3D
  // No Xenos emulation plugin in the deko3d build: c2_gpu.cpp answers the game's Direct3D and reads its ring.
  void OnPreSetup(rex::RuntimeConfig& config) override {
    if (!config.graphics) config.graphics = c2::gpu::CreateGraphicsSystem();
  }
#endif

  // game_data_root is the folder with default.xex: game/ next to the NRO (or c2_game_dir).
  void OnConfigurePaths(rex::PathConfig& paths) override {
    if (!paths.game_data_root.empty()) return;
    std::error_code ec;
    if (const std::string flag = REXCVAR_GET(c2_game_dir); !flag.empty()) {
      paths.game_data_root = flag;
      return;
    }
    const auto folder = rex::filesystem::GetExecutableFolder();
    if (folder.empty()) return;
    for (const auto& candidate : {folder / "game", folder / "disc1", folder}) {
      if (std::filesystem::is_regular_file(candidate / "default.xex", ec)) {
        paths.game_data_root = candidate;
        return;
      }
    }
  }

  void OnPostInitLogging() override {
    c2::cpu::InformarSistema();
    c2::menu::CargarOpciones();  // the options menu's saved choices, over c2.toml (before the cvars are final)
    DefaultFlag("input_vibracion", "true");
    DefaultFlag("input_vibracion_fuerza", "0.5");
#if !C2_DEKO3D
    DefaultFlag("gpu_plugin", "xenos");
#endif
  }

  void OnLoadXexImage(std::string& xex_image) override {
    std::error_code ec;
    const auto root = game_data_root();
    for (const char* f : {"Layer01.Arch02", "Layer02.Arch02", "default.archcfg"}) {
      if (!std::filesystem::exists(root / f, ec)) {
        Fail(std::string("condemned2: ") + f + " is missing from " + root.string() +
             " (extract the whole disc with tools/stage_sd.py)");
      }
    }
    REXLOG_INFO("condemned2: disc at {}; loading {}", root.string(), xex_image);
  }

  void OnPreLaunchModule() override {
    c2::cpu::Configurar();
    c2::menu::Instalar();
    EscribirNombresLogros();
#if defined(__SWITCH__)
    if (const int32_t mhz = REXCVAR_GET(c2_gpu_portatil_mhz); mhz > 0) {
      // Horizon's own profile first (460 MHz at most), always: it is what the game falls back on. Above that only a
      // clock sysmodule can, and RexSwitchApmVigilar checks that it really did (0.2.0 trusted its answer and with
      // Horizon OC the GPU stayed at 307.2 MHz).
      RexSwitchApmPedirGpuMhz(mhz > 460 ? 460 : mhz);
      RexSwitchApmAplicar();
      if (mhz > 460) RexSwitchApmPedirGpuOcMhz(mhz);
    }
    if (const int32_t mhz = REXCVAR_GET(c2_cpu_mhz); mhz > 0) {
      RexSwitchApmPedirCpuMhz(mhz);
    }
#endif
  }

  // No achievement toast: on the Switch it moves presentation to the UI thread (ds2-nx, ds3-nx).
  std::unique_ptr<rex::ui::AchievementNotificationDialog> CreateAchievementNotificationDialog() override {
    return nullptr;
  }

 private:
  static std::string TomlString(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char ch : s) {
      switch (ch) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\b': out += "\\b"; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\f': out += "\\f"; break;
        case '\r': out += "\\r"; break;
        default:
          if (ch < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04X", unsigned(ch));
            out += buf;
          } else {
            out.push_back(char(ch));
          }
          break;
      }
    }
    out.push_back('"');
    return out;
  }

  // Writes <user_data_root>/achievements/names.toml from default.xex's XDBF on each start (only when changed), with
  // every achievement's id, gamerscore, flags, and localized strings.
  void EscribirNombresLogros() {
    if (!runtime() || !runtime()->kernel_state()) return;
    auto* ks = runtime()->kernel_state();
    const auto& user_root = user_data_root();
    if (user_root.empty()) return;
    const rex::system::util::XdbfGameData db = ks->title_xdbf();
    if (!db.is_valid()) return;
    const auto entries = db.GetAchievements();
    if (entries.empty()) return;

    struct Lang {
      rex::system::XLanguage id;
      const char* key;
    };
    static constexpr Lang kLangs[] = {
        {rex::system::XLanguage::kEnglish, "english"},
        {rex::system::XLanguage::kGerman, "german"},
        {rex::system::XLanguage::kFrench, "french"},
        {rex::system::XLanguage::kSpanish, "spanish"},
        {rex::system::XLanguage::kItalian, "italian"},
    };

    std::ostringstream text;
    text << "# The game's achievements, written from default.xex at each start.\n\n";
    text << "title_id = " << TomlString(fmt::format("{:08X}", ks->title_id())) << "\n";
    for (const auto& e : entries) {
      text << "\n[[achievements]]\n";
      text << "id = " << uint16_t(e.id) << "\n";
      text << "gamerscore = " << uint16_t(e.gamerscore) << "\n";
      text << "flags = " << uint32_t(e.flags) << "\n";
      bool any_lang = false;
      for (const Lang& l : kLangs) {
        if (db.title(l.id).empty()) continue;
        any_lang = true;
        text << "label_" << l.key << " = " << TomlString(db.GetStringTableEntry(l.id, uint16_t(e.label_id))) << "\n";
        text << "description_" << l.key << " = "
             << TomlString(db.GetStringTableEntry(l.id, uint16_t(e.description_id))) << "\n";
        text << "locked_" << l.key << " = "
             << TomlString(db.GetStringTableEntry(l.id, uint16_t(e.unachieved_id))) << "\n";
      }
      if (!any_lang) {
        const auto def = db.default_language();
        text << "label_english = " << TomlString(db.GetStringTableEntry(def, uint16_t(e.label_id))) << "\n";
        text << "description_english = " << TomlString(db.GetStringTableEntry(def, uint16_t(e.description_id)))
             << "\n";
        text << "locked_english = " << TomlString(db.GetStringTableEntry(def, uint16_t(e.unachieved_id))) << "\n";
      }
    }

    const std::string content = text.str();
    const std::filesystem::path path = user_root / "achievements" / "names.toml";
    {
      std::ifstream in(path, std::ios::binary);
      std::ostringstream old;
      if (in) old << in.rdbuf();
      if (in && old.str() == content) return;
    }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path tmp = path;
    tmp += ".tmp";
    {
      std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
      out << content;
      if (!out.good()) {
        REXLOG_WARN("condemned2: could not write {}", tmp.string());
        return;
      }
    }
    std::filesystem::remove(path, ec);
    std::filesystem::rename(tmp, path, ec);
    REXLOG_INFO("condemned2: {} achievements written to {}{}", entries.size(), path.string(),
                ec ? " (rename failed: " + ec.message() + ")" : "");
  }

  static void DefaultFlag(const char* name, const char* value) {
    if (!rex::cvar::GetFlagInfo(name) || rex::cvar::GetFlagSource(name) != rex::cvar::Source::kDefault) return;
    rex::cvar::SetFlagByName(name, value);
  }

  [[noreturn]] static void Fail(const std::string& msg) {
    REXLOG_ERROR("{}", msg);
    rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, msg);
    rex::FlushLogging();
    std::_Exit(1);
  }
};
