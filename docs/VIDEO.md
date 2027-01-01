# Video backends and filters

Settings > Video selects OpenGL, Vulkan, or Software for the next restart. Vulkan falls back to OpenGL if hardware initialization fails, and OpenGL falls back to Software. Software uses SDL3's CPU renderer and works without an OpenGL context or Vulkan loader. Every backend is included in the standalone executable; no adjacent graphics DLL is needed. Vulkan uses the installed graphics driver's loader through SDL3 and embeds its shaders in the executable.

Graphics device (GPU) lists detected Vulkan devices with their type (Discrete, Integrated, Virtual, CPU, or Other). Auto prefers a dedicated GPU, then integrated, virtual, and CPU devices that can present to the window. A selected device name is saved as `gpu_device=` and applies to Vulkan on the next restart; if it disappears, Auto is used. The page also shows the currently active renderer. Windows hybrid graphics drivers receive NVIDIA Optimus and AMD PowerXpress high-performance hints at process startup; OpenGL device choice remains controlled by the driver and Windows graphics preferences.

Nearest, Bilinear, Sharp Bilinear, LCD Grid, Subpixel LCD, CRT Scanlines, and Edge Smooth (an original edge-aware approximation) apply to the game screens. The menu and save thumbnails remain clear. Filter intensity controls the three LCD/CRT masks; handheld color correction and LCD frame blending work with every filter. Each DS screen clamps its own texture region so neighboring screen pixels cannot bleed through interpolation.

F12 saves the game screens at the configured window scale as a BMP, including their active layout, gap, swap, rotation, widescreen aspect, and video filter.

VSync applies immediately. OpenGL adaptive VSync falls back to On when unsupported. Vulkan chooses FIFO for On, relaxed FIFO with FIFO fallback for Adaptive, and mailbox or immediate with FIFO fallback for Off. Software requests SDL presentation synchronization for On and Adaptive (Adaptive falls back to On; availability depends on SDL's display driver). Software performs all seven filters, intensity masks, color correction and frame blending on the CPU into streaming SDL textures. Its menus, logo and save thumbnails use Dear ImGui's SDLRenderer3 backend. Vulkan and Software use one window; OpenGL supports ImGui platform windows.

The Vulkan pipeline uses the same original fragment shader logic as OpenGL. Regenerate its embedded SPIR-V after shader edits:

```powershell
python tools/compile-video-shaders.py "$env:VULKAN_SDK/Bin/glslc.exe"
```

Ordinary builds and released executables do not need the shader compiler or external shader files. CMake only uses Vulkan SDK headers, with no Vulkan import-library dependency.

The `unit_frontend` suite covers every filter, backend, GPU name, VSync mode, intensity limits, and malformed settings. `ui_workflows` checks OpenGL pixels, color correction, frame blending and redraw invalidation. Vulkan and Software present every filter in a real window while resizing and changing VSync, upload save thumbnails, and check backend diagnostics. Software framebuffer readback verifies packed colors, gamut correction and ghosting. Tests exercise missing-driver fallback and explicit selection of detected Vulkan GPUs.

Provenance: sources consulted were public SDL3, Vulkan and Dear ImGui APIs, the project's original OpenGL filter, and local build/test behavior. Host-owned rendering and integration code is original; copied emulator code: none. Dear ImGui's `imgui_impl_sdlrenderer3.h/.cpp` were vendored verbatim from v1.91.9b-docking under `host/third_party/imgui/backends/`, preserving their MIT headers and existing license notice. SDL3 retains its zlib license. No additional runtime library is required.
