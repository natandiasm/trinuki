#include "picanative/draw.hpp"

#include "picanative/shadergen.hpp"

#include <cctype>
#include <cmath>
#include <set>
#include <cstring>
#include <sstream>
#include <algorithm>
#include <cstdlib>

// Bindings of a draw pipeline (group 0):
//   0: PicaVsUniforms (uniform, dynamic offset)   1: Draw (uniform, dynamic offset)
//   2: arena, the draw's vertex arrays and indices as copied from memory (storage, array<u32>)
//   3: lookup tables, vec2 entries: lighting (24 x 256) and fog (128) (storage)
//   4-6: texture units 0-2 (texture_2d<f32>, sampled by hand with textureLoad)
//
// The vertex stage pulls its vertices from the arena, by their number (the
// GPU's index buffer names them, so a vertex shared by triangles runs once);
// the vertex layout says where its attributes are. The PICA's clip volume
// (-w <= z <= 0) becomes the GPU's (0 <= z' <= w) with z' = -z, and the
// viewport is applied in clip space so the GPU's viewport is the whole target
// and the scissor the PICA's viewport. With the console's usual depth (scale
// -1, no offset) that is the depth itself, and the GPU tests it before the
// fragment stage runs; with any other the fragment stage writes it, from the
// GPU's own z/w (a varying would be wrong where a triangle crosses the clip
// volume: its corners behind the eye have no z/w to interpolate from).
namespace picanative::draw {
int lighting_variant = 0;
bool lighting_f16 = false;
int texture_anisotropy = std::getenv("PN_ANISOTROPY") ? std::atoi(std::getenv("PN_ANISOTROPY")) : 0;
bool texture_mipmaps = std::getenv("PN_MIPMAPS") != nullptr;
namespace {

std::string u(uint32_t value) { return std::to_string(value) + "u"; }
std::string f(float value) {
  std::ostringstream s;
  s.precision(9);
  s << value;
  std::string out = s.str();
  if (out.find_first_of(".e") == std::string::npos) out += ".0";
  return out;
}

// where each varying lives in the vertex shader's packed outputs
struct Slot {
  int reg = -1;      // output register, -1 missing, -2 zero
  int component = 0;
};

struct Semantics {
  Slot slots[24]; // position x-w, quaternion 4-7, color 8-11, uv0 12-13, uv1 14-15, uv0 w 16, view 18-20, uv2 22-23
};

Semantics semantics(const Config& c) {
  Semantics s;
  // the output registers enabled, packed in order
  std::vector<int> enabled;
  for (int r = 0; r < 16; ++r)
    if ((c.output_mask & 0xFFFF) == 0 || c.output_mask >> r & 1) enabled.push_back(r);
  bool position = false;
  if (c.output_total != 0) {
    for (uint32_t attribute = 0; attribute < std::min(c.output_total, 7u); ++attribute)
      for (int component = 0; component < 4; ++component) {
        const uint32_t semantic = c.output_map[attribute] >> (component * 8) & 0x1F;
        if (semantic >= 24) continue;
        Slot& slot = s.slots[semantic];
        slot.reg = attribute < enabled.size() ? enabled[attribute] : -2;
        slot.component = component;
        position |= semantic <= 3;
      }
  }
  if (!position) {
    // the layout used when the registers describe nothing
    s = Semantics{};
    for (int i = 0; i < 4; ++i) s.slots[i] = {0, i}, s.slots[8 + i] = {2, i};
    s.slots[12] = {3, 0};
    s.slots[13] = {3, 1};
  }
  return s;
}

std::string pick(const Slot& slot, const char* fallback = "0.0") {
  if (slot.reg < 0) return fallback;
  return "o[" + std::to_string(slot.reg) + "]." + "xyzw"[slot.component];
}

// TEV
std::string tev_source(uint32_t source, int stage, bool lighting) {
  switch (source & 0xF) {
  case 0x0: return "color";
  case 0x1: return lighting ? "lit_primary" : "color";
  case 0x2: return lighting ? "lit_secondary" : "vec4f(0.0, 0.0, 0.0, 1.0)";
  case 0x3: return "t0";
  case 0x4: return "t1";
  case 0x5: return "t2";
  case 0x6: return "t3";
  case 0xD: return "tev_buffer";
  case 0xE: return "dr.tev_constant[" + std::to_string(stage) + "]";
  default: return "prev";
  }
}

std::string color_operand(const std::string& s, uint32_t operand) {
  switch (operand) {
  case 0x1: return "(vec3f(1.0) - " + s + ".rgb)";
  case 0x2: return "vec3f(" + s + ".a)";
  case 0x3: return "vec3f(1.0 - " + s + ".a)";
  case 0x4: return "vec3f(" + s + ".r)";
  case 0x5: return "vec3f(1.0 - " + s + ".r)";
  case 0x8: return "vec3f(" + s + ".g)";
  case 0x9: return "vec3f(1.0 - " + s + ".g)";
  case 0xC: return "vec3f(" + s + ".b)";
  case 0xD: return "vec3f(1.0 - " + s + ".b)";
  default: return s + ".rgb";
  }
}

std::string alpha_operand(const std::string& s, uint32_t operand) {
  switch (operand & 7) {
  case 0: return s + ".a";
  case 1: return "(1.0 - " + s + ".a)";
  case 2: return s + ".r";
  case 3: return "(1.0 - " + s + ".r)";
  case 4: return s + ".g";
  case 5: return "(1.0 - " + s + ".g)";
  case 6: return s + ".b";
  default: return "(1.0 - " + s + ".b)";
  }
}

template <typename T>
std::string combine(uint32_t op, const std::string& a, const std::string& b, const std::string& c, const T& one,
                    const std::string& zero) {
  switch (op & 0xF) {
  case 0: return a;
  case 1: return a + " * " + b;
  case 2: return "min(" + a + " + " + b + ", " + one + ")";
  case 3: return "clamp(" + a + " + " + b + " - " + one + " * 0.5, " + zero + ", " + one + ")";
  case 4: return a + " * " + c + " + " + b + " * (" + one + " - " + c + ")";
  case 5: return "max(" + a + " - " + b + ", " + zero + ")";
  case 8: return "min(" + a + " * " + b + " + " + c + ", " + one + ")";
  case 9: return "min(" + a + " + " + b + ", " + one + ") * " + c;
  default: return a; // dot3 is handled by the caller
  }
}

float scale_factor(uint32_t raw) { return (raw & 3) == 1 ? 2.0f : (raw & 3) == 2 ? 4.0f : 1.0f; }

bool passthrough(const Config& c, int stage) {
  const uint32_t source = c.tev[stage][0], operand = c.tev[stage][1], combiner = c.tev[stage][2];
  auto previous = [](uint32_t s) { return (s & 0xF) >= 0x7 && (s & 0xF) != 0xD && (s & 0xF) != 0xE; };
  return (combiner & 0xF) == 0 && (combiner >> 16 & 0xF) == 0 && previous(source) && previous(source >> 16) &&
         (operand & 0xF) == 0 && (operand >> 12 & 7) == 0 && scale_factor(c.tev_scale[stage]) == 1.0f &&
         scale_factor(c.tev_scale[stage] >> 16) == 1.0f;
}

bool reads_lighting(const Config& c) {
  for (int stage = 0; stage < 6; ++stage) {
    if (passthrough(c, stage)) continue;
    const uint32_t combiner = c.tev[stage][2], source = c.tev[stage][0];
    const uint32_t color_op = combiner & 0xF, alpha_op = combiner >> 16 & 0xF;
    auto inputs = [](uint32_t op) { return op == 0 ? 1 : (op == 4 || op == 8 || op == 9) ? 3 : 2; };
    auto lit = [](uint32_t s) { return (s & 0xF) == 1 || (s & 0xF) == 2; };
    for (int i = 0; i < inputs(color_op); ++i)
      if (lit(source >> (i * 4))) return true;
    if (color_op != 7)
      for (int i = 0; i < inputs(alpha_op); ++i)
        if (lit(source >> (16 + i * 4))) return true;
  }
  return false;
}

// lighting tables and which configurations read them
constexpr int kDistribution0 = 0, kDistribution1 = 1, kFresnel = 3, kReflectBlue = 4, kReflectGreen = 5,
              kReflectRed = 6, kSpotlight = 8, kDistance = 16;

bool supported(uint32_t config, int table) {
  switch (table) {
  case kDistribution0: return config != 1;
  case kDistribution1: return !(config == 0 || config == 1 || config == 5);
  case kSpotlight: return !(config == 2 || config == 3);
  case kFresnel: return !(config == 0 || config == 2 || config == 4);
  case kReflectRed: return config != 3;
  default: return config == 4 || config == 5 || config == 8;
  }
}

struct Lookup {
  bool on = false;
  uint32_t input = 0;
  bool absolute = true;
  float scale = 1.0f;
};

Lookup lookup(const Config& c, int field) {
  Lookup l;
  l.on = true;
  l.input = c.lut_input >> (field * 4) & 7;
  l.absolute = (c.lut_absolute >> (field * 4 + 1) & 1) == 0;
  static const float scales[8] = {1.0f, 2.0f, 4.0f, 8.0f, 0.0f, 0.0f, 0.25f, 0.5f};
  l.scale = scales[c.lut_scale >> (field * 4) & 7];
  return l;
}

std::string lighting_function(const Config& c) {
  const uint32_t config = c.light_config0 >> 4 & 0xF;
  auto table = [&](int t, int disabled, int field) {
    Lookup l;
    if ((c.light_config1 >> disabled & 1) == 0 && supported(config, t)) l = lookup(c, field);
    return l;
  };
  const Lookup d0 = table(kDistribution0, 16, 0), d1 = table(kDistribution1, 17, 1), fresnel = table(kFresnel, 19, 3);
  const Lookup reflect[3] = {table(kReflectRed, 20, 6), table(kReflectGreen, 21, 5), table(kReflectBlue, 22, 4)};
  const Lookup spot = lookup(c, 2);
  bool any_spot = false, geometric = false;
  for (uint32_t slot = 0; slot < c.light_count; ++slot) {
    any_spot |= (c.light_flags[slot] >> 5 & 1) != 0;
    geometric |= (c.light_flags[slot] & 0xC) != 0;
  }
  bool half_input = false, view_input = false;
  auto consider = [&](const Lookup& l) {
    if (!l.on) return;
    half_input |= l.input == 0 || l.input == 1 || (l.input == 5 && config == 8);
    view_input |= l.input == 1 || l.input == 2;
  };
  consider(d0), consider(d1), consider(fresnel);
  for (const auto& l : reflect) consider(l);
  if (any_spot) consider(spot);
  const bool needs_half = geometric || half_input, needs_view = needs_half || view_input;
  const uint32_t bump = c.light_config0 >> 28 & 3, bump_unit = c.light_config0 >> 22 & 3;
  const bool rebuild = (c.light_config0 >> 30 & 1) == 0;
  const bool shadow = c.light_config0 & 1;
  const uint32_t shadow_unit = c.light_config0 >> 24 & 3;
  const bool shadow_invert = c.light_config0 >> 18 & 1, shadow_primary = c.light_config0 >> 16 & 1,
             shadow_secondary = c.light_config0 >> 17 & 1, shadow_alpha = c.light_config0 >> 19 & 1;
  const bool fresnel_primary = c.light_config0 >> 2 & 1, fresnel_secondary = c.light_config0 >> 3 & 1,
             clamp_highlights = c.light_config0 >> 27 & 1;

  // test builds (PN_LIGHT_CYCLE): the lighting written other ways, to weigh what its parts cost a GPU. 1: in 16 bits;
  // 2: no highlight tables read for a light whose highlight has no color; 3: no tables read (a wrong picture); 4: no
  // lighting (a wrong picture); 5: 1 and 2
  const int variant = static_cast<int>(c.light_variant);
  const bool half = lighting_f16 && (variant == 1 || variant == 5), skip = variant == 2 || variant == 5, no_tables = variant == 3;
  const std::string V3 = half ? "vec3h" : "vec3f", V4 = half ? "vec4h" : "vec4f", F1 = half ? "f16" : "f32";
  const auto h3 = [&](const std::string& e) { return half ? "vec3h(" + e + ")" : e; };
  const auto h1 = [&](const std::string& e) { return half ? "f16(" + e + ")" : e; };
  std::ostringstream w;
  if (no_tables) w << "fn lut(table: u32, entry: u32, delta: f32) -> " << F1 << " { return " << F1 << "(0.5); }\n";
  else w << "fn lut(table: u32, entry: u32, delta: f32) -> " << F1 << " { let e = lut_data[dr.lut.x + table * 256u + entry]; "
       "return " << h1("e.x + e.y * delta") << "; }\n";
  w << "fn rotate(q: vec4f, v: vec3f) -> vec3f { let inner = cross(q.xyz, v); return v + 2.0 * cross(q.xyz, inner + v * q.w); }\n";
  w << "fn shade(quaternion_in: vec4f, view: vec3f, t0: vec4f, t1: vec4f, t2: vec4f, t3: vec4f) -> array<vec4f, 2> {\n";
  if (variant == 4) w << "  return array<vec4f, 2>(vec4f(0.5, 0.5, 0.5, 1.0) + t0 * 0.0, vec4f(0.0, 0.0, 0.0, 1.0));\n}\n";
  if (variant != 4) {
  w << "  let ql = length(quaternion_in);\n";
  w << "  let q = select(vec4f(0.0, 0.0, 0.0, 1.0), quaternion_in / ql, ql > 0.0);\n";
  w << "  let textures = array<vec4f, 4>(t0, t1, t2, t3);\n";
  if (shadow)
    w << "  let shadow = " << V4 << "(" << (shadow_invert ? "vec4f(1.0) - " : "") << "textures[" << shadow_unit << "]);\n";
  else
    w << "  let shadow = " << V4 << "(1.0);\n";
  if (bump == 1) {
    w << "  var surface_normal = textures[" << bump_unit << "].xyz * 2.0 - 1.0;\n";
    if (rebuild) w << "  surface_normal.z = sqrt(max(1.0 - dot(surface_normal.xy, surface_normal.xy), 0.0));\n";
    w << "  let surface_tangent = vec3f(1.0, 0.0, 0.0);\n";
  } else if (bump == 2) {
    w << "  let surface_normal = vec3f(0.0, 0.0, 1.0);\n  let surface_tangent = textures[" << bump_unit
      << "].xyz * 2.0 - 1.0;\n";
  } else {
    w << "  let surface_normal = vec3f(0.0, 0.0, 1.0);\n  let surface_tangent = vec3f(1.0, 0.0, 0.0);\n";
  }
  w << "  let normal = " << h3("rotate(q, surface_normal)") << ";\n";
  w << "  let tangent = " << h3(config == 8 ? "rotate(q, surface_tangent)" : "surface_tangent") << ";\n";
  w << "  let norm_view = " << (needs_view ? h3("normalize(view)") : V3 + "(0.0)") << ";\n";
  w << "  var diffuse_sum = " << V4 << "(0.0, 0.0, 0.0, 1.0);\n  var specular_sum = " << V4 << "(0.0, 0.0, 0.0, 1.0);\n";
  for (uint32_t slot = 0; slot < c.light_count; ++slot) {
    const uint32_t flags = c.light_flags[slot];
    const bool directional = flags & 1, two_sided = flags >> 1 & 1, geometric0 = flags >> 2 & 1,
               geometric1 = flags >> 3 & 1, distance = flags >> 4 & 1, spotlight = flags >> 5 & 1,
               shadowed = flags >> 6 & 1;
    // Of several lights a pixel is out of reach of most (too far, outside the cone), and some give no highlights at all:
    // nothing more is worked out for those. A game with eight in every material has the GPU do little else otherwise
    const bool spare = c.light_count > 1 && !(slot == c.light_count - 1 && fresnel.on);
    // How far it reaches and how wide its cone is are known beforehand, squared (Renderer::Reach): whether a pixel is in
    // it takes neither a root nor a table then. (A loop over the ones in reach instead is a shorter text, but what it
    // reads by a light's number costs a GPU more than twice as much)
    const bool coned = spotlight && spot.input == 4, guarded = spare && !directional && (distance || coned);
    const std::string L = "dr.lights[" + std::to_string(slot) + "]";
    const uint32_t number = c.light_slots >> (slot * 4) & 7;
    w << "  {\n";
    if (guarded) {
      w << "    let towards = " << L << "[4].xyz + view;\n    let far = dot(towards, towards);\n";
      if (coned) w << "    let aim = dot(towards, " << L << "[6].xyz);\n";
      w << "    if (far < " << L << "[4].w" << (coned ? " && aim * " + std::string(spot.absolute && two_sided ? "aim" : "abs(aim)") + " >= " + L + "[6].w * far" : "")
        << ") {\n";
    }
    const auto halves = [&] {
      if (needs_half) w << "    let half_v = norm_view + light_vector;\n    let half_unit = normalize(half_v);\n";
      else w << "    let half_v = " << V3 << "(0.0);\n    let half_unit = " << V3 << "(0.0);\n";
    };
    const std::string vector = h3(directional ? L + "[5].xyz" : "normalize(" + L + "[4].xyz + view)");
    if (!spare) {
      w << "    let light_vector = " << vector << ";\n";
      halves();
    }
    if (distance && spare) {
      w << "    let place = clamp(" << L << "[7].y * length(" << L << "[4].xyz + view) + " << L << "[7].x, 0.0, 1.0);\n";
      w << "    let dentry = clamp(floor(place * 256.0), 0.0, 255.0);\n";
      w << "    let attenuation = lut(" << u(kDistance + number) << ", u32(dentry), place * 256.0 - dentry);\n";
    } else if (distance) {
      w << "    let offset = -view - " << L << "[4].xyz;\n";
      w << "    let place = clamp(" << L << "[7].y * length(offset) + " << L << "[7].x, 0.0, 1.0);\n";
      w << "    let dentry = clamp(floor(place * 256.0), 0.0, 255.0);\n";
      w << "    let attenuation = lut(" << u(kDistance + number) << ", u32(dentry), place * 256.0 - dentry);\n";
    } else {
      w << "    let attenuation = " << F1 << "(1.0);\n";
    }
    auto value = [&](const Lookup& l, const std::string& table) {
      std::string input;
      switch (l.input) {
      case 0: input = "dot(normal, half_unit)"; break;
      case 1: input = "dot(norm_view, half_unit)"; break;
      case 2: input = "dot(normal, norm_view)"; break;
      case 3: input = "dot(light_vector, normal)"; break;
      case 4: input = "dot(light_vector, " + h3(L + "[6].xyz") + ")"; break;
      case 5: input = config == 8 ? "dot(half_unit - normal * dot(normal, half_unit), tangent)" : "0.0"; break;
      default: input = "0.0";
      }
      std::string e;
      if (l.absolute) {
        e = "lut_abs(" + input + ", " + (two_sided ? "true" : "false") + ", " + table + ")";
      } else {
        e = "lut_signed(" + input + ", " + table + ")";
      }
      return f(l.scale) + " * " + e;
    };
    // No more checks inside: whether the tables give 0 there (rare in reach) has a GPU wait for each read before the next
    // one is asked for, where without them it asks for all of a light's at once (a sixth fewer instructions, Luigi's Mansion 2)
    if (spare) {
      const bool with_half = spotlight && (spot.input == 0 || spot.input == 1 || spot.input == 5);
      w << "    let light_vector = " << vector << ";\n";
      if (with_half) halves();
      w << "    let spot = " << h1(spotlight ? value(spot, u(kSpotlight + number)) : "1.0") << ";\n";
      if (!with_half) halves();
      w << "    var specular0 = " << h3(L + "[0].xyz") << ";\n    var specular1 = " << h3(L + "[1].xyz") << ";\n";
      // Without checks for unlit highlights: a check splits what follows from what came before, and a GPU then waits for
      // each table read in turn instead of asking for them all at once (a fourth fewer instructions, half the waits,
      // Luigi's Mansion 2; a highlight of no color is 0 either way)
      if (d0.on) w << (skip ? "    if (any(" + L + "[0].xyz != vec3f(0.0))) { " : "    ") << "specular0 = specular0 * " << value(d0, u(kDistribution0)) << (skip ? "; }\n" : ";\n");
      if (d1.on || reflect[0].on || reflect[1].on || reflect[2].on) {
        w << (skip ? "    if (any(" + L + "[1].xyz != vec3f(0.0))) {\n" : "    {\n");
        w << "      let red = " << h1(reflect[0].on ? value(reflect[0], u(kReflectRed)) : "1.0") << ";\n";
        w << "      let refl = " << V3 << "(red, " << (reflect[1].on ? value(reflect[1], u(kReflectGreen)) : "red") << ", "
          << (reflect[2].on ? value(reflect[2], u(kReflectBlue)) : "red") << ");\n";
        w << "      specular1 = " << (d1.on ? value(d1, u(kDistribution1)) : "1.0") << " * refl * specular1;\n    }\n";
      }
    } else {
      w << "    let spot = " << h1(spotlight ? value(spot, u(kSpotlight + number)) : "1.0") << ";\n";
    w << "    let d0 = " << h1(d0.on ? value(d0, u(kDistribution0)) : "1.0") << ";\n";
    w << "    let red = " << h1(reflect[0].on ? value(reflect[0], u(kReflectRed)) : "1.0") << ";\n";
    w << "    let refl = " << V3 << "(red, " << (reflect[1].on ? value(reflect[1], u(kReflectGreen)) : "red") << ", "
      << (reflect[2].on ? value(reflect[2], u(kReflectBlue)) : "red") << ");\n";
    w << "    let d1 = " << h1(d1.on ? value(d1, u(kDistribution1)) : "1.0") << ";\n";
    w << "    var specular0 = " << h3(L + "[0].xyz") << " * d0;\n";
    w << "    var specular1 = d1 * refl * " << h3(L + "[1].xyz") << ";\n";
    }
    if (slot == c.light_count - 1 && fresnel.on) {
      w << "    let fresnel = " << value(fresnel, u(kFresnel)) << ";\n";
      if (fresnel_primary) w << "    diffuse_sum.w = fresnel;\n";
      if (fresnel_secondary) w << "    specular_sum.w = fresnel;\n";
    }
    w << "    let facing = " << (two_sided ? "abs(dot(light_vector, normal))" : "max(dot(light_vector, normal), 0.0)")
      << ";\n";
    w << "    let highlights = " << h1(clamp_highlights ? "select(1.0, 0.0, facing == 0.0)" : "1.0") << ";\n";
    if (geometric0 || geometric1) {
      w << "    let hl = dot(half_v, half_v);\n";
      w << "    let gfactor = select(min(facing / hl, 1.0), 0.0, hl == 0.0);\n";
      if (geometric0) w << "    specular0 = specular0 * gfactor;\n";
      if (geometric1) w << "    specular1 = specular1 * gfactor;\n";
    }
    const bool sp = shadow && shadow_primary && shadowed, ss = shadow && shadow_secondary && shadowed;
    w << "    let diffuse = (" << h3(L + "[2].xyz") << " * facing + " << h3(L + "[3].xyz") << ") * attenuation * spot;\n";
    w << "    let specular = (specular0 + specular1) * highlights * attenuation * spot;\n";
    w << "    diffuse_sum = " << V4 << "(diffuse_sum.xyz + diffuse" << (sp ? " * shadow.xyz" : "") << ", diffuse_sum.w);\n";
    w << "    specular_sum = " << V4 << "(specular_sum.xyz + specular" << (ss ? " * shadow.xyz" : "")
      << ", specular_sum.w);\n";
    if (guarded) w << "    }\n";
    w << "  }\n";
  }
  if (shadow && shadow_alpha) {
    if (fresnel_primary) w << "  diffuse_sum.w = diffuse_sum.w * shadow.w;\n";
    if (fresnel_secondary) w << "  specular_sum.w = specular_sum.w * shadow.w;\n";
  }
  w << "  diffuse_sum = " << V4 << "(diffuse_sum.xyz + " << h3("dr.global_ambient.xyz") << ", diffuse_sum.w);\n";
  // the unit hands the combiners 8-bit colors
  w << "  return array<vec4f, 2>(floor(clamp(vec4f(diffuse_sum), vec4f(0.0), vec4f(1.0)) * 255.0) / 255.0, "
       "floor(clamp(vec4f(specular_sum), vec4f(0.0), vec4f(1.0)) * 255.0) / 255.0);\n}\n";
  }
  w << "fn lut_abs(x_in: " << F1 << ", two_sided: bool, table: u32) -> " << F1 << " {\n"
       "  let x = f32(x_in);\n  let r = select(max(x, 0.0), abs(x), two_sided);\n"
       "  let e = clamp(floor(r * 256.0), 0.0, 255.0);\n  return lut(table, u32(e), r * 256.0 - e);\n}\n";
  // a signed index wraps into the upper half of the table
  w << "fn lut_signed(x_in: " << F1 << ", table: u32) -> " << F1 << " {\n"
       "  let x = f32(x_in);\n  let e = clamp(floor(x * 128.0), -128.0, 127.0);\n"
       "  return lut(table, u32(i32(e) & 0xFF), x * 128.0 - e);\n}\n";
  return w.str();
}

// A texture unit's lookup: the sampler bound with it wraps and filters (see
// Renderer::sampler); the border color and the level of detail are the
// shader's. Rows are stored top down, so t runs the other way.
std::string texture_functions(int unit, bool anisotropic, bool borders) {
  const std::string n = std::to_string(unit);
  std::ostringstream w;
  w << "fn sample" << n << "(uv: vec2f, rate: f32, gx: vec2f, gy: vec2f) -> vec4f {\n"
    << "  let size = dr.texture_size[" << n << "];\n"
    << "  let st = vec2f(uv.x, 1.0 - uv.y);\n"
    << (!borders ? std::string() : std::string("  if ((size.w & 0x80000000u) != 0u) {\n    let ws = (size.w >> 12u) & 7u;\n    let wt = (size.w >> 8u) & 7u;\n"
         "    if ((border(ws) && (st.x < 0.0 || st.x >= 1.0)) || (border(wt) && (st.y < 0.0 || st.y >= 1.0))) { return "
       "dr.texture_border[") + n + "]; }\n  }\n")
    << "  var level = 0.0;\n";
  // anisotropic: along the slope of the coordinates (the game's level bias as a scale of it; its clamps left
  // to the sampler), for textures with levels the game filters linearly
  if (anisotropic)
    w << "  if (size.z > 1u && (size.w & 4u) != 0u) {\n"
      << "    let bias = exp2(dr.texture_lod[" << n << "].x);\n"
      << "    return textureSampleGrad(tex" << n << ", smp" << n << ", st, gx * bias, gy * bias);\n  }\n";
  w << "  if (size.z > 1u) {\n"
    << "    let lod = dr.texture_lod[" << n << "];\n"
    << "    let l = clamp(rate + lod.x, lod.y, lod.z);\n"
    << "    level = select(0.0, l, l > 0.0);\n  }\n"
    << "  return textureSampleLevel(tex" << n << ", smp" << n << ", st, level);\n}\n";
  return w.str();
}

// the procedural texture: its coordinates wrapped, combined into one value, which a map then a table of colors turn
// into a color. lut_data at dr.lut.z: 128 of the color map, 128 of the alpha map, then 256 colors of 4 (value, slope);
// with noise, 128 of its map and three pairs: its amplitude and phase along u, along v, and its two frequencies
std::string proctex_function(const Config& c) {
  const uint32_t m = c.proctex_mode;
  auto wrap = [](const std::string& v, uint32_t mode) -> std::string {
    switch (mode) {
    case 0: return "select(" + v + ", 0.0, " + v + " > 1.0)";
    case 1: return "min(" + v + ", 1.0)";
    case 2: return "fract(" + v + ")";
    case 3: return "select(fract(" + v + "), 1.0 - fract(" + v + "), (i32(" + v + ") & 1) == 1)";
    default: return "select(0.0, 1.0, " + v + " > 0.5)";
    }
  };
  auto shift = [](const std::string& other, uint32_t mode, uint32_t clamp) -> std::string {
    const std::string offset = clamp == 3 ? "1.0" : "0.5";
    if (mode == 1) return offset + " * f32((i32(" + other + ") / 2) % 2)";
    if (mode == 2) return offset + " * f32(((i32(" + other + ") + 1) / 2) % 2)";
    return "0.0";
  };
  auto mix = [](uint32_t op) -> std::string {
    switch (op) {
    case 0: return "u";
    case 1: return "u * u";
    case 2: return "v";
    case 3: return "v * v";
    case 4: return "(u + v) * 0.5";
    case 5: return "(u * u + v * v) * 0.5";
    case 6: return "min(sqrt(u * u + v * v), 1.0)";
    case 7: return "min(u, v)";
    case 8: return "max(u, v)";
    default: return "min(((u + v) * 0.5 + sqrt(u * u + v * v)) * 0.5, 1.0)";
    }
  };
  const uint32_t cu = m & 7, cv = m >> 3 & 7;
  std::ostringstream w;
  w << "fn pt_map(at: u32, x: f32) -> f32 {\n  let p = x * 128.0;\n  let i = min(floor(p), 127.0);\n"
       "  let e = lut_data[dr.lut.z + at + u32(i)];\n  return clamp(e.x + e.y * (p - i), 0.0, 1.0);\n}\n";
  w << "fn pt_color(x: f32) -> vec4f {\n  let p = x * " << f(static_cast<float>(std::max(c.proctex_lut >> 11 & 0xFF, 1u) - 1))
    << ";\n";
  const bool linear = c.proctex_lut & 1;
  w << "  let i = " << (linear ? "floor(p)" : "round(p)") << ";\n  let at = dr.lut.z + 256u + 4u * min(u32(i) + "
    << u(c.proctex_offset & 0xFF) << ", 255u);\n  var o: vec4f;\n"
    << "  for (var k = 0u; k < 4u; k++) { let e = lut_data[at + k]; o[k] = e.x" << (linear ? " + e.y * (p - i)" : "")
    << "; }\n  return clamp(o, vec4f(0.0), vec4f(1.0));\n}\n";
  const bool noise = m >> 15 & 1;
  // the unit's own noise: at each corner of a grid a slope drawn from the corner's place, by two small tables of
  // the hardware's (their 16 numbers of 4 bits, the first lowest), then the four mixed by the noise map
  if (noise)
    w << "fn pt_pick(low: u32, high: u32, i: u32) -> u32 { return (select(low, high, i > 7u) >> (4u * (i & 7u))) & 15u; }\n"
         "fn pt_random(v: u32) -> u32 { return (((v % 9u + 2u) * 3u) & 15u) ^ pt_pick(0xC7948A40u, 0xB2FBEDF5u, (v / 9u) & 15u); }\n"
         "fn pt_slope(x: u32, y: u32) -> f32 {\n  let a = pt_random(x);\n  var b = pt_random(y);\n"
         "  b += select(0u, 4u, (a & 3u) == 1u);\n  b ^= (a & 1u) * 6u;\n  b = (b + 10u + a) & 15u;\n"
         "  return f32(b ^ pt_pick(0x54708F2Au, 0xE39D62D5u, a)) * (2.0 / 15.0) - 1.0;\n}\n"
         "fn pt_noise(at: vec2f) -> vec2f {\n  let n = dr.lut.z + 1280u;\n  let pu = lut_data[n + 128u];\n"
         "  let pv = lut_data[n + 129u];\n  let place = abs(at + vec2f(pu.y, pv.y)) * lut_data[n + 130u] * 9.0;\n"
         "  let corner = vec2u(floor(place));\n  let p = place - floor(place);\n  let sum = p.x + p.y;\n"
         "  let a = pt_slope(corner.x, corner.y) * sum;\n  let b = pt_slope(corner.x + 1u, corner.y) * (sum - 1.0);\n"
         "  let c = pt_slope(corner.x, corner.y + 1u) * (sum - 1.0);\n  let d = pt_slope(corner.x + 1u, corner.y + 1u) * (sum - 2.0);\n"
         "  let x = pt_map(1280u, p.x);\n  let y = pt_map(1280u, p.y);\n"
         "  return mix(mix(a, b, x), mix(c, d, x), y) * vec2f(pu.x, pv.x);\n}\n";
  const std::string moved = noise ? "n" : "a";
  w << "fn proctex(coords: vec2f) -> vec4f {\n  let a = abs(coords);\n";
  if (noise) w << "  let n = abs(a + pt_noise(a));\n";
  w << "  let su = " << moved << ".x + " << shift("a.y", m >> 16 & 3, cu)
    << ";\n  let sv = " << moved << ".y + " << shift("a.x", m >> 18 & 3, cv) << ";\n  let u = " << wrap("su", cu) << ";\n  let v = "
    << wrap("sv", cv) << ";\n  var o = pt_color(pt_map(0u, " << mix(m >> 6 & 0xF) << "));\n";
  if (m >> 14 & 1) w << "  o.a = pt_map(128u, " << mix(m >> 10 & 0xF) << ");\n";
  w << "  return o;\n}\n";
  return w.str();
}

} // namespace

namespace {

// how many of its three inputs a combiner reads
constexpr uint32_t kCopy = 1 + 3; // Config::logic_mode of the operation that writes the color as it is
constexpr uint32_t kInvertedCopy = 1 + 5, kInvert = 1 + 7; // its complement, the buffer's

int inputs_read(uint32_t op) { return op == 0 ? 1 : (op == 4 || op == 8 || op == 9) ? 3 : 2; }

// Games leave in the registers what no pixel depends on: the inputs a combiner does not read, stages that only hand on
// the one before, texture units nothing reads, the settings of tables and lights that are off. Draws that differ by
// these only have the same shaders once they are cleared, and each pipeline less is one a phone's driver does not
// compile. Nothing here may change a picture.
void forget_unread(Config& c) {
  uint32_t reads = 0;        // texture units, a bit each (3: the procedural one)
  uint32_t buffer_reads = 0; // stages that read the combiners' buffer, a bit each
  for (int stage = 0; stage < 6; ++stage) {
    uint32_t &source = c.tev[stage][0], &operand = c.tev[stage][1], &combiner = c.tev[stage][2], &scale = c.tev_scale[stage];
    if (passthrough(c, stage)) {
      source = 0x000F000F, operand = 0, combiner = 0, scale = 0;
      continue;
    }
    // the operations past the last one hand on their first input
    uint32_t color_op = combiner & 0xF, alpha_op = combiner >> 16 & 0xF;
    if (color_op > 9) color_op = 0;
    if (alpha_op > 9 || alpha_op == 6 || alpha_op == 7 || color_op == 7) alpha_op = 0;
    uint32_t s = 0, o = 0;
    const auto read = [&](int shift) {
      uint32_t from = source >> shift & 0xF;
      if (from >= 0x7 && from != 0xD && from != 0xE) from = 0xF; // the stage before
      if (from == 1 && !c.lighting) from = 0;                    // without lights, the vertex color
      if (from >= 3 && from <= 6) reads |= 1u << (from - 3);
      if (from == 0xD) buffer_reads |= 1u << stage;
      return from << shift;
    };
    for (int i = 0; i < 3; ++i) {
      if (i < inputs_read(color_op)) {
        const uint32_t way = operand >> (i * 4) & 0xF;
        s |= read(i * 4);
        o |= (way <= 5 || way == 8 || way == 9 || way == 0xC || way == 0xD ? way : 0) << (i * 4);
      } else {
        s |= 0xFu << (i * 4);
      }
      if (i < inputs_read(alpha_op) && color_op != 7) {
        s |= read(16 + i * 4);
        o |= (operand >> (12 + i * 4) & 7) << (12 + i * 4);
      } else {
        s |= 0xFu << (16 + i * 4);
      }
    }
    // sums and products: their first two inputs in one order
    const auto in_order = [&](uint32_t op, int from, int way, uint32_t bits) {
      if (op == 0 || op == 4 || op == 5) return;
      const uint32_t s0 = s >> from & 0xF, s1 = s >> (from + 4) & 0xF, o0 = o >> way & bits, o1 = o >> (way + 4) & bits;
      if (s0 < s1 || (s0 == s1 && o0 <= o1)) return;
      s = (s & ~(0xFFu << from)) | s1 << from | s0 << (from + 4);
      o = (o & ~((bits | bits << 4) << way)) | o1 << way | o0 << (way + 4);
    };
    in_order(color_op, 0, 0, 0xF);
    in_order(alpha_op, 16, 12, 7);
    source = s, operand = o, combiner = color_op | alpha_op << 16;
    if ((scale & 3) == 3) scale &= ~3u;
    if ((scale >> 16 & 3) == 3) scale &= ~(3u << 16);
    if (passthrough(c, stage)) source = 0x000F000F; // an operation past the last one, on the stage before
  }
  // what stage n puts in the buffer is there from stage n + 2 on
  uint32_t updates = 0;
  for (int stage = 0; stage < 4; ++stage)
    if (buffer_reads >> (stage + 2)) updates |= c.buffer_update & (0x1100u << stage);
  c.buffer_update = updates;

  if (c.lighting) {
    const uint32_t config = c.light_config0 >> 4 & 0xF;
    const uint32_t bump = c.light_config0 >> 28 & 3;
    uint32_t used = 0xF << 4 | 3u << 2 | 1u << 27; // the configuration, fresnel's two, clamped highlights
    if (bump == 1 || bump == 2) {
      const uint32_t unit = c.light_config0 >> 22 & 3;
      reads |= 1u << unit;
      used |= 3u << 28 | 3u << 22 | (bump == 1 ? 1u << 30 : 0u);
    }
    const bool shadow = c.light_config0 & 1;
    if (shadow) {
      const uint32_t unit = c.light_config0 >> 24 & 3;
      reads |= 1u << unit;
      used |= 1u | 3u << 24 | 0xFu << 16;
    }
    // the tables: 0 and 1 distributions, 2 spotlights, 3 fresnel, 4 to 6 reflections (blue, green, red)
    static const int tables[7] = {kDistribution0, kDistribution1, kSpotlight, kFresnel, kReflectBlue, kReflectGreen, kReflectRed};
    static const int disabled[7] = {16, 17, -1, 19, 22, 21, 20};
    bool spots = false;
    for (uint32_t slot = 0; slot < c.light_count; ++slot) spots |= (c.light_flags[slot] >> 5 & 1) != 0;
    uint32_t off = 0, absolute = 0, input = 0, scale = 0;
    for (int t = 0; t < 7; ++t) {
      const bool on = t == 2 ? spots : (c.light_config1 >> disabled[t] & 1) == 0 && supported(config, tables[t]);
      if (on) absolute |= 2u << (t * 4), input |= 7u << (t * 4), scale |= 7u << (t * 4);
      else if (t != 2) off |= 1u << disabled[t];
    }
    // where fresnel goes also says whose alpha the shadow darkens
    if ((off >> 19 & 1) && !(shadow && (c.light_config0 >> 19 & 1))) used &= ~(3u << 2);
    c.light_config0 &= used;
    c.light_config1 = off; // the rest of it is in light_flags
    c.lut_absolute &= absolute, c.lut_input &= input, c.lut_scale &= scale;
    uint32_t slots = 0; // a light's number chooses its spot and distance tables, no more
    for (uint32_t slot = 0; slot < c.light_count; ++slot) {
      uint32_t& flags = c.light_flags[slot];
      if (!shadow) flags &= ~(1u << 6);
      if (flags & (3u << 4)) slots |= c.light_slots & 7u << (slot * 4);
    }
    c.light_tables = slots;
  }

  c.textures &= reads;
  if (!(c.textures & 1)) c.texture0_type = 0;
  if (!(reads & 8)) c.proctex = c.proctex_coord = c.proctex_mode = c.proctex_lut = c.proctex_offset = 0;
  if (!(c.textures & 1)) c.texture0_projected = false;
  if (!(c.textures & 4)) c.texture2_coord1 = false;
  if (c.alpha_test == 2) c.alpha_test = 0; // always passes

  // the operations on bits that no blending stands for are a plain copy, as is blending with the source alone
  if (c.logic_mode == 0) {
    const uint32_t color = c.blend & 7, alpha = c.blend >> 8 & 7;
    c.blend &= 0xFFFF0707;
    if (color == 0 && alpha == 0 && c.blend >> 16 == 0x0101) c.logic_mode = kCopy;
  } else if (c.logic_mode != 1 && c.logic_mode != 5 && c.logic_mode != 7 && c.logic_mode != kInvertedCopy &&
             c.logic_mode != kInvert) {
    c.logic_mode = kCopy;
  }
  if (c.color_mask == 0 && c.logic_mode != 7) c.logic_mode = kCopy;
  if (c.logic_mode != 0) c.blend = 0;
}

} // namespace

void Config::forget_inputs(uint32_t read) {
  std::vector<Field> kept;
  size_t at = 0;
  for (uint32_t l = 0; l < loader_count; ++l) {
    const uint32_t n = loader_fields[l];
    loader_fields[l] = 0;
    for (uint32_t i = 0; i < n; ++i, ++at)
      if (read >> (fields[at].input & 0xF) & 1) kept.push_back(fields[at]), ++loader_fields[l];
  }
  fields = std::move(kept);
  while (loader_count > 0 && loader_fields[loader_count - 1] == 0) --loader_count;
}

std::vector<uint32_t> Config::key() const {
  std::vector<uint32_t> k;
  k.reserve(104 + fields.size() * 4);
  k.insert(k.end(), {static_cast<uint32_t>(program), static_cast<uint32_t>(program >> 32), entry, output_mask, output_total});
  k.insert(k.end(), output_map, output_map + 7);
  k.push_back(loader_count);
  k.insert(k.end(), loader_fields, loader_fields + 12);
  for (const Field& field : fields) k.insert(k.end(), {field.offset, field.type, field.count, field.input});
  k.insert(k.end(), {aligned, plain_depth, upside_down, textures, texture0_projected, texture2_coord1, anisotropy | plain_textures << 8});
  for (int s = 0; s < 6; ++s) k.insert(k.end(), {tev[s][0], tev[s][1], tev[s][2], tev_scale[s]});
  k.insert(k.end(), {buffer_update, alpha_test, fog, fog_flip, lighting && !general ? 1u | light_variant << 8 : static_cast<uint32_t>(lighting), light_count | (light_count > 1 ? 0x100u : 0u) /* of old: from_key() */, light_tables, light_config0,
                     light_config1});
  k.insert(k.end(), light_flags, light_flags + 8);
  k.insert(k.end(), {lut_absolute, lut_input, lut_scale, logic_mode, blend, color_mask, depth_test, depth_write,
                     stencil, stencil_test, stencil_op, cull});
  // two words more, where no other key has the same length (a field is four)
  if (const uint32_t more = features()) k.insert(k.end(), {0x4D4F5245u, more});
  if (straight) k.insert(k.end(), {booleans, integers[0], integers[1], integers[2], integers[3]});
  k.insert(k.end(), {proctex, proctex_coord, proctex_mode, proctex_lut,
                     proctex_offset, general ? 1u : worked ? 2u : straight ? leaner ? 4u : 3u : 0u});
  return k;
}

Config configure(const pica::State& state, const vertex::Layout& layout) {
  const auto& r = state.regs;
  Config c;
  c.program = shadergen::program_key(state.vs);
  c.entry = state.vs.entry_point;
  c.output_mask = r[pica::kRegVsBlock + 0x0D] & 0xFFFF;
  c.output_total = r[0x04F] & 7;
  for (int i = 0; i < 7; ++i) c.output_map[i] = r[0x050 + i];
  c.loader_count = static_cast<uint32_t>(layout.loaders.size());
  for (size_t l = 0; l < layout.loaders.size(); ++l) {
    c.loader_fields[l] = static_cast<uint32_t>(layout.loaders[l].fields.size());
    for (const auto& field : layout.loaders[l].fields) c.fields.push_back({field.offset, field.type, field.count, field.input});
  }
  c.topology = r[0x25E] >> 8 & 3;
  c.upside_down = (r[0x11E] >> 24 & 1) == 0;

  c.textures = r[0x080] & 7;
  c.anisotropy = texture_anisotropy > 1 ? static_cast<uint32_t>(std::min(texture_anisotropy, 16)) : 0u;
  c.texture0_projected = (r[0x083] >> 28 & 7) == 3;
  c.texture2_coord1 = r[0x080] >> 13 & 1;
  const uint32_t type = r[0x083] >> 28 & 7;
  if (type == 1 || type == 2 || type == 4) c.texture0_type = type;
  if (type == 5) c.textures &= ~1u; // disabled
  if (r[0x080] >> 10 & 1) {
    c.proctex = 1, c.proctex_coord = r[0x080] >> 8 & 3;
    c.proctex_mode = r[0x0A8] & 0xFFFFF, c.proctex_lut = r[0x0AC] & 0x7F807, c.proctex_offset = r[0x0AD] & 0xFF;
  }
  static const uint32_t stages[6] = {0x0C0, 0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8};
  for (int s = 0; s < 6; ++s) {
    c.tev[s][0] = r[stages[s]] & 0x0FFF0FFF;
    c.tev[s][1] = r[stages[s] + 1] & 0x00777FFF;
    c.tev[s][2] = r[stages[s] + 2] & 0x000F000F;
    c.tev_scale[s] = r[stages[s] + 4] & 0x00030003;
  }
  c.buffer_update = r[0x0E0] & 0xFF00;
  c.alpha_test = r[0x104] & 1 ? (r[0x104] >> 4 & 7) + 1 : 0;
  c.fog = (r[0x0E0] & 7) == 5 || (r[0x0E0] & 7) == 1; // 1: linear, a table of its own (Renderer::record)
  c.fog_flip = c.fog && (r[0x0E0] >> 16 & 1);
  c.lighting = (r[0x08F] & 1) && !(r[0x1C6] & 1) && reads_lighting(c);
  c.light_variant = c.lighting ? lighting_variant : 0;
  if (c.lighting) {
    c.light_count = (r[0x1C2] & 7) + 1;
    c.light_slots = r[0x1D9] & 0x77777777;
    c.light_config0 = r[0x1C3];
    c.light_config1 = r[0x1C4];
    const uint32_t config = c.light_config0 >> 4 & 0xF;
    for (uint32_t slot = 0; slot < c.light_count; ++slot) {
      const uint32_t number = c.light_slots >> (slot * 4) & 7;
      const uint32_t block9 = r[0x140 + number * 0x10 + 9];
      uint32_t flags = block9 & 0xF;
      if ((c.light_config1 >> (24 + number) & 1) == 0) flags |= 1 << 4;
      if ((c.light_config1 >> (8 + number) & 1) == 0 && supported(config, kSpotlight)) flags |= 1 << 5;
      if ((c.light_config1 >> number & 1) == 0) flags |= 1 << 6;
      c.light_flags[slot] = flags;
    }
    c.lut_absolute = r[0x1D0];
    c.lut_input = r[0x1D1];
    c.lut_scale = r[0x1D2];
  }
  const bool blending = r[0x100] >> 8 & 1;
  c.logic_mode = blending ? 0 : (r[0x102] & 0xF) + 1;
  if (blending) {
    c.blend = r[0x101];
    // WebGPU has one constant: a color blended by the constant color on one side and by the constant alpha on the
    // other gets its source's factor in the shader
    const auto constant = [](uint32_t factor) { return factor == 10 || factor == 11 ? 1 : factor == 12 || factor == 13 ? 2 : 0; };
    const int source = constant(c.blend >> 16 & 0xF), destination = constant(c.blend >> 20 & 0xF);
    const bool factors = (c.blend & 7) != 3 && (c.blend & 7) != 4; // minimum and maximum take none
    if (factors && source && destination && source != destination)
      c.premultiplied = true, c.blend = (c.blend & ~0xF0000u) | 0x10000u;
  }
  c.color_mask = r[0x113] != 0 ? (r[0x107] >> 8 & 0xF) : 0;
  const bool writable = r[0x115] != 0;
  c.depth_test = r[0x107] & 1 ? (r[0x107] >> 4 & 7) + 1 : 0;
  c.depth_write = writable && (r[0x107] >> 12 & 1);
  // the console's usual depth: scale -1, no offset, z rather than w
  c.plain_depth = (r[0x04D] & 0xFFFFFF) == 0xBF0000 && (r[0x04E] & 0x7FFFFF) == 0 && (r[0x06D] & 1) == 1;
  if ((r[0x116] & 3) == 3) {
    const bool enabled = r[0x105] & 1;
    const bool changes = writable && (r[0x105] >> 8 & 0xFF) != 0 && (r[0x106] & 0x777) != 0;
    c.stencil = enabled || changes;
    if (c.stencil) {
      c.stencil_test = (enabled ? (r[0x105] >> 4 & 7) : 1) | (writable ? r[0x105] & 0xFF00 : 0) |
                       (r[0x105] & 0xFF000000);
      c.stencil_op = r[0x106] & 0x777;
    }
  }
  c.cull = r[0x040] & 3;
  c.clip_plane = r[0x047] & 1;
  c.flat = r[0x058] & 1;
  if ((r[0x100] & 3) == 3) {
    // a shadow map: the fragment's depth and green go in the color buffer by a rule of their own, the output stage's
    // settings are not looked at
    c.shadow_map = true, c.premultiplied = false;
    c.alpha_test = 0, c.logic_mode = kCopy, c.blend = 0, c.color_mask = 0xF;
    c.depth_test = 0, c.depth_write = false, c.stencil = false, c.stencil_test = c.stencil_op = 0;
    c.plain_depth = true; // no depth buffer
  }
  if ((r[0x0E0] & 7) == 7) {
    // shortcut: gas is not drawn (its shading is not documented): a transparent pixel in its place, which is stage 0
    // handing on its constant, zero (Renderer::record)
    for (int s = 0; s < 6; ++s) c.tev[s][0] = 0x000F000F, c.tev[s][1] = c.tev[s][2] = c.tev_scale[s] = 0;
    c.tev[0][0] = 0x000E000E;
    c.buffer_update = 0, c.alpha_test = 0, c.lighting = false;
    c.light_count = c.light_slots = c.light_config0 = c.light_config1 = c.lut_absolute = c.lut_input = c.lut_scale = 0;
    for (uint32_t& flags : c.light_flags) flags = 0;
  }
  forget_unread(c);
  return c;
}

namespace {

const char* kDrawStruct = R"(struct Draw {
  loaders: array<vec4u, 12>,
  defaults: array<vec4f, 16>,
  clip: vec4f,
  depth: vec4f,
  tev_constant: array<vec4f, 6>,
  buffer_color: vec4f,
  fog_color: vec4f,
  alpha_reference: vec4u,
  texture_size: array<vec4u, 3>,
  texture_border: array<vec4f, 3>,
  texture_lod: array<vec4f, 3>,
  lut: vec4u,
  global_ambient: vec4f,
  general_tev: array<vec4u, 6>,
  general: vec4u,
  general_light: vec4u,
  general_lut: vec4u,
  general_flags: array<vec4u, 2>,
  lights: array<array<vec4f, 9>, 8>,
}
@group(0) @binding(1) var<uniform> dr: Draw;
)";

const char* kVOut = R"(struct VOut {
  @builtin(position) position: vec4f,
  @location(0) color: vec4f,
  @location(1) uv01: vec4f,
  @location(2) uv2: vec2f,
  @location(3) quaternion: vec4f,
  @location(4) view: vec3f,
  @location(5) uv0w: f32,
}
)";

// what features() add to both
const char* kDrawExtra = R"(  clip_plane: vec4f,
  shadow: vec4u,
  shadow_fade: vec4f,
  blend_source: vec4f,
)";

std::string draw_struct(const Config& c) {
  std::string text = kDrawStruct;
  if (c.features()) text.insert(text.find("}\n"), kDrawExtra);
  return text;
}

std::string vout_struct(const Config& c) {
  std::string text = kVOut;
  if (c.clip_plane) text.insert(text.find("}\n"), "  @location(6) clip: f32,\n");
  if (c.flat) text.insert(text.find("color:"), "@interpolate(flat, first) ");
  return text;
}

// texture unit 0 by a direction: a face of the cube, as OpenGL chooses it and lays it out (the PICA has the rows of
// its textures the other way up), then a 2D texture; no blending from one face to the next
const char* kCubeFace = R"(
fn on_face(v: vec3f, face: u32) -> vec3f { // along the face's s and t, and away from the center
  switch face {
    case 0u: { return vec3f(-v.z, -v.y, v.x); }
    case 1u: { return vec3f(v.z, -v.y, -v.x); }
    case 2u: { return vec3f(v.x, v.z, v.y); }
    case 3u: { return vec3f(v.x, -v.z, -v.y); }
    case 4u: { return vec3f(v.x, -v.y, v.z); }
    default: { return vec3f(-v.x, -v.y, -v.z); }
  }
}
fn face_of(v: vec3f) -> u32 {
  let a = abs(v);
  if (a.x > a.y && a.x > a.z) { return select(1u, 0u, v.x > 0.0); }
  if (a.y > a.z) { return select(3u, 2u, v.y > 0.0); }
  return select(5u, 4u, v.z > 0.0);
}
)";
const char* kCubeUnit = R"(
fn unit0(uvw: vec3f) -> vec4f {
  let along_x = dpdx(uvw);
  let along_y = dpdy(uvw);
  let size = dr.texture_size[0];
  let face = face_of(uvw);
  let p = on_face(uvw, face);
  let px = on_face(along_x, face);
  let py = on_face(along_y, face);
  let uv = p.xy / p.z * 0.5 + 0.5;
  let st = vec2f(uv.x, 1.0 - uv.y);
  let ws = (size.w >> 12u) & 7u;
  let wt = (size.w >> 8u) & 7u;
  if ((border(ws) && (st.x < 0.0 || st.x >= 1.0)) || (border(wt) && (st.y < 0.0 || st.y >= 1.0))) { return dr.texture_border[0]; }
  var level = 0.0;
  if (size.z > 1u) {
    let texels = vec2f(f32(size.x), f32(size.y)) * 0.5 / (p.z * p.z);
    let dx = (px.xy * p.z - p.xy * px.z) * texels;
    let dy = (py.xy * p.z - p.xy * py.z) * texels;
    let lod = dr.texture_lod[0];
    let l = clamp(0.5 * log2(max(dot(dx, dx), dot(dy, dy))) + lod.x, lod.y, lod.z);
    level = select(0.0, l, l > 0.0);
  }
  return textureSampleLevel(tex0, smp0, st, face, level);
}
)";
// a shadow map read: each texel is a depth (alpha, blue, green: 24 bits) and a strength (red), which is what the
// unit gives where the depth is no nearer than the coordinates' w; linear filtering mixes the results
const char* kShadowTexel = R"(
fn wrapped(mode: u32, at: i32, size: i32) -> i32 {
  switch mode {
    // (the division of whole numbers is hundreds of instructions on some GPUs; these fit a float)
    case 2u, 6u, 7u: { return at - size * i32(floor(f32(at) / f32(size))); }
    case 3u: {
      let m = at - 2 * size * i32(floor(f32(at) / f32(2 * size)));
      return select(m, 2 * size - 1 - m, m >= size);
    }
    default: { return clamp(at, 0, size - 1); }
  }
}
fn shadow_texel(at: vec2i, LAYER_ARGUMENT size: vec2i) -> vec4f {
  let ws = (dr.texture_size[0].w >> 12u) & 7u;
  let wt = (dr.texture_size[0].w >> 8u) & 7u;
  if ((border(ws) && (at.x < 0 || at.x >= size.x)) || (border(wt) && (at.y < 0 || at.y >= size.y))) { return dr.texture_border[0]; }
  return textureLoad(tex0, vec2i(wrapped(ws, at.x, size.x), wrapped(wt, at.y, size.y)), LAYER 0);
}
// (24 bits fit a float)
fn shadow_of(texel: vec4f, z: f32) -> f32 {
  let b = round(texel * 255.0);
  return select(0.0, texel.r, z <= b.a * 65536.0 + b.b * 256.0 + b.g);
}
fn shadow_at(uv: vec2f, LAYER_ARGUMENT depth: f32) -> vec4f {
  let z = max(trunc(min(depth, 1.0) * 16777215.0) - f32(dr.shadow.x), 0.0);
  let size = vec2i(textureDimensions(tex0)); // at a resolution scale the map is larger than the console's
  let place = vec2f(uv.x, 1.0 - uv.y) * vec2f(size);
  if ((dr.texture_size[0].w & 2u) == 0u) { return vec4f(shadow_of(shadow_texel(vec2i(floor(place)), LAYER size), z)); }
  let corner = floor(place - 0.5);
  let part = place - 0.5 - corner;
  let i = vec2i(corner);
  var a: vec4f;
  var b: vec4f;
  var c: vec4f;
  var d: vec4f;
  if (all(i >= vec2i(0)) && all(i < size - 1)) { // away from the map's edges nothing wraps
    a = textureLoad(tex0, i, LAYER 0);
    b = textureLoad(tex0, i + vec2i(1, 0), LAYER 0);
    c = textureLoad(tex0, i + vec2i(0, 1), LAYER 0);
    d = textureLoad(tex0, i + vec2i(1, 1), LAYER 0);
  } else {
    a = shadow_texel(i, LAYER size);
    b = shadow_texel(i + vec2i(1, 0), LAYER size);
    c = shadow_texel(i + vec2i(0, 1), LAYER size);
    d = shadow_texel(i + vec2i(1, 1), LAYER size);
  }
  return vec4f(mix(mix(shadow_of(a, z), shadow_of(b, z), part.x), mix(shadow_of(c, z), shadow_of(d, z), part.x), part.y));
}
)";
const char* kShadowUnit = R"(
fn unit0(uvw: vec3f) -> vec4f {
  var uv = uvw.xy;
  if (dr.shadow.y == 0u) { uv = uv / uvw.z; }
  return shadow_at(uv, abs(uvw.z));
}
)";
const char* kShadowCubeUnit = R"(
fn unit0(uvw: vec3f) -> vec4f {
  let face = face_of(uvw);
  let p = on_face(uvw, face);
  return shadow_at(p.xy / p.z * 0.5 + 0.5, face, p.z);
}
)";

std::string unit0_functions(uint32_t type) {
  std::string out = type == 2 ? "" : kCubeFace;
  if (type == 1) return out + kCubeUnit;
  std::string texel = kShadowTexel;
  const auto fill = [&](const std::string& name, const std::string& text) {
    for (size_t at = 0; (at = texel.find(name, at)) != std::string::npos; at += text.size()) texel.replace(at, name.size(), text);
  };
  fill("LAYER_ARGUMENT", type == 4 ? "layer: u32," : "");
  fill("LAYER", type == 4 ? "layer," : "");
  return out + texel + (type == 4 ? kShadowCubeUnit : kShadowUnit);
}

// a fragment into a shadow map, its words (depth << 8 | strength) in a buffer: where it is nearer than what is there,
// one with no green puts its depth there, any other darkens (its green, more of it near what casts the shadow) and
// leaves the depth
const char* kShadowMap = R"(@group(2) @binding(0) var<storage, read_write> shadow_map: array<atomic<u32>>;
fn cast_shadow(place: vec2u, d: u32, green: u32) {
  let at = place.y * dr.shadow.z + place.x;
  var known = atomicLoad(&shadow_map[at]);
  loop {
    let there = known >> 8u;
    if (d >= there) { break; }
    var word = (d << 8u) | (known & 0xFFu);
    if (green != 0u) {
      let fade = dr.shadow_fade.x + dr.shadow_fade.y * (f32(d) / f32(there));
      let strength = select(255u, u32(clamp(f32(green) / fade, 0.0, 255.0)), fade != 0.0);
      if (strength >= (known & 0xFFu)) { break; }
      word = (known & 0xFFFFFF00u) | strength;
    }
    let put = atomicCompareExchangeWeak(&shadow_map[at], known, word);
    if (put.exchanged) { break; }
    known = put.old_value;
  }
}
)";

} // namespace

// what vertex_batch::straight's text calls: shadergen_vertex.cpp's, with nothing to branch over
const char* kStraight =
    "fn cu(i: i32) -> vec4f { let k = clamp(i, 0, 95); return select(vec4f(0.0), vsu.c[k], i == k); }\n"
    "fn pmul1(a: f32, b: f32) -> f32 { let p = a * b; return select(p, 0.0, (p != p) & (a == a) & (b == b)); }\n"
    "fn pmax1(a: f32, b: f32) -> f32 { return select(b, a, a > b); }\n"
    "fn pmin1(a: f32, b: f32) -> f32 { return select(b, a, a < b); }\n";

uint64_t Config::outputs() const {
  uint64_t out = 0;
  for (const Slot& slot : semantics(*this).slots)
    if (slot.reg >= 0) out |= uint64_t{1} << (slot.reg * 4 + slot.component);
  return out;
}

void Config::position(int (&to)[4]) const {
  const Semantics s = semantics(*this);
  for (int k = 0; k < 4; ++k) to[k] = s.slots[k].reg < 0 ? -1 : s.slots[k].reg * 4 + s.slots[k].component;
}

bool Config::depth_first() const {
  return lighting && light_count >= 4 && depth_write && (depth_test == 6 || depth_test == 8) && !stencil && alpha_test == 0 &&
         logic_mode == kCopy && !shadow_map && color_mask != 0;
}

// the mark of those drawn twice, whose two vertex stages must place a vertex the same
const char* kDepthFirst = "// depth first\n";

std::string vertex_wgsl(const Config& c, const std::string& program, uint32_t inputs) {
  std::ostringstream w;
  if (c.depth_first()) w << kDepthFirst;
  if (c.worked) {
    std::string out = vout_struct(c);
    if (c.depth_first()) out.insert(out.find("@builtin(position)"), "@invariant ");
    w << out << "@vertex fn vs(@location(0) position: vec4f, @location(1) color: vec4f, @location(2) uv01: vec4f,\n"
         "              @location(3) quaternion: vec4f, @location(4) view: vec4f, @location(5) uv2: vec4f) -> VOut {\n"
         "  var vout: VOut;\n  vout.position = position;\n  vout.color = color;\n  vout.uv01 = uv01;\n  vout.uv2 = uv2.xy;\n"
         "  vout.quaternion = quaternion;\n  vout.view = view.xyz;\n  vout.uv0w = view.w;\n"
      << (c.clip_plane ? "  vout.clip = uv2.z;\n" : "") << "  return vout;\n}\n";
    return w.str();
  }
  w << shadergen::kVertexUniformsWgsl;
  w << draw_struct(c);
  w << "@group(0) @binding(0) var<uniform> vsu: PicaVsUniforms;\n"
       "@group(0) @binding(2) var<storage, read> arena: array<u32>;\n";
  w << (c.straight ? kStraight : program.c_str());
  std::string out = vout_struct(c);
  // the same place for the same vertex in every pipeline: a scene drawn twice, the second time where the depth is equal
  if (c.straight || c.depth_first()) out.insert(out.find("@builtin(position)"), "@invariant ");
  w << out;
  // the four bytes from any address
  w << "fn word(a: u32) -> u32 {\n  let s = (a & 3u) * 8u;\n  let low = arena[a >> 2u];\n"
       "  if (s == 0u) { return low; }\n  return (low >> s) | (arena[(a >> 2u) + 1u] << (32u - s));\n}\n";

  // vertex stage
  w << "@vertex fn vs(@builtin(vertex_index) vi: u32) -> VOut {\n";
  if (!c.straight) w << "  var v: array<vec4f, 16>;\n";
  for (int i = 0; i < 16; ++i)
    if (!c.straight) w << "  v[" << i << "] = dr.defaults[" << i << "];\n";
    else if (inputs >> i & 1) w << "  var v" << i << " = dr.defaults[" << i << "];\n";
  size_t field_index = 0;
  for (uint32_t l = 0; l < c.loader_count; ++l) {
    w << "  {\n    let base = dr.loaders[" << l << "].x + vi * dr.loaders[" << l << "].y;\n";
    // each word of the vertex the fields lie in read once
    const bool aligned = c.aligned >> l & 1;
    std::set<uint32_t> words;
    for (uint32_t i = 0; i < c.loader_fields[l]; ++i, ++field_index) {
      const Field& fd = c.fields[field_index];
      std::string comps[4] = {"0.0", "0.0", "0.0", "1.0"};
      for (uint32_t k = 0; k < fd.count; ++k) {
        const uint32_t size = fd.type <= 1 ? 1 : fd.type == 2 ? 2 : 4;
        const uint32_t at = fd.offset + k * size, bit = (at & 3) * 8;
        std::string value;
        if ((at & 3) + size <= 4) { // inside one word from the vertex's start
          value = "w" + std::to_string(l) + "_" + std::to_string(at >> 2);
          if (words.insert(at >> 2).second)
            w << "    let " << value << " = " << (aligned ? "arena[(base >> 2u) + " + u(at >> 2) + "]" : "word(base + " + u(at & ~3u) + ")") << ";\n";
        } else {
          value = "word(base + " + u(at) + ")";
        }
        const uint32_t from = (at & 3) + size <= 4 ? bit : 0;
        switch (fd.type) {
        case 0: comps[k] = "f32(extractBits(bitcast<i32>(" + value + "), " + u(from) + ", 8u))"; break;
        case 1: comps[k] = "f32(extractBits(" + value + ", " + u(from) + ", 8u))"; break;
        case 2: comps[k] = "f32(extractBits(bitcast<i32>(" + value + "), " + u(from) + ", 16u))"; break;
        default: comps[k] = "bitcast<f32>(" + value + ")"; break;
        }
      }
      w << "    v" << (c.straight ? "" : "[") << fd.input << (c.straight ? "" : "]") << " = vec4f(" << comps[0] << ", " << comps[1] << ", " << comps[2] << ", "
        << comps[3] << ");\n";
    }
    w << "  }\n";
  }
  w << (c.straight ? program : "  let o = pica_vs(v);\n");
  const Semantics s = semantics(c);
  const auto pick = [&](const Slot& slot) {
    return !c.straight || slot.reg < 0 ? draw::pick(slot) : "o" + std::to_string(slot.reg) + "xyzw"[slot.component];
  };
  w << "  let pos = vec4f(" << pick(s.slots[0]) << ", " << pick(s.slots[1]) << ", " << pick(s.slots[2]) << ", "
    << pick(s.slots[3]) << ");\n";
  w << "  var vout: VOut;\n";
  const std::string y_sign = c.upside_down ? "-" : "";
  w << "  vout.position = vec4f(dr.clip.x * pos.x + dr.clip.y * pos.w, " << y_sign
    << "(dr.clip.z * pos.y + dr.clip.w * pos.w), " << "-pos.z, pos.w);\n";
  w << "  vout.color = vec4f(" << pick(s.slots[8]) << ", " << pick(s.slots[9]) << ", " << pick(s.slots[10]) << ", "
    << pick(s.slots[11]) << ");\n";
  w << "  vout.uv01 = vec4f(" << pick(s.slots[12]) << ", " << pick(s.slots[13]) << ", " << pick(s.slots[14]) << ", "
    << pick(s.slots[15]) << ");\n";
  w << "  vout.uv2 = vec2f(" << pick(s.slots[22]) << ", " << pick(s.slots[23]) << ");\n";
  w << "  vout.uv0w = " << pick(s.slots[16]) << ";\n";
  w << "  vout.quaternion = vec4f(" << pick(s.slots[4]) << ", " << pick(s.slots[5]) << ", " << pick(s.slots[6])
    << ", " << pick(s.slots[7]) << ");\n";
  w << "  vout.view = vec3f(" << pick(s.slots[18]) << ", " << pick(s.slots[19]) << ", " << pick(s.slots[20]) << ");\n";
  if (c.clip_plane) w << "  vout.clip = dot(dr.clip_plane, pos);\n";
  w << "  return vout;\n}\n";
  return w.str();
}


// the fragment stage for any configuration but the procedural texture's, from the uniforms: the same arithmetic as
// fragment_wgsl and lighting_function write out for one
const char* kGeneralWgsl = R"(
var<private> s_color: vec4f;
var<private> s_primary: vec4f;
var<private> s_secondary: vec4f;
var<private> s_t0: vec4f;
var<private> s_t1: vec4f;
var<private> s_t2: vec4f;
var<private> s_prev: vec4f;
// The combiners without a branch for each choice (a compiler puts every call in place, and SwiftShader's took gigabytes
// over the switches) and without an array that a number of the draw's looks into: phones' GPUs keep those in memory or
// in so many registers that few pixels are worked on at once, and a picture took half a second. A stage's sources by
// their number: 0 to 6 the draw's (3 and 6 the first texture), 13 the buffer, 14 the constant, 15 the stage before
var<private> s_buffer: vec4f;
var<private> s_constant: vec4f;
fn source(id: u32) -> vec4f {
  let low = (id & 1u) != 0u;
  let mid = (id & 2u) != 0u;
  let four = (id & 4u) != 0u;
  let late = (id & 8u) != 0u || (id & 7u) == 7u;
  let first = select(select(s_color, s_primary, low), select(s_secondary, s_t0, low), mid);
  let second = select(select(s_t1, s_t2, low), s_t0, mid);
  let last = select(s_prev, select(s_buffer, s_constant, mid), (id & 15u) == 13u || (id & 15u) == 14u);
  return select(select(first, second, four), last, late);
}
// 0 the color, 2 its alpha, 4 red, 8 green, 12 blue, each less one (from 1) when odd
fn color_operand(s: vec4f, operand: u32) -> vec3f {
  let one = select(select(s.a, s.r, (operand & 4u) != 0u), select(s.g, s.b, (operand & 4u) != 0u), (operand & 8u) != 0u);
  let v = select(s.rgb, vec3f(one), operand > 1u);
  return select(v, vec3f(1.0) - v, (operand & 1u) != 0u);
}
// 0 the alpha, 2 red, 4 green, 6 blue, the same
fn alpha_operand(s: vec4f, operand: u32) -> f32 {
  let v = select(select(s.a, s.r, (operand & 2u) != 0u), select(s.g, s.b, (operand & 2u) != 0u), (operand & 4u) != 0u);
  return select(v, 1.0 - v, (operand & 1u) != 0u);
}
// color and alpha at once, each by its own operation
fn combine(op: vec4u, a: vec4f, b: vec4f, c: vec4f) -> vec4f {
  let one = vec4f(1.0);
  let sum = a + b;
  var r = select(a, a * b, op == vec4u(1u));
  r = select(r, min(sum, one), op == vec4u(2u));
  r = select(r, clamp(sum - one * 0.5, vec4f(0.0), one), op == vec4u(3u));
  r = select(r, a * c + b * (one - c), op == vec4u(4u));
  r = select(r, max(a - b, vec4f(0.0)), op == vec4u(5u));
  r = select(r, min(a * b + c, one), op == vec4u(8u));
  return select(r, min(sum, one) * c, op == vec4u(9u));
}
fn scale_of(raw: u32) -> f32 { return select(select(1.0, 4.0, (raw & 3u) == 2u), 2.0, (raw & 3u) == 1u); }
fn operand_of(g: vec4u, i: u32) -> vec4f {
  let of_color = (g.x >> (i * 4u)) & 15u;
  let of_alpha = (g.x >> (16u + i * 4u)) & 15u;
  let color = source(of_color);
  var alpha = color; // most often the same
  if (of_alpha != of_color) { alpha = source(of_alpha); }
  return vec4f(color_operand(color, (g.y >> (i * 4u)) & 15u), alpha_operand(alpha, (g.y >> (12u + i * 4u)) & 7u));
}
fn combiners(color: vec4f) {
  s_prev = color;
  s_buffer = vec4f(0.0);
  var next_buffer = dr.buffer_color;
  let updates = dr.general.y;
  for (var stage = 0u; stage < 6u; stage++) {
    let g = dr.general_tev[stage];
    if ((g.w & 0x80000000u) == 0u) {
      s_constant = dr.tev_constant[stage];
      let color_op = g.z & 15u;
      let alpha_op = (g.z >> 16u) & 15u;
      let a = operand_of(g, 0u);
      var b = a;
      if ((color_op | alpha_op) != 0u) { b = operand_of(g, 1u); }
      var c = a; // read by three operations only
      if (color_op == 4u || color_op > 7u || alpha_op == 4u || alpha_op > 7u) { c = operand_of(g, 2u); }
      var made = combine(vec4u(vec3u(color_op), alpha_op), a, b, c);
      let product = clamp(dot(a.rgb * 2.0 - 1.0, b.rgb * 2.0 - 1.0), 0.0, 1.0);
      made = select(made, vec4f(product), vec4<bool>(vec3<bool>(color_op == 6u || color_op == 7u), color_op == 7u));
      s_prev = clamp(made * vec4f(vec3f(scale_of(g.w)), scale_of(g.w >> 16u)), vec4f(0.0), vec4f(1.0));
    }
    s_buffer = next_buffer;
    let update = vec4<bool>(vec3<bool>(((updates >> (8u + stage)) & 1u) != 0u), ((updates >> (12u + stage)) & 1u) != 0u);
    next_buffer = select(next_buffer, s_prev, vec4<bool>(update & vec4<bool>(stage < 4u)));
  }
}
fn lut(table: u32, entry: u32, delta: f32) -> f32 {
  let e = lut_data[dr.lut.x + table * 256u + entry];
  return e.x + e.y * delta;
}
fn rotate(q: vec4f, v: vec3f) -> vec3f { let inner = cross(q.xyz, v); return v + 2.0 * cross(q.xyz, inner + v * q.w); }
fn unit_color(unit: u32) -> vec4f {
  switch unit { case 1u: { return s_t1; } case 2u: { return s_t2; } default: { return s_t0; } }
}
fn shade(quaternion_in: vec4f, view: vec3f) {
  let config0 = dr.general_light.x;
  let count = dr.general_light.z;
  let tables = dr.general_light.w;
  let config = (config0 >> 4u) & 15u;
  let ql = length(quaternion_in);
  let q = select(vec4f(0.0, 0.0, 0.0, 1.0), quaternion_in / ql, ql > 0.0);
  let shadow_on = (config0 & 1u) != 0u;
  var shadow = vec4f(1.0);
  if (shadow_on) {
    shadow = unit_color((config0 >> 24u) & 3u);
    if (((config0 >> 18u) & 1u) != 0u) { shadow = vec4f(1.0) - shadow; }
  }
  var surface_normal = vec3f(0.0, 0.0, 1.0);
  var tangent = vec3f(1.0, 0.0, 0.0);
  let bump = (config0 >> 28u) & 3u;
  if (bump == 1u) {
    surface_normal = unit_color((config0 >> 22u) & 3u).xyz * 2.0 - 1.0;
    if (((config0 >> 30u) & 1u) == 0u) {
      surface_normal.z = sqrt(max(1.0 - dot(surface_normal.xy, surface_normal.xy), 0.0));
    }
  } else if (bump == 2u) {
    tangent = unit_color((config0 >> 22u) & 3u).xyz * 2.0 - 1.0;
  }
  let normal = rotate(q, surface_normal);
  if (config == 8u) { tangent = rotate(q, tangent); }
  let norm_view = normalize(view);
  var diffuse_sum = vec4f(0.0, 0.0, 0.0, 1.0);
  var specular_sum = vec4f(0.0, 0.0, 0.0, 1.0);
  for (var slot = 0u; slot < count; slot++) {
    let flags = dr.general_flags[slot >> 2u][slot & 3u];
    let two_sided = (flags & 2u) != 0u;
    let number = u32(dr.lights[slot][8].x);
    var light_vector = dr.lights[slot][5].xyz;
    if ((flags & 1u) == 0u) { light_vector = normalize(dr.lights[slot][4].xyz + view); }
    let half_v = norm_view + light_vector;
    let half_unit = normalize(half_v);
    var attenuation = 1.0;
    if ((flags & 16u) != 0u) {
      let offset = -view - dr.lights[slot][4].xyz;
      let place = clamp(dr.lights[slot][7].y * length(offset) + dr.lights[slot][7].x, 0.0, 1.0);
      let dentry = clamp(floor(place * 256.0), 0.0, 255.0);
      attenuation = lut(16u + number, u32(dentry), place * 256.0 - dentry);
    }
    // what the tables are read by, for the inputs in use
    let inputs = vec4f(dot(normal, half_unit), dot(norm_view, half_unit), dot(normal, norm_view), dot(light_vector, normal));
    var others = vec2f(dot(light_vector, dr.lights[slot][6].xyz), 0.0);
    if (config == 8u) { others.y = dot(half_unit - normal * inputs.x, tangent); }
    // One reading for every table, not one for each: written out they fill a phone's registers, and what is kept in
    // memory instead was most of the stage's time. Red, green and blue reflection, fresnel, spot, distributions 1 and 0
    let last = slot == count - 1u && (tables & 4u) != 0u;
    var wanted = (tables & 3u) | ((flags & 32u) >> 3u) | select(0u, 8u, last) | ((tables & 32u) >> 1u) | ((tables & 16u) << 1u) | ((tables & 8u) << 3u);
    var refl = vec3f(1.0);
    var found = vec4f(1.0); // distributions 0 and 1, spot, fresnel
    while (wanted != 0u) { // (as many times as there are tables: a compiler writes a loop of a known number out)
      let f = firstLeadingBit(wanted);
      wanted = wanted ^ (1u << f);
      let v = table_value(inputs, others, f, select(f, 8u + number, f == 2u), two_sided);
      refl = select(refl, vec3f(v), vec3<bool>(f == 6u, f >= 5u, f == 6u || f == 4u));
      found = select(found, vec4f(v), vec4<bool>(f == 0u, f == 1u, f == 2u, f == 3u));
    }
    let spot = found.z;
    var specular0 = dr.lights[slot][0].xyz * found.x;
    var specular1 = found.y * refl * dr.lights[slot][1].xyz;
    if (last) {
      if (((config0 >> 2u) & 1u) != 0u) { diffuse_sum.w = found.w; }
      if (((config0 >> 3u) & 1u) != 0u) { specular_sum.w = found.w; }
    }
    let toward = dot(light_vector, normal);
    let facing = select(max(toward, 0.0), abs(toward), two_sided);
    let highlights = select(1.0, 0.0, facing == 0.0 && ((config0 >> 27u) & 1u) != 0u);
    if ((flags & 12u) != 0u) {
      let hl = dot(half_v, half_v);
      let gfactor = select(min(facing / hl, 1.0), 0.0, hl == 0.0);
      if ((flags & 4u) != 0u) { specular0 = specular0 * gfactor; }
      if ((flags & 8u) != 0u) { specular1 = specular1 * gfactor; }
    }
    var diffuse = (dr.lights[slot][2].xyz * facing + dr.lights[slot][3].xyz) * attenuation * spot;
    var specular = (specular0 + specular1) * highlights * attenuation * spot;
    if (shadow_on && (flags & 64u) != 0u) {
      if (((config0 >> 16u) & 1u) != 0u) { diffuse = diffuse * shadow.xyz; }
      if (((config0 >> 17u) & 1u) != 0u) { specular = specular * shadow.xyz; }
    }
    diffuse_sum = vec4f(diffuse_sum.xyz + diffuse, diffuse_sum.w);
    specular_sum = vec4f(specular_sum.xyz + specular, specular_sum.w);
  }
  if (shadow_on && ((config0 >> 19u) & 1u) != 0u) {
    if (((config0 >> 2u) & 1u) != 0u) { diffuse_sum.w = diffuse_sum.w * shadow.w; }
    if (((config0 >> 3u) & 1u) != 0u) { specular_sum.w = specular_sum.w * shadow.w; }
  }
  diffuse_sum = vec4f(diffuse_sum.xyz + dr.global_ambient.xyz, diffuse_sum.w);
  s_primary = floor(clamp(diffuse_sum, vec4f(0.0), vec4f(1.0)) * 255.0) / 255.0;
  s_secondary = floor(clamp(specular_sum, vec4f(0.0), vec4f(1.0)) * 255.0) / 255.0;
}
fn table_value(inputs: vec4f, others: vec2f, field: u32, table: u32, two_sided: bool) -> f32 {
  let from_ = (dr.general_lut.y >> (field * 4u)) & 7u;
  let pair = select(inputs.xy, inputs.zw, (from_ & 2u) != 0u);
  let other = select(others, vec2f(0.0), (from_ & 2u) != 0u);
  let two = select(pair, other, (from_ & 4u) != 0u);
  let x = select(two.x, two.y, (from_ & 1u) != 0u);
  // 1, 2, 4, 8, none, none, a quarter, a half
  let by = (dr.general_lut.z >> (field * 4u)) & 7u;
  let small = select(0.0, select(0.25, 0.5, (by & 1u) != 0u), (by & 2u) != 0u);
  let scale = select(f32(1u << by), small, by > 3u);
  if (((dr.general_lut.x >> (field * 4u + 1u)) & 1u) == 0u) {
    let r = select(max(x, 0.0), abs(x), two_sided);
    let e = clamp(floor(r * 256.0), 0.0, 255.0);
    return scale * lut(table, u32(e), r * 256.0 - e);
  }
  let e = clamp(floor(x * 128.0), -128.0, 127.0);
  return scale * lut(table, u32(i32(e) & 0xFF), x * 128.0 - e);
}
@fragment fn fs(inp: VOut) -> FOut {
  let units = dr.general.x;
  s_color = clamp(inp.color, vec4f(0.0), vec4f(1.0));
  s_primary = s_color;
  s_secondary = vec4f(0.0, 0.0, 0.0, 1.0);
  s_t0 = s_secondary;
  s_t1 = s_t0;
  s_t2 = s_t0;
  if ((units & 1u) != 0u) {
    var uv = inp.uv01.xy;
    if ((units & 16u) != 0u) { uv = uv / inp.uv0w; }
    s_t0 = sample0(uv, rate(uv, dr.texture_size[0]), vec2f(1.0, -1.0) * dpdx(uv), vec2f(1.0, -1.0) * dpdy(uv));
  }
  if ((units & 2u) != 0u) {
    let uv = inp.uv01.zw;
    s_t1 = sample1(uv, rate(uv, dr.texture_size[1]), vec2f(1.0, -1.0) * dpdx(uv), vec2f(1.0, -1.0) * dpdy(uv));
  }
  if ((units & 4u) != 0u) {
    var uv = inp.uv2;
    if ((units & 32u) != 0u) { uv = inp.uv01.zw; }
    s_t2 = sample2(uv, rate(uv, dr.texture_size[2]), vec2f(1.0, -1.0) * dpdx(uv), vec2f(1.0, -1.0) * dpdy(uv));
  }
  if ((units & 64u) != 0u) { shade(inp.quaternion, inp.view); }
  combiners(s_color);
  var px = floor(s_prev * 255.0);
  let alpha_test = dr.general.z;
  if (alpha_test != 0u) {
    if (!compare(alpha_test - 1u, px.a, f32(dr.alpha_reference.x))) { discard; }
  }
  var d = dr.depth.y - inp.position.z * dr.depth.x;
  if (dr.depth.z != 0.0) { d = d / inp.position.w; }
  d = clamp(d, 0.0, 1.0);
  if ((units & 128u) != 0u) {
    let fog_index = select(d, 1.0 - d, (units & 256u) != 0u) * 128.0;
    let fog_entry = clamp(floor(fog_index), 0.0, 127.0);
    let fog_e = lut_data[dr.lut.y + u32(fog_entry)];
    let fog = clamp(fog_e.x + fog_e.y * (fog_index - fog_entry), 0.0, 1.0);
    px = vec4f(floor(fog * px.rgb + (1.0 - fog) * dr.fog_color.rgb), px.a);
  }
  if (dr.general.w == 1u) { px = vec4f(0.0); }
  if (dr.general.w == 5u) { px = vec4f(255.0); }
  var fout: FOut;
  fout.color = px / 255.0;
)";

Config Config::as_worked() const {
  Config w = *this;
  w.program = 0, w.entry = w.output_mask = w.output_total = w.loader_count = w.aligned = 0;
  std::fill(std::begin(w.output_map), std::end(w.output_map), 0u);
  std::fill(std::begin(w.loader_fields), std::end(w.loader_fields), 0u);
  w.fields.clear();
  w.straight = w.leaner = false, w.booleans = 0, std::fill(std::begin(w.integers), std::end(w.integers), 0u);
  w.worked = true;
  return w;
}

namespace {

// One light, far away, with neither shadow, bump map, spot nor attenuation: how nearly every lit draw of a game is
bool simply_lit(const Config& c) {
  return c.lighting && c.light_count == 1 && (c.light_config0 & 1) == 0 && (c.light_config0 >> 28 & 3) == 0 && (c.light_config0 >> 4 & 15) != 8 &&
         (c.light_flags[0] & (1 | 16 | 32 | 64)) == 1;
}

} // namespace

Config Config::as_general() const {
  Config g;
  g.worked = true;
  g.plain_depth = plain_depth, g.upside_down = upside_down, g.anisotropy = anisotropy;
  // what the fixed functions make of it
  g.logic_mode = logic_mode == 0 || logic_mode == 7 || logic_mode == kInvertedCopy || logic_mode == kInvert ? logic_mode : 1;
  g.blend = blend, g.color_mask = color_mask, g.depth_test = depth_test, g.depth_write = depth_write;
  g.stencil = stencil, g.stencil_test = stencil_test, g.stencil_op = stencil_op, g.cull = cull;
  g.clip_plane = clip_plane, g.texture0_type = texture0_type, g.shadow_map = shadow_map;
  g.premultiplied = premultiplied, g.flat = flat;
  g.lighting = lighting, g.one_light = simply_lit(*this);
  g.general = true;
  return g;
}

std::vector<uint32_t> Config::general_key(const std::vector<uint32_t>& state) const {
  std::vector<uint32_t> k{static_cast<uint32_t>(program), static_cast<uint32_t>(program >> 32)};
  k.insert(k.end(), state.begin(), state.end());
  k.push_back((plain_depth ? 1u : 0u) | features() << 1 | (logic_mode == kInvertedCopy ? 1u << 8 : 0u) |
              (logic_mode == kInvert ? 1u << 9 : 0u) | (worked ? 1u << 11 : 0u) | (lighting ? 1u << 13 : 0u) | (one_light ? 1u << 14 : 0u) | anisotropy << 16 | kGeneralVersion << 24);
  k.insert(k.end(), {0u, 0u, 0u, 0u, 0u, 1u}); // ends as key()'s do
  return k;
}

namespace {

void take_features(Config& c, uint32_t more) {
  c.clip_plane = more & 1, c.texture0_type = more >> 1 & 7, c.shadow_map = more >> 4 & 1;
  c.premultiplied = more >> 5 & 1, c.flat = more >> 6 & 1;
}

} // namespace

std::optional<Config> Config::from_key(const std::vector<uint32_t>& k) {
  Config c;
  if (k.size() == 28 && k.back() == 1) { // general_key's
    const uint32_t flags = k[21];
    if (flags >> 24 != kGeneralVersion || !(flags >> 11 & 1)) return std::nullopt;
    c.general = c.worked = true;
    c.program = k[0] | uint64_t{k[1]} << 32;
    c.plain_depth = flags & 1, take_features(c, flags >> 1 & 127);
    c.logic_mode = flags >> 8 & 1 ? kInvertedCopy : flags >> 9 & 1 ? kInvert : 0;
    c.lighting = flags >> 13 & 1, c.one_light = flags >> 14 & 1, c.anisotropy = flags >> 16 & 255;
    return c;
  }
  size_t at = 0;
  const auto next = [&] { return at < k.size() ? k[at++] : 0u; };
  c.program = next(), c.program |= uint64_t{next()} << 32;
  c.entry = next(), c.output_mask = next(), c.output_total = next();
  for (uint32_t& map : c.output_map) map = next();
  c.loader_count = next();
  uint32_t fields = 0;
  for (uint32_t& n : c.loader_fields) fields += n = next();
  if (fields > k.size()) return std::nullopt;
  for (uint32_t i = 0; i < fields; ++i) {
    Field field{};
    field.offset = static_cast<decltype(field.offset)>(next()), field.type = static_cast<decltype(field.type)>(next());
    field.count = static_cast<decltype(field.count)>(next()), field.input = static_cast<decltype(field.input)>(next());
    c.fields.push_back(field);
  }
  c.aligned = next(), c.plain_depth = next(), c.upside_down = next(), c.textures = next();
  c.texture0_projected = next(), c.texture2_coord1 = next(), c.anisotropy = next();
  c.plain_textures = c.anisotropy >> 8, c.anisotropy &= 0xFF;
  for (int s = 0; s < 6; ++s) c.tev[s][0] = next(), c.tev[s][1] = next(), c.tev[s][2] = next(), c.tev_scale[s] = next();
  c.buffer_update = next(), c.alpha_test = next(), c.fog = next(), c.fog_flip = next(), c.lighting = next();
  c.light_variant = k[at - 1] >> 8 & 0xFF;
  c.light_count = next() & 0xFF, c.light_slots = c.light_tables = next(), c.light_config0 = next(), c.light_config1 = next();
  for (uint32_t& flags : c.light_flags) flags = next();
  c.lut_absolute = next(), c.lut_input = next(), c.lut_scale = next(), c.logic_mode = next(), c.blend = next(), c.color_mask = next();
  c.depth_test = next(), c.depth_write = next(), c.stencil = next(), c.stencil_test = next(), c.stencil_op = next(), c.cull = next();
  const uint32_t kind = k.empty() ? 0 : k.back();
  c.straight = kind >= 3, c.leaner = kind == 4, c.worked = kind == 2;
  if (k.size() == at + (c.straight ? 5 : 0) + 6 + 2 && k[at] == 0x4D4F5245u) next(), take_features(c, next());
  if (c.straight) {
    c.booleans = next();
    for (uint32_t& i : c.integers) i = next();
  }
  c.proctex = next(), c.proctex_coord = next(), c.proctex_mode = next(), c.proctex_lut = next(), c.proctex_offset = next();
  if (c.key() != k) return std::nullopt; // of another version's making
  return c;
}

// The green that comes out of the combiners, followed as zero or not known
bool Config::only_depth(const float (*constants)[4], bool dark) const {
  if (!shadow_map || logic_mode == kInvertedCopy || logic_mode == kInvert || logic_mode == 5 || fog) return false;
  if (logic_mode == 1) return true;
  struct Zero { bool of[4]; } before{};
  for (int s = 0; s < 6; ++s) {
    if (passthrough(*this, s)) continue;
    const auto zero = [&](int i) { // the operand's green
      const uint32_t source = tev[s][0] >> (i * 4) & 0xF, operand = tev[s][1] >> (i * 4) & 0xF;
      const int channel = operand == 0 ? 1 : operand == 2 ? 3 : operand == 4 ? 0 : operand == 8 ? 1 : operand == 12 ? 2 : -1;
      if (channel < 0) return false;
      return source == 14 ? constants[s][channel] == 0.0f : source == 15 ? before.of[channel] : source == 0 && channel == 1 && dark;
    };
    const bool a = zero(0), b = zero(1), c = zero(2);
    bool out = false;
    switch (tev[s][2] & 0xF) {
    case 0: out = a; break;
    case 1: out = a || b; break;
    case 2: out = a && b; break;
    case 5: out = a; break;
    case 8: out = (a || b) && c; break;
    case 9: out = (a && b) || c; break;
    default: break;
    }
    before = {{false, out, false, false}};
  }
  return before.of[1];
}

void fill_general(const Config& c, DrawUniforms& du) {
  // the arrays' fields and the outputs' places, for vertex_batch.cpp (nothing else reads the z and w of the loaders).
  // w of 0-11 then z of 0-3: an input each; z of 4-9: four outputs' places each; z of 10: the picture upside down
  for (int i = 0; i < 12; ++i) du.loaders[i][2] = du.loaders[i][3] = 0;
  size_t field = 0;
  for (uint32_t l = 0; l < c.loader_count; ++l)
    for (uint32_t i = 0; i < c.loader_fields[l]; ++i, ++field) {
      const Field& f = c.fields[field];
      (f.input < 12 ? du.loaders[f.input][3] : du.loaders[f.input - 12][2]) =
          1u << 31 | l << 20 | (f.count - 1) << 18 | std::min(f.type, 3u) << 16 | (f.offset & 0xFFFF);
    }
  const Semantics s = semantics(c);
  for (int i = 0; i < 24; ++i) {
    const uint32_t place = s.slots[i].reg < 0 ? 0xFFu : static_cast<uint32_t>(s.slots[i].reg * 4 + s.slots[i].component);
    du.loaders[4 + i / 4][2] |= place << (i % 4 * 8);
  }
  du.loaders[10][2] = c.upside_down ? 1 : 0;
  for (int s = 0; s < 6; ++s) {
    for (int k = 0; k < 3; ++k) du.general_tev[s][k] = c.tev[s][k];
    du.general_tev[s][3] = c.tev_scale[s] | (passthrough(c, s) ? 0x80000000u : 0u);
  }
  du.general[0] = c.textures | (c.texture0_projected ? 16u : 0u) | (c.texture2_coord1 ? 32u : 0u) |
                  (c.lighting ? 64u : 0u) | (c.fog ? 128u : 0u) | (c.fog_flip ? 256u : 0u);
  du.general[1] = c.buffer_update, du.general[2] = c.alpha_test, du.general[3] = c.logic_mode;
  if (!c.lighting) return;
  const uint32_t config = c.light_config0 >> 4 & 0xF;
  const auto on = [&](int table, int disabled) { return (c.light_config1 >> disabled & 1) == 0 && supported(config, table) ? 1u : 0u; };
  du.general_light[0] = c.light_config0, du.general_light[1] = c.light_config1, du.general_light[2] = c.light_count;
  du.general_light[3] = on(kDistribution0, 16) | on(kDistribution1, 17) << 1 | on(kFresnel, 19) << 2 |
                        on(kReflectRed, 20) << 3 | on(kReflectGreen, 21) << 4 | on(kReflectBlue, 22) << 5;
  du.general_lut[0] = c.lut_absolute, du.general_lut[1] = c.lut_input, du.general_lut[2] = c.lut_scale;
  for (int i = 0; i < 8; ++i) du.general_flags[i / 4][i % 4] = c.light_flags[i];
}

namespace {

// what is done to the color, px (0 to 255), on its way out
std::string last_steps(const Config& c) {
  std::string out;
  if (c.logic_mode == kInvertedCopy) out += "  px = 255.0 - px;\n";
  if (c.logic_mode == kInvert) out += "  px = vec4f(255.0);\n"; // times one minus the buffer's (Renderer::pipeline)
  if (c.premultiplied) out += "  px = vec4f(px.rgb * dr.blend_source.rgb, px.a);\n";
  if (c.shadow_map) out += "  cast_shadow(vec2u(inp.position.xy), u32(d * 16777215.0), u32(px.g));\n";
  return out;
}

// the general fragment stage of a draw with features(): the same text, with them in it
std::string general_wgsl(const Config& c) {
  std::string text = kGeneralWgsl;
  if (c.texture0_type) {
    const size_t from = text.find("  if ((units & 1u) != 0u) {"), to = text.find("  if ((units & 2u) != 0u) {");
    text.replace(from, to - from, "  if ((units & 1u) != 0u) { s_t0 = unit0(vec3f(inp.uv01.xy, inp.uv0w)); }\n");
  }
  text.insert(text.rfind("  var fout: FOut;"), last_steps(c));
  const std::string start = "@fragment fn fs(inp: VOut) -> FOut {\n";
  // (without it a phone's GPU keeps half as much for each pixel, and works on twice as many at once)
  const std::string lit = "  if ((units & 64u) != 0u) { shade(inp.quaternion, inp.view); }\n";
  if (!c.lighting) text.erase(text.find(lit), lit.size());
  if (c.one_light) {
    // before the textures are read, which it needs none of: a phone's GPU has no room to keep them meanwhile
    text.erase(text.find(lit), lit.size());
    text.insert(text.find("  if ((units & 1u) != 0u) {"), lit);
    for (const auto& [some, one] : std::initializer_list<std::pair<const char*, const char*>>{
             {"let count = dr.general_light.z;", "const count = 1u;"},
             {"for (var slot = 0u; slot < count; slot++) {", "{\n    const slot = 0u;"},
             {"let config = (config0 >> 4u) & 15u;", "const config = 0u;"},
             {"let shadow_on = (config0 & 1u) != 0u;", "const shadow_on = false;"},
             {"let bump = (config0 >> 28u) & 3u;", "const bump = 0u;"},
             {"if ((flags & 1u) == 0u)", "if (false)"},
             {"if ((flags & 16u) != 0u)", "if (false)"}})
      text.replace(text.find(some), std::strlen(some), one);
  }
  if (c.clip_plane) text.insert(text.find(start) + start.size(), "  if (inp.clip < 0.0) { discard; }\n");
  return text;
}

} // namespace

std::string fragment_wgsl(const Config& c) {
  std::ostringstream w;
  if (c.lighting && !c.general && lighting_f16 && (c.light_variant == 1 || c.light_variant == 5)) w << "enable f16;\n";
  w << draw_struct(c);
  w << "@group(0) @binding(3) var<storage, read> lut_data: array<vec2f>;\n"
    << (c.layered() ? "@group(1) @binding(0) var tex0: texture_2d_array<f32>;\n" : "@group(1) @binding(0) var tex0: texture_2d<f32>;\n") <<
       "@group(1) @binding(1) var tex1: texture_2d<f32>;\n"
       "@group(1) @binding(2) var tex2: texture_2d<f32>;\n"
       "@group(1) @binding(3) var smp0: sampler;\n"
       "@group(1) @binding(4) var smp1: sampler;\n"
       "@group(1) @binding(5) var smp2: sampler;\n";
  w << vout_struct(c);
  // fragment stage
  w << "fn border(mode: u32) -> bool { return mode == 1u || mode == 5u; }\n"
       "fn compare(function: u32, a: f32, b: f32) -> bool {\n"
       "  switch function {\n    case 0u: { return false; }\n    case 1u: { return true; }\n"
       "    case 2u: { return a == b; }\n    case 3u: { return a != b; }\n    case 4u: { return a < b; }\n"
       "    case 5u: { return a <= b; }\n    case 6u: { return a > b; }\n    default: { return a >= b; }\n  }\n}\n";
  for (int unit = 0; unit < 3; ++unit)
    if ((c.general || c.textures >> unit & 1) && !(c.plain_textures >> unit & 1) && !(unit == 0 && c.texture0_type))
      w << texture_functions(unit, c.anisotropy != 0, !(c.plain_textures & 8));
  if (c.texture0_type) w << unit0_functions(c.texture0_type);
  if (c.shadow_map) w << kShadowMap;
  if (c.general) {
    w << "struct FOut {\n  @location(0) color: vec4f,\n" << (c.plain_depth ? "" : "  @builtin(frag_depth) depth: f32,\n")
      << "}\n"
         "fn rate(uv: vec2f, size: vec4u) -> f32 {\n  if (size.z <= 1u) { return 0.0; }\n  let scaled = uv * vec2f(f32(size.x), f32(size.y));\n"
         "  let dx = dpdx(scaled);\n  let dy = dpdy(scaled);\n"
         "  return 0.5 * log2(max(dot(dx, dx), dot(dy, dy)));\n}\n"
      << general_wgsl(c) << (c.plain_depth ? "" : "  fout.depth = floor(d * 16777215.0) / 16777215.0;\n") << "  return fout;\n}\n";
    return w.str();
  }
  if (c.lighting) w << lighting_function(c);
  if (c.proctex) w << proctex_function(c);
  w << "struct FOut {\n  @location(0) color: vec4f,\n" << (c.plain_depth ? "" : "  @builtin(frag_depth) depth: f32,\n") << "}\n";
  w << "@fragment fn fs(inp: VOut) -> FOut {\n";
  if (c.clip_plane) w << "  if (inp.clip < 0.0) { discard; }\n";
  w << "  let color = clamp(inp.color, vec4f(0.0), vec4f(1.0));\n";
  w << "  var t0 = vec4f(0.0, 0.0, 0.0, 1.0);\n  var t1 = t0;\n  var t2 = t0;\n  let t3 = "
    << (c.proctex == 0 ? "t0" : c.proctex_coord == 0 ? "proctex(inp.uv01.xy)" : c.proctex_coord == 1 ? "proctex(inp.uv01.zw)" : "proctex(inp.uv2)") << ";\n";
  // the coordinates and their rates of change first, while control flow is uniform
  for (int unit = 0; unit < 3; ++unit) {
    if (!(c.textures >> unit & 1) || (unit == 0 && c.texture0_type)) continue;
    const std::string n = std::to_string(unit);
    std::string uv = unit == 0 ? "inp.uv01.xy" : unit == 1 ? "inp.uv01.zw" : (c.texture2_coord1 ? "inp.uv01.zw" : "inp.uv2");
    if (unit == 0 && c.texture0_projected) uv = "(inp.uv01.xy / inp.uv0w)";
    w << "  let uv" << n << " = " << uv << ";\n";
    if (c.plain_textures >> unit & 1) continue;
    w << "  var rate" << n << " = 0.0;\n  if (dr.texture_size[" << n << "].z > 1u) {\n"; // most have one level
    w << "    let scaled = uv" << n << " * vec2f(f32(dr.texture_size[" << n << "].x), f32(dr.texture_size[" << n << "].y));\n";
    w << "    let dx = dpdx(scaled);\n    let dy = dpdy(scaled);\n    rate" << n << " = 0.5 * log2(max(dot(dx, dx), dot(dy, dy)));\n  }\n";
  }
  if (c.texture0_type) w << "  t0 = unit0(vec3f(inp.uv01.xy, inp.uv0w));\n";
  for (int unit = 0; unit < 3; ++unit)
    if ((c.textures >> unit & 1) && !(unit == 0 && c.texture0_type) && (c.plain_textures >> unit & 1))
      w << "  t" << unit << " = textureSampleLevel(tex" << unit << ", smp" << unit << ", vec2f(uv" << unit << ".x, 1.0 - uv" << unit << ".y), 0.0);\n";
    else if ((c.textures >> unit & 1) && !(unit == 0 && c.texture0_type))
      // the slope in the texture's [0, 1] (t runs down: its sign flips)
      w << "  t" << unit << " = sample" << unit << "(uv" << unit << ", rate" << unit << ", vec2f(1.0, -1.0) * dpdx(uv"
        << unit << "), vec2f(1.0, -1.0) * dpdy(uv" << unit << "));\n";
  if (c.lighting) {
    w << "  let lit = shade(inp.quaternion, inp.view, t0, t1, t2, t3);\n";
    w << "  let lit_primary = lit[0];\n  let lit_secondary = lit[1];\n";
  }
  // the texture environment: the buffer lags a stage behind, the first
  // stage reads zero, the second the configured buffer color
  w << "  var prev = color;\n  var tev_buffer = vec4f(0.0);\n  var next_buffer = dr.buffer_color;\n";
  for (int stage = 0; stage < 6; ++stage) {
    if (!passthrough(c, stage)) {
      const uint32_t source = c.tev[stage][0], operand = c.tev[stage][1], combiner = c.tev[stage][2];
      const uint32_t color_op = combiner & 0xF, alpha_op = combiner >> 16 & 0xF;
      std::string rgb[3], alpha[3];
      for (int i = 0; i < 3; ++i) {
        rgb[i] = color_operand(tev_source(source >> (i * 4), stage, c.lighting), operand >> (i * 4) & 0xF);
        alpha[i] = alpha_operand(tev_source(source >> (16 + i * 4), stage, c.lighting), operand >> (12 + i * 4) & 7);
      }
      w << "  {\n    let r0 = " << rgb[0] << ";\n    let r1 = " << rgb[1] << ";\n    let r2 = " << rgb[2] << ";\n";
      w << "    let a0 = " << alpha[0] << ";\n    let a1 = " << alpha[1] << ";\n    let a2 = " << alpha[2] << ";\n";
      if (color_op == 6 || color_op == 7)
        w << "    let rgb = vec3f(clamp(dot(r0 * 2.0 - 1.0, r1 * 2.0 - 1.0), 0.0, 1.0));\n";
      else
        w << "    let rgb = " << combine(color_op, "r0", "r1", "r2", std::string("vec3f(1.0)"), "vec3f(0.0)") << ";\n";
      if (color_op == 7) w << "    let alpha = rgb.r;\n";
      else if (alpha_op == 6 || alpha_op == 7) w << "    let alpha = a0;\n";
      else w << "    let alpha = " << combine(alpha_op, "a0", "a1", "a2", std::string("1.0"), "0.0") << ";\n";
      w << "    prev = clamp(vec4f(rgb * " << f(scale_factor(c.tev_scale[stage])) << ", alpha * "
        << f(scale_factor(c.tev_scale[stage] >> 16)) << "), vec4f(0.0), vec4f(1.0));\n  }\n";
    }
    w << "  tev_buffer = next_buffer;\n";
    if (stage < 4) {
      if (c.buffer_update >> (8 + stage) & 1) w << "  next_buffer = vec4f(prev.rgb, next_buffer.a);\n";
      if (c.buffer_update >> (12 + stage) & 1) w << "  next_buffer.a = prev.a;\n";
    }
  }
  // what the combiners hand on is 8-bit
  w << "  var px = floor(prev * 255.0);\n";
  if (c.alpha_test) w << "  if (!compare(" << u(c.alpha_test - 1) << ", px.a, f32(dr.alpha_reference.x))) { discard; }\n";
  if (!c.plain_depth || c.fog || c.shadow_map) {
    w << "  var d = dr.depth.y - inp.position.z * dr.depth.x;\n  if (dr.depth.z != 0.0) { d = d / inp.position.w; }\n";
    w << "  d = clamp(d, 0.0, 1.0);\n";
  }
  if (c.fog) {
    w << "  let fog_index = " << (c.fog_flip ? "(1.0 - d)" : "d") << " * 128.0;\n";
    w << "  let fog_entry = clamp(floor(fog_index), 0.0, 127.0);\n";
    w << "  let fog_e = lut_data[dr.lut.y + u32(fog_entry)];\n";
    w << "  let fog = clamp(fog_e.x + fog_e.y * (fog_index - fog_entry), 0.0, 1.0);\n";
    w << "  px = vec4f(floor(fog * px.rgb + (1.0 - fog) * dr.fog_color.rgb), px.a);\n";
  }
  switch (c.logic_mode) {
  case 1: w << "  px = vec4f(0.0);\n"; break;   // clear
  case 5: w << "  px = vec4f(255.0);\n"; break; // set
  default: break;
  }
  w << last_steps(c);
  w << "  var fout: FOut;\n  fout.color = px / 255.0;\n";
  if (!c.plain_depth) w << "  fout.depth = floor(d * 16777215.0) / 16777215.0;\n";
  w << "  return fout;\n}\n";
  return w.str();
}

} // namespace picanative::draw
