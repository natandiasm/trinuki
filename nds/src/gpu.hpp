// The 3D part drawn by the graphics chip: what the engine hands over for each picture, and who draws it
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace ds {

// A texture as it was when a picture used it. Never changed: other bytes make another one
struct Pixels {
  int wide = 0, tall = 0;
  uint64_t number = 0;           // of its own
  bool whole = true;             // nothing see-through in it
  std::vector<uint32_t> texels;  // 6 bits a color, the opacity (0 to 31) from bit 24
};

struct GpuPoint {
  float x, y, z, w;        // in clip space, the first line at -1
  float s, t;              // 1: the texture's whole width
  float least_s, least_t, most_s, most_t;  // what of the texture it may take
  uint8_t color[4];        // and its opacity, of 255
  uint8_t kind, id, fog, bits;  // bits: 1 a texture, 2 its see-through points are half so, not holes
};

enum class Way : uint8_t { Whole, Holes, Lines, Through, Again, Mask, Shadow };  // in this order; Again: what is not see-through of a polygon that is, over those before it

struct Batch {
  uint32_t first, count;  // of `order`
  int texture;            // of `textures`; -1: none
  uint8_t wrap, id;       // the bits 16 to 19 of the texture's register
  Way way;
  bool same_depth, keeps_depth;
};

// The 2D part around the 3D: what each point of the screen is, given the 3D's there
inline uint64_t new_number() {
  static std::atomic<uint64_t> last;
  return ++last;
}
struct Layers {
  uint64_t number = new_number();
  bool alone = false;                // only the 3D: what is behind it is not known here
  int repeated = 0;                  // the screen with a copy of an earlier 3D picture, as `screen`; where, `both` has no opacity
  static constexpr int kWide = 258;  // one more on each side, for a wider view
  int screen = 0;                    // the one with the 3D: 0 none, 1 upper, 2 lower
  bool sides = false;                // a wider view is shown
  std::array<uint32_t, 256 * 384> both;  // the two screens without the finer 3D
  // the color without 3D, and in bits 24 to 31 what to do with one: 0 nothing, 1 it is under the uppermost layer, 2 over
  // all, 3 the same and mixed by its opacity; what is added to it, and how many 16ths of it stay; the color under it
  std::array<uint32_t, kWide * 192> plain, more, under;
  std::array<std::array<float, 4>, 192> lines;  // the brightness (times, plus), and how far the 3D is moved to the left
};

// A picture behind the 3D, with how far each of its points is
struct Behind {
  std::array<uint32_t, 256 * 192> colors;  // as a texel; bit 31: the fog covers it
  std::array<float, 256 * 192> depths;     // of 24 bits
};

struct GpuPicture {
  uint64_t number = new_number();
  std::shared_ptr<const Behind> behind;  // often none
  std::vector<GpuPoint> points;
  std::vector<uint32_t> order;
  std::vector<Batch> batches;
  std::vector<std::shared_ptr<const Pixels>> textures;
  std::shared_ptr<const Layers> layers;
  int scale = 1, side = 0;       // how many times the console's points, and a wider view's more
  bool smooth = false, calm = false, edges = false;
  uint32_t control = 0, clear = 0, far = 0, least = 0, fog_color = 0;  // colors with 6 bits, as a texel's
  bool by_w = false;
  int fog_from = 0;
  std::array<uint32_t, 32> toon;
  std::array<uint32_t, 8> outline;
  std::array<uint8_t, 32> fog;
};

// What a game kept of its 3D, to show it on the other screen while it draws the next one: as it was drawn
struct Repeated {
  std::shared_ptr<const GpuPicture> picture;
  std::shared_ptr<const Layers> layers;
};
extern std::array<Repeated, 4> gpu_repeated;  // for each of `gpu_pictures`; often none

// Of a scene that is shown first by itself, then as a copy: how it is reached from the one before, picture by picture
struct Planned {
  std::vector<std::shared_ptr<GpuPicture>> pictures;  // the last is the scene as the game made it
  int64_t from = 0;                                   // when the first is shown, as `solid_drawn`
  int each = 1;                                       // how many for one of the console's
  const std::shared_ptr<GpuPicture>& at(int64_t now, int which) const {
    return pictures[size_t(std::min<int64_t>((now - from) * each + which, int64_t(pictures.size()) - 1))];
  }
};
extern std::shared_ptr<const Planned> gpu_planned;    // the scene's now; often none
extern std::array<int64_t, 2> copied_at;              // when each screen (1: the upper) last had a copy that can move
extern int64_t solid_drawn;                           // the console's pictures so far

extern bool to_gpu;     // the 3D is not drawn but handed over; what a game reads back is still drawn, at the console's size
extern int gpu_scale;
extern float gpu_beyond;  // how much of a wider view's sides has something in it
extern std::array<std::shared_ptr<GpuPicture>, 4> gpu_pictures;  // `solid_views` of them, once a picture is done

// All of it from one thread
class Gpu {
 public:
  // how a picture is enlarged to its place: blended; its pixels as they are; or those, with only their borders blended,
  // so that all look of the same size at any size of the place
  enum Filter { Smooth, Raw, Even };
  ~Gpu() { close(); }
  bool open(void* window);  // an ANativeWindow; null: no window, for a test
  void close();
  // where the two screens go: left, top, right, bottom of the upper, then of the lower; nothing: 0, 0, 0, 0
  // how long, in ms: the last picture's drawing, its wait for the window, and the newest the chip told of its own (0: it does not tell)
  double drawing = 0, waiting = 0, chip = 0;
  bool draw(const GpuPicture& p, const float* places, int filter, int wide, int tall, bool show = true, const Repeated* repeated = nullptr);

 private:
  struct Target { unsigned frame = 0, bare = 0, color = 0, marks = 0, depth = 0, out_frame = 0, out = 0; int wide = 0, tall = 0, out_wide = 0, out_tall = 0; };
  struct Out { unsigned frame = 0, out = 0; uint64_t picture = 0, layers = 0, used = 0; };  // a picture done, and which
  struct Kept { unsigned name; uint64_t used; bool far; };
  struct Program { unsigned name = 0; std::unordered_map<const char*, int> places; };
  bool prepare();
  unsigned texture(const Pixels& p, bool far);
  Program& program(int way, bool by_w);
  int place(Program& p, const char* name);
  bool resize(int wide, int tall, int out_wide, int out_tall);
  void solid(const GpuPicture& p);
  void behind(const Behind& b, const GpuPicture& p);
  void compose(const GpuPicture& p, const Layers& l);
  void upload(const std::shared_ptr<const Layers>& l);
  unsigned done(const GpuPicture& p, const std::shared_ptr<const Layers>& l);  // the texture with it

  void *display_ = nullptr, *surface_ = nullptr, *context_ = nullptr;
  Program programs_[4][2], composes_[2][2], copy_, behind_, join_;
  int set_ = 0;                      // of the layers: the chip may still be reading those of the picture before
  bool tells_ = false;               // the chip measures its time
  unsigned clocks_[4] = {};
  unsigned asked_ = 0, answered_ = 0;
  unsigned vertices_ = 0, points_ = 0, order_ = 0, empty_ = 0, behinds_[2] = {}, samplers_[4][9] = {}, layers_[3][5] = {};
  Target target_;
  Out outs_[3], joined_;             // the last ones: what a game repeats is among them. And one put together with the 2D around it
  uint64_t solid_of_ = 0;            // whose 3D part is in `target_`
  std::unordered_map<uint64_t, Kept> textures_;
  std::shared_ptr<const Layers> uploaded_;
  uint64_t turn_ = 0;
};

}  // namespace ds
