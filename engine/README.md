# Ponpoko

Trinuki's graphics engine, named after the sound of a tanuki drumming on its belly. It is based on
[picanative](https://github.com/zeranemesis/picanative), by zeranemesis (MIT, `LICENSE`), as published at
`c6b31963f88fdfebd15327ce8db1508b70850202`, without its tools and documents, changed here since. It draws what the
3DS's GPU is asked to with WebGPU, through [Dawn](https://github.com/encounter/dawn-build) (Vulkan on Android; `LICENSE-dawn`), and
has the window, the inputs and the sound, with SDL3.

- `include/picanative/api.h`: the C interface the host uses
- `src/pica.cpp`: the GPU's command lists and registers; `src/vertex.cpp`, `src/texture.cpp`, `src/transfer.cpp`: its data
- `src/shadergen_vertex.cpp`, `src/draw.cpp`: its shaders and fixed functions as WGSL
- `src/renderer.cpp`, `src/gpu.cpp`: the drawing, the surfaces, the caches
- `src/between.cpp`: pictures between the game's, for a display faster than it (when a frame rate is chosen)
- `src/window.cpp`, `src/pads.cpp`, `src/display.cpp`: the window, the gamepad and motion sensors, the display's refreshes

The library, the namespace and the interface keep picanative's name, which ctrnative looks for. `../build.sh` builds it
into the APK.
