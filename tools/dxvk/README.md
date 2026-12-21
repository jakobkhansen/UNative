# tools/dxvk -- Direct3D 9 for recompiled Windows games

A recompiled Windows game draws with Direct3D 9, which Android does not
have. [DXVK](https://github.com/doitsujin/dxvk) implements it on Vulkan, and
its "native" build runs outside Wine; this builds its Direct3D 9 for Android
as `libdxvk_d3d9.so`. The runtime loads it (`core/x86-recomp/windows/
win_d3d9.cpp`) and hands the game's Direct3D objects to it, converting what
crosses from the 32-bit game to the host.

```sh
make dxvk        # tools/dxvk/build.sh: $DXVK_ROOT/libdxvk_d3d9.so (~/.cache/unative/dxvk)
```

It fetches the pinned release, applies `android.patch` and cross-compiles
with the NDK. Needs git, meson, ninja, glslang (DXVK compiles its own
shaders to SPIR-V while it builds) and the Android NDK.

| | |
| --- | --- |
| version | v2.6.2: the last that needs only Vulkan 1.3 (2.7 needs `VK_KHR_maintenance5`, 3.x Vulkan 1.4), which is what Adreno's drivers of today offer |
| `android.patch` | a window system for Android (`src/wsi/android`): a window is the host's `ANativeWindow`, the display the size the host gives in `DXVK_ANDROID_DISPLAY`; and swap chains keep 8 bits per channel on Android's surfaces, which offer `R8G8B8A8` but not the `B8G8R8A8` Direct3D's back buffers ask for (DXVK would take a 10-bit format instead) |
| licence | zlib (DXVK's own `LICENSE`); the patch is ours, under the same terms |

Measured on an AYN Thor (Adreno 740, Vulkan 1.3): a device, Shader Model 3
shaders, BC (DXT) textures and presenting to a surface work; no graphics
pipeline library, so pipelines compile when first drawn (DXVK keeps a cache of
them between runs).
