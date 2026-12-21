# any-apple-os: Vion bridge static library

This folder replaces the old `gui-ios` app target. Instead of building a whole app, it builds the
Vion bridge (`ios_bridge.cpp`) and the emulator core as a **static library for iOS and iPadOS**,
packaged so another Xcode project can link it.

| What | Kind | In the app |
|---|---|---|
| `VionBridge.xcframework` | static (`libVionBridge.a`, device arm64 + simulator arm64) | Link, **Do Not Embed** |
| `Frameworks/MoltenVK.xcframework` | static | Link, **Do Not Embed** |
| `Frameworks/libavformat`, `libavcodec`, `libavutil`, `libavfilter`, `libswscale`, `libswresample` `.xcframework` | dynamic (FFmpeg prebuilts) | Link, **Embed & Sign** |
| `Resources/zips/shaders-builtin.zip`, `Resources/fonts/OpenSans-Regular.ttf` | bundle resources | Copy Bundle Resources |
| `include/VionBridge/ios_bridge.h` + `module.modulemap` | public header | `import VionBridge` |
| `VionBridge.xcconfig` | build settings and linker flags | Base the app target on it |
| `VionBridge.entitlements` | memory entitlements | Code Signing Entitlements |

`libVionBridge.a` holds the bridge and every static library it depends on (the Vita3K modules,
SDL3, cubeb, OpenSSL, fmt, spdlog, pugixml, miniz and the rest), merged with `libtool`. FFmpeg's
prebuilt iOS xcframeworks are dynamic, so they can't be merged into a static library and are
shipped next to it instead.

## Building

On a Mac with Xcode and CMake (and Ninja, unless you pass `GENERATOR=Xcode`), with the
submodules checked out:

```sh
vita3k/any-apple-os/build-xcframework.sh            # writes dist/any-apple-os/VionBridge
vita3k/any-apple-os/build-xcframework.sh ~/Desktop  # or pick the output folder
CONFIG=Debug GENERATOR=Xcode vita3k/any-apple-os/build-xcframework.sh
```

The script configures the repository twice (`iphoneos` and `iphonesimulator`, arm64, iOS 17.0),
builds the `VionBridgePackage` target for each, and combines the two libraries with
`xcodebuild -create-xcframework`.

To build one SDK by hand:

```sh
cmake -S . -B build/ios -G Ninja -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
      -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_BUILD_TYPE=Release
cmake --build build/ios --target VionBridgePackage
# -> build/ios/VionBridge/iphoneos/package
```

CMake targets defined here:

- `VionBridge` merges everything into `VionBridge/<sdk>/lib/libVionBridge.a`.
- `VionBridgePackage` collects the merged library, headers, MoltenVK, FFmpeg, resources,
  `.xcconfig` and entitlements into `VionBridge/<sdk>/package`.

`VITA3K_RENDERER_METAL` (default `ON`) builds the native Metal renderer, which new configs use.
`set_renderer_backend("Vulkan")` or `("Metal")` switches it from the app; the choice is saved to the config.

`VITA3K_STATIC_MOLTENVK` (default `ON` on iOS) selects MoltenVK's static xcframework and makes
the renderer take `vkGetInstanceProcAddr` directly from it instead of loading a MoltenVK dylib.
Set it to `OFF` to go back to the dynamic MoltenVK framework; the app must then embed it.

## Adding it to an app

1. Copy the `VionBridge` folder next to your `.xcodeproj` and drag it into the project.
2. In the app target's **General > Frameworks, Libraries, and Embedded Content**, add
   `VionBridge.xcframework` and `MoltenVK.xcframework` as *Do Not Embed*, and the six FFmpeg
   xcframeworks as *Embed & Sign*.
3. In **Info > Configurations**, base the app target on `VionBridge/VionBridge.xcconfig` (or copy
   its settings into your own `.xcconfig`). It sets C++ interop, the header and Swift include
   paths, iOS 17.0 for iPhone and iPad, and the system frameworks the library needs in
   `OTHER_LDFLAGS`. Adjust `VION_BRIDGE_ROOT` if the folder isn't at `$(PROJECT_DIR)/VionBridge`.
4. Add `Resources/zips` and `Resources/fonts` to the app as folder references, so the bundle has
   `zips/shaders-builtin.zip` and `fonts/OpenSans-Regular.ttf` where the bridge calls below
   expect them.
5. Set **Code Signing Entitlements** to `VionBridge/VionBridge.entitlements`, or merge its keys
   into yours (increased memory limit, extended virtual addressing).
6. For controllers and Bluetooth, add the Info.plist keys the old app used:
   `GCSupportsControllerUserInteraction`, `GCSupportedGameControllers` (ExtendedGamepad),
   `NSBluetoothAlwaysUsageDescription` and `NSCameraUsageDescription`.

## Using it from Swift

```swift
import VionBridge

print_about() // starts SDL audio and gamepad
let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
initialize_folders(std.string(documents.path))

// Unpack the built-in shaders once (the old app did this on first launch).
let shaders = documents.appending(component: "static_assets").appending(component: "shaders-builtin")
if let zip = Bundle.main.url(forResource: "shaders-builtin", withExtension: "zip", subdirectory: "zips") {
    unzip_file(zip.path, shaders.path)
}

// Boot a game into a CAMetalLayer-backed view.
let fonts = Bundle.main.resourceURL!.appending(component: "fonts")
boot_game(std.string(titleID), std.string(fonts.path),
          Unmanaged.passUnretained(metalLayer).toOpaque(),
          UInt32(view.bounds.width), UInt32(view.bounds.height))
```

The rest of the interface (package, firmware and license installs, app scanning, touch, button
and stick input, `stop_game`) is in `include/VionBridge/ios_bridge.h`. The header only needs the
C++ standard library, so the Vita3K source tree is not needed on the host's search paths.
