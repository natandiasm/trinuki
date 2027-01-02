#pragma once

#include "picanative/pica.hpp"
#include "picanative/vertex.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// A draw as the GPU pipeline sees it: the part of the PICA state that
// changes the generated shaders or the fixed-function state (the pipeline
// key), and the WGSL of the pipeline. Everything else (uniforms, colors,
// tables, strides, addresses) is per-draw data.
namespace picanative::draw {

struct Field {
  uint32_t offset, type, count, input;
};

// in the key of a general one: another number whenever what it reads changes
constexpr uint32_t kGeneralVersion = 4;

struct Config {
  // vertex stage
  uint64_t program = 0; // shadergen::program_key
  uint32_t entry = 0;
  uint32_t output_mask = 0;
  uint32_t output_total = 0;
  uint32_t output_map[7] = {};
  uint32_t loader_count = 0;
  uint32_t loader_fields[12] = {};         // fields per loader
  std::vector<Field> fields;               // all loaders' fields, in order
  uint32_t aligned = 0;                    // a bit per loader: its fields' words start on 4 bytes
  uint32_t topology = 0;                   // 0 list, 1 strip, 2 fan, 3 geometry (list); not in the key: the renderer
                                           // names the vertices of each triangle
  bool plain_depth = false;                // the depth is -z/w: the GPU's own, not written by the fragment stage
  bool upside_down = false;
  // fragment stage
  uint32_t textures = 0;                   // bits 0-2: units on
  uint32_t anisotropy = 0;                 // PN_ANISOTROPY (an improvement, off: 0): textures read along their slope
  uint32_t plain_textures = 0;             // bits 0-2: the unit's has one level and no border, bit 3: none has a border. The
                                           // text for those is left out then: of one drawing's textures (Renderer::record)
  bool texture0_projected = false;
  bool texture2_coord1 = false;
  uint32_t tev[6][3] = {};                 // per stage: sources, operands, combiner (+ scale in tev_scale)
  uint32_t tev_scale[6] = {};
  uint32_t buffer_update = 0;              // 0x0E0 bits 8-15
  uint32_t alpha_test = 0;                 // 0: off, else function + 1
  bool fog = false, fog_flip = false;
  // the procedural texture (unit 3): on, its coordinates (0-2), then registers 0A8, 0AC, 0AD
  uint32_t proctex = 0, proctex_coord = 0, proctex_mode = 0, proctex_lut = 0, proctex_offset = 0;
  bool lighting = false;
  uint32_t light_variant = 0; // test builds: how its lighting is written (lighting_variant)
  bool one_light = false;    // of a general one: the lighting for simply_lit() draws alone
  uint32_t light_count = 0, light_slots = 0, light_config0 = 0, light_config1 = 0;
  uint32_t light_tables = 0;               // light_slots, of the lights whose number the shader uses
  uint32_t light_flags[8] = {};            // directional, two-sided, geometric 0/1 per light slot
  uint32_t lut_absolute = 0, lut_input = 0, lut_scale = 0;
  uint32_t logic_mode = 0;                 // 0: blend, else 1 + logic op
  // fixed function
  uint32_t blend = 0;                      // 0x101, when blending
  uint32_t color_mask = 0;                 // bits 0-3: r, g, b, a
  uint32_t depth_test = 0;                 // 0: off, else function + 1
  bool depth_write = false;
  bool stencil = false;
  uint32_t stencil_test = 0, stencil_op = 0; // function and masks (reference is per draw), ops
  uint32_t cull = 0;
  // what few draws use, told apart by features(): the key and the shaders of the others have no trace of it
  bool clip_plane = false;                 // 0x047: the game's own clipping plane
  uint32_t texture0_type = 0;              // 0: 2D or projected; 1 cube, 2 shadow, 4 shadow cube
  bool shadow_map = false;                 // 0x100: the color buffer is a shadow map (depth and strength)
  bool premultiplied = false;              // the source's blend factor is a constant other than the destination's
  bool flat = false;                       // 0x058: a triangle has its last vertex's color
  // the vertices' layout and the fragment stage read from the draw's uniforms (DrawUniforms::general) rather than written
  // out for it: one shader for all a program's draws, slower to run, there while the draw's own compiles or where a driver cannot compile that one
  bool general = false;
  // The vertex program takes a phone's compiler ten times as long as the rest, for every pipeline it is in. So that a
  // new draw is there soon, the processor can run it before the pass (vertex_batch.hpp), and the pipeline then reads
  // what it made: the same picture
  bool worked = false;
  // the vertex program written out for the booleans and integers its draws have (vertex_batch::straight), a tenth of what
  // the whole of it is to compile and to run
  bool straight = false, leaner = false;
  uint32_t booleans = 0, integers[4] = {};

  void position(int (&outputs)[4]) const; // where the vertex program puts it: register times 4 and part, or -1
  uint32_t features() const {
    return (clip_plane ? 1u : 0u) | texture0_type << 1 | (shadow_map ? 16u : 0u) | (premultiplied ? 32u : 0u) | (flat ? 64u : 0u);
  }
  bool layered() const { return texture0_type == 1 || texture0_type == 4; } // unit 0's texture has the cube's six faces
  bool reads_shadows() const { return texture0_type == 2 || texture0_type == 4; }
  bool can_be_general() const { return proctex == 0; }
  // Drawn twice where it is heavy: its depth alone first, then as it is, where only the nearest of its fragments is left
  // to pass (Renderer::encode_draws). Of many lights, opaque, with no stencil nor alpha test, and a depth test that keeps
  // the equal ones: the same picture, with the lighting of each pixel worked out once
  bool depth_first() const;
  // a shadow map's draw that can only put its depth there, whatever its textures hold: the constants of its stages say so,
  // or they and (dark) vertices without green
  bool only_depth(const float (*constants)[4], bool dark) const;
  uint64_t outputs() const; // the parts of the program's 16 outputs that the draw takes, a bit each
  Config as_worked() const;  // its own fragment stage, whatever the program and the vertices' layout
  Config as_general() const; // the draws the same general pipeline can do have the same one
  std::vector<uint32_t> key() const;
  // of either kind of key, what fragment_wgsl() writes the same text for; none of one this version does not make
  static std::optional<Config> from_key(const std::vector<uint32_t>& key);
  std::vector<uint32_t> general_key(const std::vector<uint32_t>& state) const; // of a general one: its fixed functions' words
  void forget_inputs(uint32_t read); // the arrays of the inputs the program does not read (a bit for each it does)
};

// Reads the configuration of a draw from the state. `layout` is the vertex
// layout vertex::decode gave for it.
Config configure(const pica::State& state, const vertex::Layout& layout);

// The WGSL modules of a pipeline, entry points `vs` and `fs`, with the
// bindings documented in draw.cpp. Separate, so that a vertex shader shared by
// many pipelines compiles once.
// program: shadergen::vertex_function of the draw's unit, with the uniforms named "vsu"; or vertex_batch::straight's text
// with the inputs it reads
std::string vertex_wgsl(const Config& config, const std::string& program, uint32_t inputs = 0xFFFF);
std::string fragment_wgsl(const Config& config);
// what the processor makes of each of a draw's vertices for the pipelines with `worked`, in vectors (vertex_batch.hpp)
constexpr uint32_t kWorkedVectors = 6;

// Uniform block of a draw, as the WGSL `Draw` struct lays it out: everything
// per draw that is not in the key. Built by the renderer.
struct alignas(16) DrawUniforms {
  uint32_t loaders[12][4];     // x: byte address of the draw's first vertex in the arena, y: stride; z, w: for the general vertex stage
  float defaults[16][4];       // what each input holds before the arrays
  float clip[4];               // x: x scale, y: x offset, z: y scale, w: y offset (clip-space viewport)
  float depth[4];              // x: scale, y: offset, z: w-buffer (0/1)
  float tev_constant[6][4];
  float buffer_color[4];
  float fog_color[4];
  uint32_t alpha_reference[4];
  uint32_t texture_size[3][4]; // x: width, y: height, z: levels, w: config (filter and wrap bits)
  float texture_border[3][4];
  float texture_lod[3][4];     // x: bias, y: min, z: max, w: mip config (bit 0 linear, bit 1 between)
  uint32_t lut[4];             // x: lighting tables at (in vec2 units) in the LUT buffer, y: fog table
  float global_ambient[4];
  // for the general fragment stage: what the others have in their text
  uint32_t general_tev[6][4];  // sources, operands, combiner, scales (bit 31: the stage changes nothing)
  uint32_t general[4];         // units on (bit 4: unit 0 projected, bit 5: unit 2 has unit 1's coordinates, bit 6:
                               // lit, bit 7: fog, bit 8: its index flipped), buffer updates, alpha test, logic mode
  uint32_t general_light[4];   // configurations 0 and 1, lights, tables in use (bits 0-5: d0, d1, fresnel, r, g, b)
  uint32_t general_lut[4];     // absolute, input, scale
  uint32_t general_flags[2][4];
  float lights[8][9][4];       // specular0, specular1, diffuse, ambient, position, direction, spot, distance(bias, scale), number
  // declared only in the shaders of the draws with features() (kDrawExtra)
  float clip_plane[4];
  uint32_t shadow[4];          // read: the bias, whether the coordinates are divided by w (0); drawn: words in a row
  float shadow_fade[4];        // drawn: the penumbra's constant and slope
  float blend_source[4];       // premultiplied: the source's factor
};

// the texture improvements (off by default), from PN_ANISOTROPY and PN_MIPMAPS; Renderer::set_texture_options
// changes them during a game
void fill_general(const Config& config, DrawUniforms& uniforms);

// test builds: how the lighting is written (PN_LIGHT_CYCLE), and whether 16-bit floats can be
extern int lighting_variant;
extern bool lighting_f16;
extern int texture_anisotropy;
extern bool texture_mipmaps;

} // namespace picanative::draw
