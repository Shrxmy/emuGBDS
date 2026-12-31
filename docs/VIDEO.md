# Video backends and filters

Settings > Video selects OpenGL or Vulkan for the next restart. Vulkan falls back to OpenGL if its loader, device, swapchain, pipeline, or ImGui initialization fails. Builds without Vulkan headers disable backend selection. The Vulkan backend uses the installed graphics driver's Vulkan loader through SDL3; it adds no packaged DLLs. Its shaders are embedded in the executable.

Nearest, Bilinear, Sharp Bilinear, LCD Grid, Subpixel LCD, CRT Scanlines, and Edge Smooth (an original edge-aware approximation) apply to the game screens. The menu and save thumbnails remain clear. Filter intensity controls the three LCD/CRT masks; handheld color correction and LCD frame blending work with every filter. Each DS screen clamps its own texture region so neighboring screen pixels cannot bleed through interpolation.

VSync applies immediately. OpenGL adaptive VSync falls back to On when unsupported. Vulkan chooses FIFO for On, relaxed FIFO with FIFO fallback for Adaptive, and mailbox or immediate with FIFO fallback for Off. Vulkan currently uses one window and waits for queue completion to keep texture and descriptor lifetimes simple; OpenGL supports ImGui platform windows.

The Vulkan pipeline uses the same original fragment shader logic as OpenGL. Regenerate its embedded SPIR-V after shader edits:

```powershell
python tools/compile-video-shaders.py "$env:VULKAN_SDK/Bin/glslc.exe"
```

Ordinary builds and released executables do not need the shader compiler or external shader files. CMake only uses Vulkan SDK headers, with no Vulkan import-library dependency.

The `unit_frontend` suite covers every filter, backend, VSync mode, intensity limits, and malformed settings. `ui_workflows` checks OpenGL pixels, color correction, frame blending and redraw invalidation. With Vulkan available, it also presents every filter in a real window while resizing and changing VSync, uploads save thumbnails, and checks backend diagnostics; machines without Vulkan exercise fallback.

Provenance: sources consulted were the public SDL3, Vulkan and Dear ImGui API declarations and the project's supplied OpenGL filter, together with local build/test behavior. New host renderer, shader conversion, and integration code are original. Copied upstream implementation code: none. Existing vendored Dear ImGui backends retain their MIT license; SDL3 retains its zlib license. No additional runtime library or license obligation was introduced.
