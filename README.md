<picture>
  <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/Gistix/CreationEngineRaytracing/main/assets/Logo_DarkMode.png">
  <source media="(prefers-color-scheme: light)" srcset="https://raw.githubusercontent.com/Gistix/CreationEngineRaytracing/main/assets/Logo_LightMode.png">
  <img alt="Shows the Creation Engine Raytracing black logo in light color mode and a grayish blue one in dark color mode." src="https://raw.githubusercontent.com/Gistix/CreationEngineRaytracing/main/assets/Logo_DarkMode.png">
</picture>

# Creation Engine Raytracing
A SKSE plugin for hardware raytracing on compatible Creation Engine games. 

| Game | Support | Requirements |
|----------|----------|----------|
| Skyrim SE/AE  | Yes | [Community Shaders](https://github.com/Gistix/skyrim-community-shaders/tree/rt-vulkan) |
| Fallout 4  | Yes | None |

### Requirements
- [DearModdingUI](https://github.com/Dear-Modding-FO4/DearModdingUI) (Fallout 4, optional): in-game settings page. Without it, edit `Data/F4SE/Plugins/CreationEngineRaytracing.json`.

### Features
- Pathtracing
- Raytraced Indirect illumination (diffuse and specular)
- Raytraced Volumetric Lighting (Raytraced shadows)

#### Supports
- Subsurface Scattering
- Hair BSDF
- ReSTIR GI
- Stable Planes/Primary Surface Replacement
