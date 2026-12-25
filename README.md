<picture>
  <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/Gistix/CreationEngineRaytracing/main/assets/Logo_DarkMode.png">
  <source media="(prefers-color-scheme: light)" srcset="https://raw.githubusercontent.com/Gistix/CreationEngineRaytracing/main/assets/Logo_LightMode.png">
  <img alt="Shows the Creation Engine Raytracing black logo in light color mode and a grayish blue one in dark color mode." src="https://raw.githubusercontent.com/Gistix/CreationEngineRaytracing/main/assets/Logo_DarkMode.png">
</picture>

# Creation Engine Raytracing
A SKSE/F4SE plugin for hardware raytracing on compatible Creation Engine games. 

| Game | Support |
|----------|----------|
| Skyrim SE/AE  | Yes |
| Fallout 4  | Yes |

### Requirements
#### Skyrim SE/AE
- [Engine Fixes](https://github.com/aers/EngineFixesSkyrim64) and [Crash Logger](https://github.com/alandtse/CrashLoggerSSE).
- [SkyUI](https://github.com/schlangster/skyui) and [MCM Helper](https://github.com/Exit-9B/MCM-Helper) (optional): in-game settings menu. Without them, copy `Data/MCM/Config/CreationEngineRaytracing/settings.ini` to `Data/MCM/Settings/CreationEngineRaytracing.ini` and edit the copy.
- [Community Shaders](https://github.com/Gistix/skyrim-community-shaders/tree/rt-vulkan) (optional): replaces the standalone mode and its settings menu. Needed for raytraced indirect illumination without path tracing, and for raytraced volumetric lighting.

#### Fallout 4
- [DearModdingUI](https://github.com/Dear-Modding-FO4/DearModdingUI) (optional): in-game settings page. Without it, edit `Data/F4SE/Plugins/CreationEngineRaytracing.json`.

### Features
- Pathtracing
- Raytraced Indirect illumination (diffuse and specular)
- Raytraced Volumetric Lighting (Raytraced shadows)

#### Supports
- Subsurface Scattering
- Hair BSDF
- ReSTIR GI
- Stable Planes/Primary Surface Replacement
- DLSS Ray Reconstruction and upscaling, in builds that include it
