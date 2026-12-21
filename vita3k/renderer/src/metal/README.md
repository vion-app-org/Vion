# Native Metal renderer (macOS, iOS, iPadOS)

Built on Apple platforms when the CMake option `VITA3K_RENDERER_METAL` is ON (the default there), and then the
default backend: new configs get `backend-renderer: Metal`, and `Vulkan` still selects Vulkan through MoltenVK.
Configure with `-DVITA3K_RENDERER_METAL=OFF` to leave it out. The option does nothing on other platforms.
`Backend::Metal` is dispatched by the shared renderer code like the other backends.

## Hosting

The renderer only needs the view it draws in:

```cpp
renderer::metal::set_view((__bridge void *)mtkView);   // before the renderer is created
```

A `MTKView` is the intended input. A `CAMetalLayer`, or a UIView/NSView backed by one, is accepted too.
Otherwise the renderer asks the frame host: `FrameHost::metal_view()` returns the view of `handle()` by default,
which covers the Qt window (a `QSurface::MetalSurface`) and the iOS bridge (its `CAMetalLayer`).
The SDL frontend makes a Metal window and passes `SDL_Metal_CreateView` through `FrameHost::metal_view()`.
The renderer sets the view to manual drawing (`paused = YES`) and presents the frames itself.

## Layout

- `state.mm`     device, present pass, `render_frame`, `dump_frame`
- `scene.mm`     surfaces, render passes, pipelines, vertex layouts, `draw`
- `shader.mm`    SPIR-V (from the shared Vulkan-target recompiler) -> MSL with SPIRV-Cross, library cache
- `texture.mm`   texture and sampler cache on top of the shared `TextureCache`
- `translate.mm` GXM/Vulkan format -> Metal tables
- `stub.cpp`     built instead when the Metal renderer is off, so shared code needs no `#ifdef`

## Not implemented yet

visibility/occlusion queries, memory mapping and surface readback to guest memory, the mask bit (mask-update draws are skipped),
sampling depth buffers, screen filters other than nearest/bilinear, overlay drawing, and GPU `sceGxmTransfer` paths.
Programmable blending (framebuffer fetch) needs an Apple GPU.
