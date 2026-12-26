"""Generates the Skyrim settings menu (SkyUI, through MCM Helper) in package/Skyrim.

The setting ids are read by src/Standalone/Skyrim/Config.cpp, which has to know every one of them.
"""
import json
import struct
from pathlib import Path

NAME = "CreationEngineRaytracing"
ROOT = Path(__file__).resolve().parent.parent / "package" / "Skyrim"
RESTART = "Needs a restart."


def header(text):
    return {"text": text, "type": "header"}


def control(id, text, help, default, type, source, **options):
    result = {"id": id, "text": text, "type": type}
    if help:
        result["help"] = help
    result["valueOptions"] = {"sourceType": source, **options}
    result["default"] = default
    return result


def toggle(id, text, help, default):
    return control(id, text, help, int(default), "toggle", "ModSettingBool")


def integer(id, text, help, default, low, high):
    return control(id, text, help, default, "slider", "ModSettingInt", min=low, max=high, step=1, formatString="{0}")


def real(id, text, help, default, low, high, step=0.01):
    decimals = 1 if step >= 0.1 else 2
    return control(id, text, help, default, "slider", "ModSettingFloat", min=low, max=high, step=step, formatString="{%d}" % decimals)


def choice(id, text, help, default, *options):
    # SkyUI ends the list at either of these
    assert not any(option.lower() in ("none", "") for option in options), id
    return control(id, text, help, default, "enum", "ModSettingInt", options=list(options))


def group(number, switch, *controls):
    """Shows the controls only while the switch is on."""
    switch["groupControl"] = number
    for item in controls:
        inner = item.get("groupCondition")
        item["groupCondition"] = {"AND": [number, inner]} if inner else number
        item["groupBehavior"] = "hide"
    return [switch, *controls]


PAGES = {
    "Home": [
        header("General"),
        toggle("bEnabled:General", "Path Tracing", "Replaces the game's lighting with path tracing.", True),
        toggle("bRenderTreeLOD:General", "Render Tree LOD", "Path traces distant trees. They are missing without it.", True),
        toggle("bRenderGrass:General", "Render Grass", "Path traces grass, which costs performance. It is missing without it.", True),
        choice("iRasterCull:General", "Raster Cull", "Skips the game's own drawing of what path tracing replaces. Full skips more of the game's work.", 1, "Disabled", "Enabled", "Full"),
        toggle("bLinearLighting:General", "Linear Lighting", "Only with Community Shaders. Turn on when its post processing mode is Post Processing, off for Vanilla.", False),
        header("Advanced"),
        toggle("bShaderExecutionReordering:Advanced", "Shader Execution Reordering", "Groups similar rays for speed, on GPUs that support it.", True),
        toggle("bUseRayQuery:Advanced", "Use Ray Query", "Traces from compute shaders. Ignored while Shader Execution Reordering is active. " + RESTART, True),
        header("Debug"),
        toggle("bValidationLayer:Debug", "Validation Layer", "Checks rendering calls for errors, slow. " + RESTART, False),
    ],
    "General": [
        header("General"),
        integer("iBounces:General", "Bounces", "Maximum indirect bounces per path.", 2, 1, 8),
        integer("iSamplesPerPixel:General", "Samples Per Pixel", "Paths traced per pixel each frame.", 1, 1, 16),
        choice("iRussianRoulette:General", "Russian Roulette", "Ends unimportant paths early.", 1, "Disabled", "Standard", "Enhanced"),
        choice("iDenoiser:General", "Denoiser", "DLSS Ray Reconstruction needs an RTX GPU. Accumulation is for still screenshots.", 1,
               "Off", "NRD Reblur", "NRD Relax", "DLSS Ray Reconstruction", "Accumulation"),
        choice("iUpscaling:General", "Upscaling", "Only with DLSS Ray Reconstruction. Path traces at a lower resolution, the rest of the game stays native.", 0,
               "Native (DLAA)", "Quality", "Balanced", "Performance", "Ultra Performance"),
        choice("iReconstructionModel:General", "DLSS Model", "Only with DLSS Ray Reconstruction. Default lets DLSS choose, the others differ in quality and speed.", 0,
               "Default", "Preset D", "Preset E", "Preset F"),
        header("Advanced"),
        toggle("bStablePlanes:General", "Stable Planes", "Separates mirror reflections and refractions for the denoiser.", False),
    ],
    "Material": [
        header("Material"),
        real("fRoughnessMin:Material", "Roughness Min", "", 0.0, 0.0, 1.0),
        real("fRoughnessMax:Material", "Roughness Max", "", 1.0, 0.0, 1.0),
        real("fMetalnessMin:Material", "Metalness Min", "", 0.0, 0.0, 1.0),
        real("fMetalnessMax:Material", "Metalness Max", "", 1.0, 0.0, 1.0),
        choice("iDiffuseBRDF:Material", "Diffuse BRDF", "", 1, "Lambert", "Burley", "Oren-Nayar", "Gotanda", "Chan"),
    ],
    "Lighting": [
        header("Lighting"),
        real("fDirectional:Lighting", "Directional Strength", "Sun and moon light after the first bounce. Direct light always has the game's brightness.", 5.0, 0.0, 20.0, 0.1),
        real("fPoint:Lighting", "Point Strength", "Point and spot light after the first bounce. Direct light always has the game's brightness.", 5.0, 0.0, 20.0, 0.1),
        toggle("bLodDimmer:Lighting", "LOD Dimmer", "Dims distant lights like the game does.", False),
        real("fEmissive:Lighting", "Emissive Strength", "Glowing surfaces.", 5.0, 0.0, 20.0, 0.1),
        real("fEffect:Lighting", "Effect Strength", "Effect meshes, such as fire.", 5.0, 0.0, 20.0, 0.1),
        real("fSky:Lighting", "Sky Strength", "Light from the sky.", 5.0, 0.0, 20.0, 0.1),
        choice("iCelestialColors:Lighting", "Moonlight Color", "Default uses the game's color. Hue uses each moon's color, Absolute also its brightness.", 0, "Default", "Hue", "Absolute"),
    ],
    "Hair": [
        header("Hair"),
        choice("iHairBSDF:Hair", "Hair BSDF", "The other hair settings do nothing while this is off.", 2, "Off", "Chiang BSDF", "Far Field BCSDF"),
        real("fAzimuthalRoughness:Hair", "Hair Azimuthal Roughness", "Highlight width across the strands, for Chiang BSDF.", 0.5, 0.05, 1.0),
        *group(1, toggle("bMaterialOverride:Hair", "Material Override", "Replaces the smoothness and scales the color of the game's hair materials.", True),
               real("fSmoothness:Hair", "Smoothness", "Higher values make sharper highlights.", 0.7, 0.0, 1.0),
               real("fBaseColorMult:Hair", "Hair Base Color Multiplier", "Brightens or darkens the hair color.", 1.0, 0.0, 10.0, 0.1)),
    ],
    "Subsurface Scattering": [
        header("Subsurface Scattering"),
        *group(1, toggle("bEnabled:SubsurfaceScattering", "Subsurface Scattering", "Traced subsurface scattering on skin.", False),
               integer("iSampleCount:SubsurfaceScattering", "Sample Count", "Higher values are less noisy but slower.", 1, 1, 4),
               real("fMaxSampleRadius:SubsurfaceScattering", "Max Sample Radius", "How far light can spread under the skin.", 1.0, 0.1, 64.0, 0.1),
               toggle("bTransmission:SubsurfaceScattering", "Transmission", "Lets light through thin parts, such as ears.", True),
               *group(2, toggle("bMaterialOverride:SubsurfaceScattering", "Material Override", "Replaces each material's scattering with the values below.", False),
                      real("fTransmissionColorR:SubsurfaceScattering", "Transmission Color Red", "", 1.0, 0.0, 1.0),
                      real("fTransmissionColorG:SubsurfaceScattering", "Transmission Color Green", "", 0.735, 0.0, 1.0),
                      real("fTransmissionColorB:SubsurfaceScattering", "Transmission Color Blue", "", 0.612, 0.0, 1.0),
                      real("fScatteringColorR:SubsurfaceScattering", "Scattering Color Red", "", 1.0, 0.0, 1.0),
                      real("fScatteringColorG:SubsurfaceScattering", "Scattering Color Green", "", 1.0, 0.0, 1.0),
                      real("fScatteringColorB:SubsurfaceScattering", "Scattering Color Blue", "", 1.0, 0.0, 1.0),
                      real("fScale:SubsurfaceScattering", "Scale", "Scattering distance multiplier.", 40.0, 1.0, 1000.0, 1.0),
                      real("fAnisotropy:SubsurfaceScattering", "Anisotropy", "Negative values scatter light backward, positive values forward.", -0.5, -0.99, 0.99))),
    ],
    "SHaRC": [
        header("SHaRC"),
        toggle("bEnabled:SHaRC", "SHaRC", "Radiance cache for the later bounces.", False),
    ],
    "ReSTIR DI": [
        header("ReSTIR DI"),
        *group(1, toggle("bEnabled:ReSTIRDI", "ReSTIR DI", "Reuses point and spot light samples across pixels and frames on directly visible surfaces.", False),
               integer("iMaxHistory:ReSTIRDI", "Max History Length", "Higher values are smoother but react slower to lighting changes.", 20, 1, 64),
               integer("iSpatialSamples:ReSTIRDI", "Spatial Samples", "Neighboring pixels reused each frame.", 2, 0, 8),
               real("fSpatialRadius:ReSTIRDI", "Spatial Radius", "Reuse distance in pixels.", 32.0, 1.0, 64.0, 1.0),
               toggle("bBoilingFilter:ReSTIRDI", "Boiling Filter", "Removes overly bright samples before they spread.", True),
               real("fBoilingFilterStrength:ReSTIRDI", "Boiling Filter Strength", "", 0.2, 0.0, 1.0),
               toggle("bDiscardInvisible:ReSTIRDI", "Discard Shadowed Samples", "Less noise in shadows, but darkens around shadow edges.", False)),
    ],
    "ReSTIR GI": [
        header("ReSTIR GI"),
        *group(1, toggle("bEnabled:ReSTIRGI", "ReSTIR GI", "Reuses indirect light samples across pixels and frames.", False),
               choice("iResampling:ReSTIRGI", "Resampling", "Where samples are reused from.", 3, "Off", "Temporal", "Spatial", "Temporal and Spatial", "Fused Spatiotemporal"),
               integer("iMaxHistory:ReSTIRGI", "Max History Length", "Higher values are smoother but react slower to lighting changes.", 20, 1, 64),
               integer("iMaxAge:ReSTIRGI", "Max Sample Age", "Frames a sample can be reused for before it is dropped.", 100, 1, 255),
               choice("iBiasCorrection:ReSTIRGI", "Bias Correction", "Ray Traced is the most accurate around corners, but costs extra rays.", 1, "Off", "Basic", "Ray Traced"),
               integer("iSpatialSamples:ReSTIRGI", "Spatial Samples", "Neighboring pixels reused each frame.", 2, 0, 8),
               real("fSpatialRadius:ReSTIRGI", "Spatial Radius", "Reuse distance in pixels.", 32.0, 1.0, 64.0, 1.0),
               toggle("bBoilingFilter:ReSTIRGI", "Boiling Filter", "Removes overly bright samples before they spread.", True),
               real("fBoilingFilterStrength:ReSTIRGI", "Boiling Filter Strength", "", 0.4, 0.0, 1.0),
               toggle("bFinalVisibility:ReSTIRGI", "Final Visibility", "Traces a ray to the selected sample. Without it, light leaks around corners.", True),
               toggle("bFinalMIS:ReSTIRGI", "Final MIS", "Sharper but noisier reflections on glossy surfaces.", False)),
    ],
}


def write_menu(folder):
    sections = {}
    pages = []
    for name, items in PAGES.items():
        content = []
        for item in items:
            item = dict(item)
            if "id" in item:
                key, section = item["id"].split(":")
                assert key not in sections.setdefault(section, {}), item["id"]
                sections[section][key] = item.pop("default")
            content.append(item)
        # Pages do not inherit the fill mode, without it their entries alternate between two columns
        pages.append({"pageDisplayName": name, "cursorFillMode": "topToBottom", "content": content})

    menu = {
        "$schema": "https://raw.githubusercontent.com/Exit-9B/MCM-Helper/main/docs/config.schema.json",
        "modName": NAME,
        "displayName": "Creation Engine Raytracing",
        "minMcmVersion": 9,
        "pages": pages,
    }
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "config.json").write_text(json.dumps(menu, indent=2) + "\n", encoding="utf-8", newline="\n")
    text = "\n".join("[%s]\n%s" % (section, "".join("%s=%s\n" % entry for entry in keys.items())) for section, keys in sections.items())
    (folder / "settings.ini").write_text(text, encoding="ascii", newline="\n")


def write_plugin(path):
    """A light plugin with the one quest SkyUI needs to find the menu."""
    def text(value):
        return struct.pack("<H", len(value)) + value.encode("ascii")

    def field(type, data=b""):
        return type + struct.pack("<H", len(data)) + data

    def record(type, flags, id, data):
        return type + struct.pack("<IIIIHH", len(data), flags, id, 0, 44, 0) + data

    quest = 0x01000800
    # Script object version 5, format 2, one script
    scripts = struct.pack("<HHH", 5, 2, 1)
    string_property = struct.pack("<BB", 2, 1)
    vmad = scripts + text("MCM_ConfigBase") + b"\0" + struct.pack("<H", 1) + text("ModName") + string_property + text(NAME)
    # No quest fragments, one alias with a script
    vmad += struct.pack("<BHHH", 2, 0, 0, 1)
    vmad += struct.pack("<HhI", 0, 0, quest) + scripts + text("SKI_PlayerLoadGameAlias") + b"\0" + struct.pack("<H", 0)

    data = field(b"EDID", b"CERT_ConfigMenuQuest\0") + field(b"VMAD", vmad)
    data += field(b"DNAM", struct.pack("<HBBII", 0x111, 0, 0xFF, 0, 0))  # Starts with the game
    data += field(b"NEXT") + field(b"ANAM", struct.pack("<I", 1))
    data += field(b"ALST", struct.pack("<I", 0)) + field(b"ALID", b"PlayerAlias\0") + field(b"FNAM", struct.pack("<I", 0))
    data += field(b"ALFR", struct.pack("<I", 0x14)) + field(b"VTCK", struct.pack("<I", 0)) + field(b"ALED")
    quests = record(b"QUST", 0, quest, data)

    head = field(b"HEDR", struct.pack("<fII", 1.7, 2, 0x801)) + field(b"CNAM", b"DEFAULT\0")
    head += field(b"MAST", b"Skyrim.esm\0") + field(b"DATA", bytes(8))
    light = 0x200
    path.write_bytes(record(b"TES4", light, 0, head) + b"GRUP" + struct.pack("<I4sIII", 24 + len(quests), b"QUST", 0, 0, 0) + quests)


if __name__ == "__main__":
    write_menu(ROOT / "MCM" / "Config" / NAME)
    write_plugin(ROOT / (NAME + ".esp"))
