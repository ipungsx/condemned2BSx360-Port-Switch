// condemned2-nx - the port's graphics options menu.
//
// ZL + ZR + Minus opens it over the game; the deko3d presenter paints it (sdk-patches/0012 and 0024: no ImGui, which
// would move presentation to the UI thread) and while it is open the game sees the controller idle. Up / Down choose
// the row, Left / Right change it (felt at once where it can be), A saves to c2_opciones.toml next to the NRO, B
// closes. The GPU clock and the texture filtering are read when the game starts, so they apply at the next start; the
// CPU clock applies at once.
//
// The effect rows are Condemned 2's own post-processing passes, switched off by zeroing their strength constant
// (c2_gpu.cpp, ConstantesOpcion): film grain, depth of field and sharpen. The game's colour grading (bleach bypass,
// desaturation) is its art direction and is left alone.

#include "c2_menu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/input/filtro_mando.h>
#include <rex/logging.h>
#include <rex/ui/superposicion.h>

#if defined(__SWITCH__)
#include <switch.h>
#include <rex/ui/switch_apm.h>
#endif

REXCVAR_DEFINE_BOOL(c2_fxaa, false, "C2", "FXAA in the output pass (options menu)");
REXCVAR_DEFINE_BOOL(c2_grano_pelicula, true, "C2", "The film grain of the composite pass (options menu)");
REXCVAR_DEFINE_BOOL(c2_profundidad_campo, true, "C2", "The depth of field blur (options menu)");
REXCVAR_DEFINE_BOOL(c2_bloom, true, "C2", "The bloom glow of the composite pass (options menu)");
REXCVAR_DEFINE_BOOL(c2_nitidez, true, "C2", "The game's sharpen pass (options menu)");
REXCVAR_DEFINE_BOOL(c2_desenfoque_movimiento, false, "C2",
                    "Motion blur (options menu). false = its velocity pass (the scene drawn a second time at 320x180) "
                    "and the blur left out: higher frame rate");
REXCVAR_DEFINE_BOOL(c2_sombras, true, "C2",
                    "The stencil shadow volumes (options menu). false = no dynamic shadows: higher frame rate");
REXCVAR_DEFINE_INT32(c2_resolucion, 720, "C2",
                     "Internal resolution of the 3D scene in lines (options menu): 720, 630, 600, 540, 504 or 480. "
                     "Below 720 the scene is drawn smaller and upscaled to 1280x720. Needs c2_mosaico_unico")
    .range(360, 720);
REXCVAR_DEFINE_BOOL(c2_fsr, false, "C2",
                    "AMD FidelityFX Super Resolution 1.0 (EASU + RCAS) when internal resolution is below 720p "
                    "(options menu). false = bilinear");
REXCVAR_DEFINE_DOUBLE(c2_fsr_nitidez, 0.6, "C2",
                      "FSR 1.0 RCAS sharpening attenuation in stops (0.0 sharpest .. 2.0 softest, default 0.6 soft)")
    .range(0.0, 2.0);
REXCVAR_DEFINE_INT32(c2_distancia_vision, 10000, "C2",
                     "Camera far clip plane FarZ (options menu): 10000 (100%) down to 2500 (25%)")
    .range(2000, 10000);
REXCVAR_DEFINE_INT32(c2_modelo_lod, 150, "C2",
                     "Model LOD distance scale in percent (options menu): 75 ultra, 100 high, 150 medium, 225 low, 350 very low")
    .range(50, 400);
REXCVAR_DEFINE_BOOL(c2_mosaico_unico, true, "C2",
                    "The scene in one pass instead of the Xbox 360's two EDRAM tiles (options menu): half the draws, "
                    "no seam between the halves. false = two tiles as on the console");
REXCVAR_DEFINE_INT32(c2_brillo, 0, "C2", "Brightness in the output pass, -5 to +5 (options menu)").range(-5, 5);
REXCVAR_DEFINE_INT32(c2_gamma, 100, "C2", "Gamma in the output pass in hundredths, 80 to 120 (options menu)")
    .range(80, 120);
REXCVAR_DEFINE_INT32(c2_idioma, 0, "C2",
                     "Game language (options menu): 0 = AUTO (Switch system language), 1 = English, 4 = French, "
                     "5 = Spanish, 6 = Italian")
    .range(0, 6);

REXCVAR_DECLARE(int32_t, c2_gpu_portatil_mhz);        // c2_app.h
REXCVAR_DECLARE(int32_t, c2_cpu_mhz);                 // c2_app.h
REXCVAR_DECLARE(uint32_t, user_language);             // sdk/src/kernel/xam/xam_user.cpp
REXCVAR_DECLARE(int32_t, nfsmw_nativo_anisotropico);  // sdk/src/x360/deko/texturas.cpp
REXCVAR_DECLARE(double, nfsmw_nativo_lod_bias);       // sdk/src/x360/deko/texturas.cpp
REXCVAR_DECLARE(double, input_vibracion_fuerza);      // sdk/src/input/switch/switch_input_driver.cpp
REXCVAR_DECLARE(bool, switch_contador_fps);           // sdk/src/input/switch/switch_input_driver.cpp

namespace c2::menu {
namespace {

#if defined(__SWITCH__)
constexpr uint64_t kCombinacion = HidNpadButton_ZL | HidNpadButton_ZR | HidNpadButton_Minus;
constexpr uint64_t kArriba = HidNpadButton_Up | HidNpadButton_StickLUp;
constexpr uint64_t kAbajo = HidNpadButton_Down | HidNpadButton_StickLDown;
constexpr uint64_t kIzquierda = HidNpadButton_Left | HidNpadButton_StickLLeft;
constexpr uint64_t kDerecha = HidNpadButton_Right | HidNpadButton_StickLRight;
constexpr uint64_t kAceptar = HidNpadButton_A;
constexpr uint64_t kCerrar = HidNpadButton_B;
#else
constexpr uint64_t kCombinacion = 0, kArriba = 0, kAbajo = 0, kIzquierda = 0, kDerecha = 0, kAceptar = 0,
                   kCerrar = 0;
#endif

// One row: its values as shown and as saved, which one is current, and how to apply one.
struct Fila {
  const char* nombre;
  const char* cvar;  // saved as "cvar = valor"
  std::vector<std::string> textos;
  std::vector<std::string> valores;
  std::function<size_t()> actual;
  std::function<void(size_t)> aplicar;
  bool al_reiniciar;  // applies at the next start
  // A choice that applies at the next start: shown and saved, the running value left alone (some of these cvars
  // cannot change after start).
  long pendiente = -1;
  size_t Indice() const { return pendiente >= 0 ? size_t(pendiente) : actual(); }
};

size_t Cercano(const std::vector<double>& opciones, double v) {
  size_t mejor = 0;
  for (size_t i = 1; i < opciones.size(); ++i)
    if (std::fabs(opciones[i] - v) < std::fabs(opciones[mejor] - v)) mejor = i;
  return mejor;
}

std::vector<Fila>& Filas() {
  static std::vector<Fila> filas = [] {
    std::vector<Fila> f;
    // The handheld GPU clock: up to 460 MHz through Horizon's own profiles (not an overclock); 614 and 768 MHz (the
    // docked rate) only with sys-clk / Horizon OC installed. Docked is always 768 MHz.
    f.push_back({"GPU (HANDHELD)", "c2_gpu_portatil_mhz",
                 {"307 MHZ (STOCK)", "384 MHZ", "460 MHZ", "614 MHZ (SYS-CLK)", "768 MHZ (SYS-CLK)"},
                 {"0", "384", "460", "614", "768"},
                 [] { return Cercano({0, 384, 460, 614, 768}, REXCVAR_GET(c2_gpu_portatil_mhz)); },
                 [](size_t i) {
                   static constexpr int32_t kMhz[] = {0, 384, 460, 614, 768};
                   REXCVAR_SET(c2_gpu_portatil_mhz, kMhz[i]);
                 }, true});
    // The CPU clock: applied at once (sys-clk / Horizon OC override when present, clkrst otherwise).
    f.push_back({"CPU", "c2_cpu_mhz", {"STOCK", "1224 MHZ", "1428 MHZ", "1581 MHZ", "1785 MHZ"},
                 {"0", "1224", "1428", "1581", "1785"},
                 [] { return Cercano({0, 1224, 1428, 1581, 1785}, REXCVAR_GET(c2_cpu_mhz)); },
                 [](size_t i) {
                   static constexpr int32_t kMhz[] = {0, 1224, 1428, 1581, 1785};
                   REXCVAR_SET(c2_cpu_mhz, kMhz[i]);
#if defined(__SWITCH__)
                   RexSwitchApmPedirCpuMhz(kMhz[i]);
#endif
                 },
                 false});
    // The scene in one pass: the Xbox 360 draws it twice, as two halves that fit its EDRAM (c2_gpu.cpp, MosaicoAplicar).
    f.push_back({"SCENE RENDERING", "c2_mosaico_unico", {"TWO TILES", "ONE PASS"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(c2_mosaico_unico)); },
                 [](size_t i) { REXCVAR_SET(c2_mosaico_unico, i == 1); }, false});
    // The scene drawn at fewer lines and upscaled back (c2_gpu.cpp, AplicarResolucion); with ONE PASS only.
    f.push_back({"RESOLUTION", "c2_resolucion", {"720P", "630P", "600P", "540P", "504P", "480P"},
                 {"720", "630", "600", "540", "504", "480"},
                 [] { return Cercano({720, 630, 600, 540, 504, 480}, REXCVAR_GET(c2_resolucion)); },
                 [](size_t i) {
                   static constexpr int32_t kLineas[] = {720, 630, 600, 540, 504, 480};
                   REXCVAR_SET(c2_resolucion, kLineas[i]);
                   if (i > 0) REXCVAR_SET(c2_mosaico_unico, true);  // it needs the single pass
                 },
                 false});
    // AMD FidelityFX Super Resolution 1.0 (EASU + RCAS) when RESOLUTION is below 720P; inactive at 720P.
    f.push_back({"UPSCALING", "c2_fsr", {"BILINEAR", "FSR 1.0"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(c2_fsr)); },
                 [](size_t i) { REXCVAR_SET(c2_fsr, i == 1); }, false});
    f.push_back({"FSR SHARPNESS", "c2_fsr_nitidez", {"SOFT", "BALANCED", "MEDIUM", "SHARP"},
                 {"0.6", "0.3", "0.2", "0.0"},
                 [] { return Cercano({0.6, 0.3, 0.2, 0.0}, REXCVAR_GET(c2_fsr_nitidez)); },
                 [](size_t i) {
                   static constexpr double kNitidez[] = {0.6, 0.3, 0.2, 0.0};
                   REXCVAR_SET(c2_fsr_nitidez, kNitidez[i]);
                 },
                 false});
    f.push_back({"VIEW DISTANCE", "c2_distancia_vision", {"100% (HIGH)", "75%", "50%", "35%", "25%"},
                 {"10000", "7500", "5000", "3500", "2500"},
                 [] { return Cercano({10000, 7500, 5000, 3500, 2500}, REXCVAR_GET(c2_distancia_vision)); },
                 [](size_t i) {
                   static constexpr int32_t kDist[] = {10000, 7500, 5000, 3500, 2500};
                   REXCVAR_SET(c2_distancia_vision, kDist[i]);
                 },
                 false});
    f.push_back({"MODEL LOD", "c2_modelo_lod", {"ULTRA", "HIGH", "MEDIUM", "LOW", "VERY LOW"},
                 {"75", "100", "150", "225", "350"},
                 [] { return Cercano({75, 100, 150, 225, 350}, REXCVAR_GET(c2_modelo_lod)); },
                 [](size_t i) {
                   static constexpr int32_t kLod[] = {75, 100, 150, 225, 350};
                   REXCVAR_SET(c2_modelo_lod, kLod[i]);
                 },
                 false});
    f.push_back({"TEXTURE FILTERING", "nfsmw_nativo_anisotropico", {"TRILINEAR", "2x", "4x", "8x", "16x"},
                 {"0", "2", "4", "8", "16"},
                 [] { return Cercano({0, 2, 4, 8, 16}, REXCVAR_GET(nfsmw_nativo_anisotropico)); },
                 [](size_t i) { rex::cvar::SetFlagByName("nfsmw_nativo_anisotropico", std::array{"0", "2", "4", "8", "16"}[i]); },
                 true});
    f.push_back({"TEXTURE LOD", "nfsmw_nativo_lod_bias", {"SHARP (-0.5)", "NORMAL", "PERF (+0.5)", "MAX PERF (+1.0)"},
                 {"-0.5", "0.0", "0.5", "1.0"},
                 [] { return Cercano({-0.5, 0.0, 0.5, 1.0}, REXCVAR_GET(nfsmw_nativo_lod_bias)); },
                 [](size_t i) { rex::cvar::SetFlagByName("nfsmw_nativo_lod_bias", std::array{"-0.5", "0.0", "0.5", "1.0"}[i]); },
                 true});
    f.push_back({"ANTI-ALIASING", "c2_fxaa", {"OFF", "FXAA"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(c2_fxaa)); }, [](size_t i) { REXCVAR_SET(c2_fxaa, i == 1); }, false});
    // Whole passes left out, for frame rate (c2_gpu.cpp, OmitidoPorOpciones).
    f.push_back({"MOTION BLUR", "c2_desenfoque_movimiento", {"OFF (FASTER)", "ON"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(c2_desenfoque_movimiento)); },
                 [](size_t i) { REXCVAR_SET(c2_desenfoque_movimiento, i == 1); }, false});
    f.push_back({"SHADOWS", "c2_sombras", {"OFF (FASTER)", "ON"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(c2_sombras)); },
                 [](size_t i) { REXCVAR_SET(c2_sombras, i == 1); }, false});
    f.push_back({"BLOOM", "c2_bloom", {"OFF", "ON"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(c2_bloom)); },
                 [](size_t i) { REXCVAR_SET(c2_bloom, i == 1); }, false});
    f.push_back({"DEPTH OF FIELD", "c2_profundidad_campo", {"OFF", "ON"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(c2_profundidad_campo)); },
                 [](size_t i) { REXCVAR_SET(c2_profundidad_campo, i == 1); }, false});
    f.push_back({"FILM GRAIN", "c2_grano_pelicula", {"OFF", "ON"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(c2_grano_pelicula)); },
                 [](size_t i) { REXCVAR_SET(c2_grano_pelicula, i == 1); }, false});
    f.push_back({"SHARPEN", "c2_nitidez", {"OFF", "ON"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(c2_nitidez)); },
                 [](size_t i) { REXCVAR_SET(c2_nitidez, i == 1); }, false});
    {
      Fila b{"BRIGHTNESS", "c2_brillo", {}, {}, [] { return size_t(REXCVAR_GET(c2_brillo) + 5); },
             [](size_t i) { REXCVAR_SET(c2_brillo, int32_t(i) - 5); }, false};
      for (int v = -5; v <= 5; ++v) {
        b.textos.push_back(v > 0 ? "+" + std::to_string(v) : std::to_string(v));
        b.valores.push_back(std::to_string(v));
      }
      f.push_back(std::move(b));
    }
    {
      Fila g{"GAMMA", "c2_gamma", {}, {}, [] { return size_t((REXCVAR_GET(c2_gamma) - 80) / 5); },
             [](size_t i) { REXCVAR_SET(c2_gamma, int32_t(80 + i * 5)); }, false};
      for (int v = 80; v <= 120; v += 5) {
        char t[8];
        std::snprintf(t, sizeof(t), "%d.%02d", v / 100, v % 100);
        g.textos.push_back(t);
        g.valores.push_back(std::to_string(v));
      }
      f.push_back(std::move(g));
    }
    f.push_back({"VIBRATION", "input_vibracion_fuerza", {"OFF", "25%", "50%", "75%", "100%"},
                 {"0.0", "0.25", "0.5", "0.75", "1.0"},
                 [] { return Cercano({0, 0.25, 0.5, 0.75, 1.0}, REXCVAR_GET(input_vibracion_fuerza)); },
                 [](size_t i) {
                   static constexpr double kFuerza[] = {0.0, 0.25, 0.5, 0.75, 1.0};
                   REXCVAR_SET(input_vibracion_fuerza, kFuerza[i]);
                 },
                 false});
    f.push_back({"FPS COUNTER", "switch_contador_fps", {"OFF", "ON"}, {"false", "true"},
                 [] { return size_t(REXCVAR_GET(switch_contador_fps)); },
                 [](size_t i) { REXCVAR_SET(switch_contador_fps, i == 1); }, false});
    f.push_back({"LANGUAGE", "c2_idioma", {"AUTO (SWITCH)", "ENGLISH", "FRANCAIS", "ESPANOL", "ITALIANO"},
                 {"0", "1", "4", "5", "6"},
                 [] { return Cercano({0, 1, 4, 5, 6}, REXCVAR_GET(c2_idioma)); },
                 [](size_t i) {
                   static constexpr int32_t kIdiomas[] = {0, 1, 4, 5, 6};
                   REXCVAR_SET(c2_idioma, kIdiomas[i]);
                 },
                 true});
    return f;
  }();
  return filas;
}

struct Estado {
  std::mutex candado;
  bool abierto = false;
  size_t fila = 0;
  std::string aviso;
  std::array<uint64_t, 8> antes{};
};
Estado& ElEstado() {
  static Estado e;
  return e;
}

std::filesystem::path Fichero() { return rex::filesystem::GetExecutableFolder() / "c2_opciones.toml"; }

std::string Relleno(std::string s, size_t ancho) {
  if (s.size() < ancho) s.append(ancho - s.size(), ' ');
  return s;
}

void Pintar(const Estado& e) {
  const auto& filas = Filas();
  std::vector<std::string> lineas;
  lineas.push_back("\x02" "CONDEMNED 2: BLOODSHOT - SETTINGS");
  lineas.push_back("");
  for (size_t i = 0; i < filas.size(); ++i) {
    const Fila& f = filas[i];
    const size_t v = std::min(f.Indice(), f.textos.size() - 1);
    std::string linea = std::string(i == e.fila ? "\x01" : "") + " " + Relleno(f.nombre, 20) + "< " + f.textos[v] + " >";
    if (f.al_reiniciar) linea += " !";
    lineas.push_back(linea);
  }
  lineas.push_back("");
  lineas.push_back("\x03" " ! APPLIES AT THE NEXT START. DOCKED GPU: 768 MHZ");
  lineas.push_back("\x03" " SYS-CLK: NEEDS SYS-CLK OR HORIZON OC, ELSE 460 MHZ");
  lineas.push_back("\x03" " UP/DOWN: ROW  LEFT/RIGHT: CHANGE  A: SAVE  B: CLOSE");
  if (!e.aviso.empty()) lineas.push_back("\x02 " + e.aviso);
  rex::ui::FijarSuperposicion(std::move(lineas));
}

bool Guardar() {
  FILE* f = std::fopen(Fichero().string().c_str(), "w");
  if (!f) return false;
  bool ok = std::fprintf(f, "# condemned2-nx: the options menu's choices (ZL + ZR + Minus). Read at start, over c2.toml.\n") > 0;
  for (const Fila& fila : Filas()) {
    const size_t v = std::min(fila.Indice(), fila.valores.size() - 1);
    ok = std::fprintf(f, "%s = %s\n", fila.cvar, fila.valores[v].c_str()) > 0 && ok;
  }
  return std::fclose(f) == 0 && ok;
}

bool Filtro(size_t ranura, uint64_t botones) {
  Estado& e = ElEstado();
  std::lock_guard<std::mutex> cerrojo(e.candado);
  const size_t s = ranura < e.antes.size() ? ranura : e.antes.size() - 1;
  const uint64_t nuevos = botones & ~e.antes[s];
  e.antes[s] = botones;
  if (!e.abierto) {
    if ((botones & kCombinacion) != kCombinacion || !(nuevos & kCombinacion)) return false;
    e.abierto = true;
    e.aviso.clear();
    REXLOG_INFO("c2: menu de opciones abierto");
    Pintar(e);
    return true;
  }
  auto& filas = Filas();
  if (nuevos & kCerrar) {
    e.abierto = false;
    rex::ui::FijarSuperposicion({});
    REXLOG_INFO("c2: menu de opciones cerrado");
    return true;
  }
  if (nuevos & (kArriba | kAbajo)) {
    const size_t n = filas.size();
    e.fila = (nuevos & kAbajo) ? (e.fila + 1) % n : (e.fila + n - 1) % n;
    e.aviso.clear();
    Pintar(e);
  } else if (nuevos & (kIzquierda | kDerecha)) {
    Fila& f = filas[e.fila];
    const size_t n = f.textos.size(), v = std::min(f.Indice(), n - 1);
    const size_t nuevo = (nuevos & kDerecha) ? std::min(v + 1, n - 1) : (v > 0 ? v - 1 : 0);
    if (nuevo != v) {
      if (f.al_reiniciar) {
        f.pendiente = long(nuevo);
      } else {
        f.aplicar(nuevo);
      }
      REXLOG_INFO("c2: opcion {} = {}", f.nombre, f.textos[nuevo]);
    }
    e.aviso = f.al_reiniciar ? "SAVE (A) AND RESTART THE GAME FOR THIS ONE" : "";
    Pintar(e);
  } else if (nuevos & kAceptar) {
    const bool ok = Guardar();
    e.aviso = ok ? "SAVED" : "COULD NOT SAVE (SD CARD?)";
    REXLOG_INFO("c2: opciones guardadas en {} ({})", Fichero().string(), ok ? "ok" : "FALLO");
    Pintar(e);
  }
  return true;  // the game does not see the controller while the menu is open
}

// FXAA, brightness and gamma in the output pass.
class Ganchos : public rex::x360::RenderHooks {
 public:
  bool Fxaa() override { return REXCVAR_GET(c2_fxaa); }
  rex::x360::PostProcess Posproceso() override {
    rex::x360::PostProcess p;
    const int32_t brillo = REXCVAR_GET(c2_brillo), gamma = REXCVAR_GET(c2_gamma);
    p.activo = brillo != 0 || gamma != 100;
    p.brillo = float(brillo) * 0.02f;
    p.gamma = float(gamma) / 100.0f;
    return p;
  }
  uint64_t VersionPosproceso() override {
    return uint64_t(REXCVAR_GET(c2_brillo) + 100) * 1000 + uint64_t(REXCVAR_GET(c2_gamma));
  }
};

uint32_t IdiomaSistema() {
#if defined(__SWITCH__)
  u64 codigo = 0;
  SetLanguage idioma = SetLanguage_ENUS;
  if (R_SUCCEEDED(setInitialize())) {
    if (R_SUCCEEDED(setGetSystemLanguage(&codigo))) {
      setMakeLanguage(codigo, &idioma);
    }
    setExit();
  }
  switch (idioma) {
    case SetLanguage_FR:
    case SetLanguage_FRCA: return 4;  // French
    case SetLanguage_ES:
    case SetLanguage_ES419: return 5;  // Spanish
    case SetLanguage_IT: return 6;     // Italian
    default: return 1;                 // English
  }
#else
  return 1;
#endif
}

const char* NombreIdioma(uint32_t id) {
  switch (id) {
    case 4: return "French";
    case 5: return "Spanish";
    case 6: return "Italian";
    default: return "English";
  }
}

void AplicarIdioma() {
  const int32_t elegido = REXCVAR_GET(c2_idioma);
  if (elegido == 0 && rex::cvar::GetFlagSource("user_language") != rex::cvar::Source::kDefault) {
    return;  // respect explicit user_language override in c2.toml / CLI
  }
  const uint32_t id = (elegido == 1 || elegido == 4 || elegido == 5 || elegido == 6) ? uint32_t(elegido)
                                                                                      : IdiomaSistema();
  REXCVAR_SET(user_language, id);
  REXLOG_INFO("c2: idioma {} ({}, c2_idioma={})", NombreIdioma(id), id, elegido);
}

}  // namespace

void CargarOpciones() {
  std::error_code ec;
  if (std::filesystem::exists(Fichero(), ec)) {
    rex::cvar::LoadConfig(Fichero());
    REXLOG_INFO("c2: opciones de {} (CPU {} MHz, GPU portatil {} MHz, anisotropico {}, lod_bias {:.1f}, FXAA {}, "
                "bloom {}, grano {}, profundidad de campo {}, nitidez {}, una pasada {}, resolucion {}p, FSR {} ({:.1f}), "
                "distancia {}, modelo_lod {}%, desenfoque de movimiento {}, sombras {}, brillo {}, gamma {}, idioma {})",
                Fichero().string(), REXCVAR_GET(c2_cpu_mhz), REXCVAR_GET(c2_gpu_portatil_mhz),
                REXCVAR_GET(nfsmw_nativo_anisotropico), REXCVAR_GET(nfsmw_nativo_lod_bias), REXCVAR_GET(c2_fxaa),
                REXCVAR_GET(c2_bloom), REXCVAR_GET(c2_grano_pelicula), REXCVAR_GET(c2_profundidad_campo),
                REXCVAR_GET(c2_nitidez), REXCVAR_GET(c2_mosaico_unico), REXCVAR_GET(c2_resolucion), REXCVAR_GET(c2_fsr),
                REXCVAR_GET(c2_fsr_nitidez), REXCVAR_GET(c2_distancia_vision), REXCVAR_GET(c2_modelo_lod),
                REXCVAR_GET(c2_desenfoque_movimiento), REXCVAR_GET(c2_sombras), REXCVAR_GET(c2_brillo),
                REXCVAR_GET(c2_gamma), REXCVAR_GET(c2_idioma));
  }
  AplicarIdioma();
}

void Instalar() {
  rex::input::FijarFiltroMando(&Filtro);
  REXLOG_INFO("c2: menu de opciones con ZL + ZR + Menos");
}

rex::x360::RenderHooks& Hooks() {
  static Ganchos ganchos;
  return ganchos;
}

}  // namespace c2::menu
