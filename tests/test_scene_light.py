"""The lighting the game ships for a scene (host/oot_scene_light.c, host/oot_scene_light.h): the lights placed in it, the lights rigged to
objects, its environment (the lights of its set, the world's palette slots, the palettes and the time-of-day tables), the fog volumes
placed in it and the baked light list, read through the host's file layer (host/oot_romfs.c, mods first) on top of the map reader's table
(host/oot_banc.c).

No game file: a RomFS folder is made here with invented names and values, in both byte orders, the way tests/test_banc_reader.py does
(its builders for BYML, SARC and zstd frames are the ones used): the scene's settings and placement lists, the placement file of the lights
(a child with a $parent that adds a group and a light, merged), the settings of a point, spot and amplifier light (one of them in a "mod"
that replaces the RomFS file, one with a $parent chain), the rig lists (the Main list and the UI one, a group file that is not there,
entries keyed by an actor, by one placement's hash and by nothing, a setting that is not there), the time table list, the set of the
environment with its light files, a world file with palette slots and a condition, the palette pack (a frame made with a dictionary: a
palette with a $parent, a fixed one, two time tables, a palette a table names that the pack lacks), a fog volume's parameter file with a
parent, and a baked light list. The test then checks every field the reader gives, the merge of dictionaries across $parent, the lookup of
the rig lights of a placed object, the reading of the baked records, and that the enumeration constants in the source are the MurmurHash3
of their names. Then each input is cut at every length (the file itself, and its content in a frame that is whole) and the scene loaded
again: the same table or a part counted as missing, never a crash, with the sanitizer where the compiler has it.

    python -I -B tests/test_scene_light.py [--cc gcc]
"""
import argparse
import importlib.util
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_MODULES = ["zstandard"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"

_spec = importlib.util.spec_from_file_location("banc_test_helpers", ROOT / "tests" / "test_banc_reader.py")
tb = importlib.util.module_from_spec(_spec)
sys.modules["banc_test_helpers"] = tb
_spec.loader.exec_module(tb)
U32, U64, byml, sarc, frame = tb.U32, tb.U64, tb.byml, tb.sarc, tb.frame


def murmur3(name):
    """MurmurHash3 (x86, 32 bits, seed 0): the hash of an enumeration's name in the game's files"""
    data = name.encode()
    h, c1, c2 = 0, 0xcc9e2d51, 0x1b873593
    rotl = lambda x, r: ((x << r) | (x >> (32 - r))) & 0xffffffff
    for i in range(len(data) // 4):
        k = struct.unpack("<I", data[4 * i:4 * i + 4])[0]
        k = rotl(k * c1 & 0xffffffff, 15) * c2 & 0xffffffff
        h = (rotl(h ^ k, 13) * 5 + 0xe6546b64) & 0xffffffff
    tail, k = data[len(data) // 4 * 4:], 0
    for i in range(len(tail) - 1, -1, -1):
        k = (k << 8) | tail[i]
    if tail:
        h ^= rotl(k * c1 & 0xffffffff, 15) * c2 & 0xffffffff
    h ^= len(data)
    h ^= h >> 16
    h = h * 0x85ebca6b & 0xffffffff
    h ^= h >> 13
    h = h * 0xc2b2ae35 & 0xffffffff
    return h ^ (h >> 16)


H_POINT, H_SPOT, H_AMP = murmur3("Point"), murmur3("Spot"), murmur3("Amplifier")
H_ACTOR, H_INSTANCE, H_DYNAMIC = murmur3("Actor"), murmur3("InstanceID"), murmur3("Dynamic")

# ---- the invented scene

SCENE = "TestScene_Adult"
GG = "System/GameGraphics/"


def ref(rel):
    """a reference as a file names another: Work/<folder>/<name>.<type>.gyml"""
    return "Work/" + rel + ".gyml"


def rom(rel):
    return rel + ".bgyml"


def vec(x, y, z):
    return {"X": x, "Y": y, "Z": z}


def col(r, g, b, a=None):
    c = {"R": r, "G": g, "B": b}
    if a is not None:
        c["A"] = a
    return c


def PT(n): return GG + "LocationalLightPointSetting/%s.game__gfx__LocationalLightPointSetting" % n
def SP(n): return GG + "LocationalLightSpotSetting/%s.game__gfx__LocationalLightSpotSetting" % n
def AM(n): return "Game/LocationalLightAmplifierSetting/%s.game__gfx__LocationalLightAmplifierSetting" % n
def RP(n): return GG + "LocationalLightRigPointSetting/%s.game__gfx__LocationalLightRigPointSetting" % n
def RS(n): return GG + "LocationalLightRigSpotSetting/%s.game__gfx__LocationalLightRigSpotSetting" % n
def RA(n): return GG + "LocationalLightRigAmplifierSetting/%s.game__gfx__LocationalLightRigAmplifierSetting" % n
def RG(n): return GG + "LocationalLightRigGroupSetting/%s.game__gfx__LocationalLightRigGroupSetting" % n
def PLACE(n): return GG + "LocationalLightScenePlacement/%s.game__gfx__LocationalLightScenePlacement" % n
def FOG(n): return GG + "VolumeFogAreaParam/%s.game__gfx__VolumeFogAreaParam" % n
def ENVSET(n): return "gsys/EnvSetParam/%s.gsys__EnvSetParam" % n
def MGR(n): return "agl/EnvObjMgrParam/%s.agl__EnvObjMgrParam" % n
def DIR(n): return "agl/DirectionalLightParam/%s.agl__DirectionalLightParam" % n
def HEMI(n): return "agl/HemisphereLightParam/%s.agl__HemisphereLightParam" % n
def PROJ(n): return "agl/ProjectorParam/%s.agl__ProjectorParam" % n
def WORLD(n): return "WorldMgr/WorldParam/%s.game__wm__WorldParam" % n
def PAL(n): return "WorldMgr/ResEnvPalette/%s.game__wm__ResEnvPalette" % n
def FIX(n): return "WorldMgr/ResFixedEnvPalette/%s.game__wm__ResFixedEnvPaletteParam" % n
def AREA(n): return "WorldMgr/ResEnvPaletteAreaUnique/%s.game__wm__ResEnvPaletteAreaUnique" % n
def TT(n): return "WorldMgr/ResEnvPaletteTimeTable/%s.game__wm__ResEnvPaletteTimeTable" % n


STATIC = [
    {"Gyaml": "Actor_Lamp", "Hash": U64(1), "Translate": [1.0, 2.0, 3.0]},
    {"Gyaml": "Actor_Lamp", "Hash": U64(3)},
    {"Gyaml": "Actor_Plain", "Hash": U64(2)},
    {"Gyaml": "VolumeFogArea", "Hash": U64(0x30), "Translate": [1.0, 2.0, 3.0], "Rotate": [0.0, 0.5, 0.0], "Scale": [4.0, 5.0, 6.0],
     "Dynamic": {"FogParams": "FogA"}},
    {"Gyaml": "Actor_Door", "Hash": U64(0x40), "Dynamic": {"GameModelController_LightTimeTableParamKey": "TableA", "Other": 5}},
]
DYNAMIC = [
    {"Gyaml": "VolumeFogArea", "Hash": U64(0x31), "Scale": [7.0, 8.0, 9.0], "Dynamic": {"FogParams": "FogGone"}},
    {"Gyaml": "VolumeFogArea", "Hash": U64(0x32)},
    {"Gyaml": "Actor_Lamp", "Hash": U64(0x50), "Dynamic": {"GameModelController_LightTimeTableParamKey": "TableB"}},
]


def files(be):
    """{RomFS path: bytes} of everything but the frames (made by Rom with the dictionaries)"""
    f = {}

    def put(path, value):
        f[rom(path)] = byml(value, be)

    put("Banc/GameBancParam/%s.game__banc__GameBancParam" % SCENE,
        {"$parent": ref("Banc/GameBancParam/TestScene.game__banc__GameBancParam"),
         "Banc": {"Main": "Work/Banc/Scene/TestLoc/%s.bcett.json" % SCENE}, "EnvSetName": "EnvTest"})
    put("Banc/GameBancParam/TestScene.game__banc__GameBancParam",
        {"WorldMgrName": ref(WORLD("TestWorld")), "LocationalLightScenePlacement": ref(PLACE("TestPlace")), "TerrainSceneName": "T",
         "FoliageScene": "F"})

    # 1. the lights placed in the scene: a child with a parent that adds a group and a light, and merges into the child's
    put(PLACE("TestPlace"), {
        "$parent": ref(PLACE("TestPlaceBase")), "Hash": U32(5),
        "GroupSetting": {
            "GroupA": {"Hash": U32(11), "EnableGroupOffset": True, "PlacementSetting": {
                "L_point": {"Position": vec(1.0, 2.0, 3.0), "LightType": U32(H_POINT), "PointLightSetting": ref(PT("PointA")),
                            "RandomHash": U32(77), "SearchHash": "find_me"},
                "L_spot": {"Position": vec(-4.0, 5.5, 6.0), "LightType": U32(H_SPOT), "SpotLightSetting": ref(SP("SpotB")),
                           "PointLightSetting": ref(PT("PointB")), "Latitude": -45.0, "Longitude": 90.0, "IsSetPositionDirect": True,
                           "IsValidVolumeFog": False, "BakeType": U32(H_DYNAMIC), "RandomHash": U32(78)},
                "L_inferred": {"Position": vec(0.0, 0.0, 0.0), "PointLightSetting": ref(PT("PointB"))},
                "L_none": {"Position": vec(7, 8, 9)},
                "L_amp": {"Position": vec(1, 1, 1), "LightType": U32(H_AMP), "AmplifierLightSetting": ref(AM("AmpS"))},
                "L_missing": {"Position": vec(2, 2, 2), "LightType": U32(H_POINT), "PointLightSetting": ref(PT("Nope"))}}},
            "GroupB": {"Hash": U32(12), "PlacementSetting": {
                "ランプ": {"Position": vec(0.25, 0.5, 0.75), "SpotLightSetting": ref(SP("SpotBase")), "Latitude": 30.0,
                                      "Longitude": -60.0}}}}})
    put(PLACE("TestPlaceBase"), {
        "Hash": U32(5),
        "GroupSetting": {
            "GroupA": {"Hash": U32(99), "PlacementSetting": {
                "L_parent": {"Position": vec(10, 20, 30), "LightType": U32(H_SPOT), "SpotLightSetting": ref(SP("SpotBase")), "Latitude": 10.0},
                "L_point": {"Position": vec(9, 9, 9), "RandomHash": U32(1)}}},
            "GroupP": {"Hash": U32(13), "PlacementSetting": {
                "L_only_parent": {"Position": vec(0.5, 0.5, 0.5), "AmplifierLightSetting": ""}}}}})
    # (PointA is in the mod's folder too: the mod's file is the one read)
    put(PT("PointA"), {"Name": "PointA", "Color": col(1.0, 0.5, 0.25, 0.75), "ColorTemperature": 2000.0, "IsUseColorTemperature": True,
                       "Intensity": 500.0, "SourceRadius": 2.5, "IsEnableExposure": False})
    put(PT("PointB"), {"Name": "PointB", "Intensity": 3.0, "IsEnableFlickering": True, "FlickeringSpeed": 0.25, "FlickeringIntensityRate": 0.125})
    put(SP("SpotBase"), {"Name": "SpotBase", "ColorTemperature": 5000.0, "IsUseColorTemperature": True, "Intensity": 1.0, "InnerAngle": 10,
                         "OuterAngle": 60.0, "SourceRadius": 0.5, "SourceAttenuationDistance": 3.0, "Color": col(1, 1, 1)})
    put(SP("SpotB"), {"$parent": ref(SP("SpotBase")), "Name": "SpotB", "Intensity": 150.0, "OuterAngle": 30.0})
    put(AM("AmpS"), {"Name": "AmpS", "InitAmplifyCoef": 2.5, "Scale": vec(1.0, 2.0, 3.0), "Rot": vec(0.0, 0.5, 0.0),
                     "StartChangeDist": vec(0.25, 0.25, 0.25), "EndShangeDist": vec(4.0, 5.0, 6.0)})

    # 2. the rigs: the Main list (a group that is there and one that is not) and the UI list
    put(GG + "LocationalLightRigSettingList/Main.game__gfx__LocationalLightRigSettingList",
        {"LightRigGroupSettingPathList": [ref(RG("G1")), ref(RG("GGone"))]})
    put(GG + "LocationalLightRigSettingList/UI.game__gfx__LocationalLightRigSettingList", {"LightRigGroupSettingPathList": [ref(RG("GUI"))]})
    put(RG("G1"), {"LightRigSettingList": [
        {"Actor": ref("Actor/Actor_Lamp.engine__actor__ActorParam"), "BonePrefix": "Bone_A", "IsExactMatchBoneName": True,
         "LightType": U32(H_SPOT), "RefineType": U32(H_ACTOR), "SpotLightRigHash": U32(1001), "SpotLightRigSetting": ref(RS("SpotRigChild")),
         "PointLightRigHash": U32(1002), "PointLightRigSetting": "", "IsEnableExclusiveBind": True},
        {"InstanceID": U64(2), "BonePrefix": "pre", "LightType": U32(H_AMP), "RefineType": U32(H_INSTANCE), "AmplifierLightRigHash": U32(1003),
         "AmplifierLightRigSetting": ref(RA("AmpRigA")), "IsExactMatchBoneName": False},
        {"Actor": ref("Actor/Actor_Lamp.engine__actor__ActorParam"), "InstanceID": U64(0x40), "RefineType": U32(H_INSTANCE), "Fmdb": "ModelX",
         "BonePrefix": "b", "LightType": U32(H_POINT), "PointLightRigHash": U32(1004), "PointLightRigSetting": ref(RP("PointRigA")),
         "IsEnableExclusiveBind": False},
        7,
        {"Actor": ref("Actor/Actor_Plain.engine__actor__ActorParam"), "RefineType": U32(H_ACTOR), "BonePrefix": "x"}]})
    put(RG("GUI"), {"LightRigSettingList": [
        {"BonePrefix": "UI_bone", "LightType": U32(H_SPOT), "SpotLightRigSetting": ref(RS("Missing")), "SpotLightRigHash": U32(2001)}]})
    put(RS("SpotRigA"), {"Name": "RigSpotA", "Color": col(1.0, 0.5, 0.25, 1.0), "ColorTemperature": 3000.0, "Intensity": 15.0,
                         "IsEnableExposure": False, "IsUseColorTemperature": True, "PositionOffset": vec(0.0, 4.0, 0.0), "Latitude": -35.5,
                         "Longitude": 0.5, "OuterAngle": 35.0, "InnerAngle": 5.0, "SourceAttenuationDistance": 1.0, "SourceRadius": 0.25,
                         "IsEnable": True, "IsValidVolumeFog": True, "IsUseTimeTalbe": True, "IsEnableFlickering": True,
                         "FlickeringSpeed": 0.125, "FlickeringIntensityRate": 0.0625})
    put(RS("SpotRigChild"), {"$parent": ref(RS("SpotRigA")), "Intensity": 20.0})
    put(RP("PointRigA"), {"Name": "RigPointA", "Color": col(0.5, 0.5, 0.5, 1.0), "Intensity": 2.5, "SourceRadius": 0.5,
                          "PositionOffset": vec(1.0, -2.0, 3.0)})
    put(RA("AmpRigA"), {"Name": "RigAmp", "InitAmplifyCoef": 1.5, "PositionOffset": vec(0.0, 0.5, 0.0), "Scale": vec(2.0, 2.0, 2.0),
                        "Rot": vec(0.0, 0.0, 0.25), "StartChangeDist": vec(0.5, 0.5, 0.5), "EndChangeDist": vec(1.0, 1.0, 1.0),
                        "IsEnableFlickering": True, "FlickeringSpeed": 0.5, "FlickeringIntensityRate": 0.75})
    put(GG + "LightTimeTableList/Main.game__gfx__LightTimeTableList", {"TimeTableList": {
        "TableA": {"TimeTableArray": [{"Color": col(1.0, 0.5, 0.25, 1.0), "Hour": 8, "Intensity": 2000.0, "Name": "Morning"},
                                      {"Color": col(0.25, 0.25, 1.0), "Hour": 20, "Intensity": 700.0, "Name": "Night"}]},
        "TableB": {"TimeTableArray": []}}})

    # 3. the environment
    put(ENVSET("EnvTest"), {"$parent": ref(ENVSET("EnvBase")), "Name": "EnvTest"})
    put(ENVSET("EnvBase"), {"EnvObj": [ref(MGR("Main")), ref(MGR("Missing"))], "Sky": "Work/agl/SkyParam/X.agl__SkyParam.gyml", "Name": "EnvBase"})
    put(MGR("Main"), {"EnvObj": [ref(DIR("dir_main")), ref(HEMI("hemi_a")), ref(PROJ("proj_a")), ref(DIR("dir_main"))]})
    put(DIR("dir_main"), {"Name": "dir_main", "Group": "main_env", "Enable": True, "Direction": vec(-0.5, -0.5, -0.5),
                          "DiffuseColor": col(1.5, 0.75, 0.5, 1.0), "BacksideColor": col(0.0, 0.0, 0.0, 1.0), "Intensity": 40.0,
                          "ViewCoordinate": False})
    put(HEMI("hemi_a"), {"Name": "hemi", "Group": "static", "Enable": True, "Direction": vec(0.0, 1.0, 0.0), "Intensity": 0.5,
                         "SkyColor": col(0.25, 0.5, 1.0, 1.0), "GroundColor": col(0.5, 0.25, 0.125, 1.0)})
    put(WORLD("TestWorld"), {
        "$parent": ref(WORLD("TestWorldBase")), "Name": "world child", "MainLightAzimuth": 123.5, "DefaultEnvPalette": ref(PAL("PalDay")),
        "ConditionEnvTimePalette": [{"GameDataCondition": "FlagX", "BasePalette_Bluesky": ref(TT("TableCond")),
                                    "BasePalette_Cloudy": ref(TT("TableCond"))}]})
    put(WORLD("TestWorldBase"), {
        "MainLightAzimuth": 1.0, "MainLightElevation": 55.0, "IsSolarMotion": False, "SunriseHoure": 4, "SunsetHoure": 18,
        "IndoorFixedEnvPalette": ref(FIX("FixedA")), "AreaUniquePalette": ref(AREA("AreaGone")), "BasePalette_Bluesky": ref(TT("TableDay")),
        "BasePalette_Cloudy": ref(TT("TableDay")),
        "VolumeFogNoiseParams": {"Noise1Velocity": vec(0.0, -0.5, 0.0), "Noise2Strength": 0.5},
        "WeatherData": {"WeatherFileName": "Work/WorldMgr/ResWeatherInfluenceParam/Cloudy.game__wm__ResWeatherInfluenceParam.gyml",
                        "WeatherWorldSetting": []}})

    # 4. the fog volumes' parameters
    put(FOG("FogA"), {"$parent": ref(FOG("FogBase")), "Fog1Params": {"NearDensity": 2.0, "MieScatterRate": col(1.0, 0.5, 0.25, 1.0)},
                      "ShapeType": U32(12345), "EnableFog1": True})
    put(FOG("FogBase"), {"Fog1Params": {"FarDensity": 8.0, "NearDensity": 99.0, "EnableHeightDecreasingDensity": True},
                         "NoiseParams": {"Noise1Scale": vec(1.0, 2.0, 3.0), "Noise1Strength": 0.5}, "Name": "FogBaseName",
                         "MainLightScale": 0.5, "UseThis": "text"})
    return f


def palette_files(be):
    """the files of Pack/EnvPalette.pack.zs"""
    b = lambda v: byml(v, be)
    rel = lambda r: rom(r)
    return {
        rel(PAL("PalDay")): b({"$parent": ref(PAL("PalBase")), "Name": "Day", "AmbientIntensity": 2.0, "HemiLightColorTop": col(1.0, 1.0, 1.0, 1.0),
                               "HemiLightColorBottom": col(0.25, 0.25, 0.25, 1.0), "HemiLightIntensity": 10.0,
                               "SkySunColor": col(0.75, 0.5, 1.0, 1.0), "SkySunColorIntensity": 2000.0, "FogColor": col(0.5, 0.5, 0.5, 0.0),
                               "FogStart": -5.0, "FogEnd": 600.0, "ExposureValue": 10.0,
                               "VolumeFogParams1": {"MieColor": col(0.8, 0.5, 0.25, 1.0), "NearDensity": 3.0}}),
        rel(PAL("PalBase")): b({"Name": "Base", "BloomIntensity": 0.125, "BloomThreshold": 1.0, "WhiteBalanceTemperature": 7000.0,
                                "BgDifColor": col(1.0, 0.75, 0.5, 1.0), "BgDifIntensity": 4000.0, "BgDifTemperature": 4500.0,
                                "ExposureValue": 99.0, "VolumeFogParams1": {"FarDensity": 5.0, "NearDensity": 77.0}}),
        rel(PAL("PalNight")): b({"Name": "Night", "AmbientIntensity": 0.25, "ExposureValue": 8.0}),
        rel(FIX("FixedA")): b({"Name": "Fixed", "ExposureValue": 7.0, "IsOverwriteBloom": True, "BloomIntensity": 0.0625}),
        rel(TT("TableDay")): b({
            "$parent": ref(TT("TableBase")), "Name": "Day table",
            "TimeTableArray": [
                {"Name": "Sunrise", "Hour": 5, "Min": 30, "BlendTime": 30.0, "Curve": {"Type": "Hermit", "MaxX": 1.0, "Data": [0.0, 0.0, 1.0, 3.5]},
                 "IsBlendCurve": True, "EnvPalette": ref(PAL("PalDay"))},
                {"Name": "Noon", "Hour": 12, "BlendTime": 15.0, "EnvPalette": ref(PAL("PalNight"))},
                {"Name": "Dusk", "Hour": 19, "EnvPalette": ref(PAL("PalGone"))},
                3]}),
        rel(TT("TableBase")): b({"MainLight_Azimuth": 10.5, "MainLight_Elevation": 45.0, "IsForceMainLight": True,
                                 "TimeTableArray": [{"Name": "Replaced", "Hour": 1}]}),
        rel(TT("TableCond")): b({"Name": "Cond", "TimeTableArray": [{"Name": "Only", "Hour": 0, "EnvPalette": ref(PAL("PalNight"))}]}),
    }


def baked_file():
    """BKLT, version 1, the counts (2 points, 1 spot, 2 rectangles), the records (little-endian floats)"""
    points = [[1.0, 2.0, 3.0, 100.0, 50.0, -2.0, 0.25], [4.0, 5.0, 6.0, 0.0, 0.0, 0.0, 0.5]]
    spots = [[7.0, 8.0, 9.0, 0.0, -1.0, 0.0, 10.0, 20.0, 30.0, 5.0, 40.0, 1.0, 0.125]]
    rects = [[1.5, 2.5, 3.5, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.5, 0.25, 0.125, 2.0, 3.0, 0.5],
             [-1.0, -2.0, -3.0, 0.0, 0.0, 1.0, 1.0, 0.0, 0.0, 1.0, 1.0, 1.0, 0.0625, 0.03125, 1.0]]
    out = b"BKLT" + struct.pack("<4I", 1, len(points), len(spots), len(rects))
    for rec in points + spots + rects:
        out += struct.pack("<%df" % len(rec), *rec)
    return out


class Rom:
    """One RomFS folder (and a mod's file) made for a byte order, and the inputs to cut"""

    def __init__(self, base, be):
        self.dir = base / ("rom_be" if be else "rom_le")
        self.mod = base / ("mod_be" if be else "mod_le") / "PointA.bgyml"
        self.be = be
        static = byml({"Actors": STATIC, "FilePath": "x"}, be)
        dynamic = byml({"Actors": DYNAMIC, "FilePath": "x"}, be)
        self.pal_files = palette_files(be)
        pal_pack = sarc(self.pal_files, be)
        actor_pack = sarc({"Actor/Actor_Lamp.engine__actor__ActorParam.bgyml": byml({"Components": {"PhysicsRef": "?p"}}, be)}, be)
        self.dict_list = static + dynamic + b"Actors Gyaml Hash Translate Rotate Scale Name FilePath Dynamic FogParams" * 4
        self.dict_pack = pal_pack + actor_pack + b"WorldMgr/ResEnvPalette TimeTableArray EnvPalette Components" * 4
        self.dict_zs = b"the-zs-dictionary-of-the-test" * 8
        zsdic = sarc({"zs.zsdic": self.dict_zs, "bkprb.zsdic": b"the-bkprb-one" * 4, "bcett.byml.zsdic": self.dict_list,
                      "pack.zsdic": self.dict_pack}, False)
        self.static, self.dynamic, self.pal_pack, self.baked = static, dynamic, pal_pack, baked_file()
        self.files = files(be)
        self.files.update({
            "Pack/ZsDic.pack.zs": frame(zsdic),
            "Banc/TestLoc/%s_Static.bcett.byml.zs" % SCENE: frame(static, self.dict_list),
            "Banc/TestLoc/%s_Dynamic.bcett.byml.zs" % SCENE: frame(dynamic, self.dict_list),
            "Pack/EnvPalette.pack.zs": frame(pal_pack, self.dict_pack),
            "Pack/Actor/Actor_Lamp.pack.zs": frame(actor_pack, self.dict_pack),
            "Bake/Light/%s.bklight.zs" % SCENE: frame(self.baked, self.dict_zs),
            rom(PT("PointA")): byml({"Name": "PointA from the RomFS", "Intensity": 1.0}, be),
        })
        for rel, data in self.files.items():
            path = self.dir / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        self.mod.parent.mkdir(parents=True, exist_ok=True)
        self.mod.write_bytes(byml({"Name": "PointA", "Color": col(1.0, 0.5, 0.25, 0.75), "ColorTemperature": 2000.0, "IsUseColorTemperature": True,
                                   "Intensity": 99.0, "SourceRadius": 2.5, "IsEnableExposure": False}, be))

    def inputs(self):
        """(RomFS file, its content or None when it is not a frame or has no content to cut, the dictionary)"""
        out = [(rom(r), None, None) for r in (
            PLACE("TestPlace"), PLACE("TestPlaceBase"), SP("SpotB"), SP("SpotBase"), AM("AmpS"), RS("SpotRigChild"), RP("PointRigA"),
            RA("AmpRigA"), RG("G1"), RG("GUI"), GG + "LocationalLightRigSettingList/Main.game__gfx__LocationalLightRigSettingList",
            GG + "LightTimeTableList/Main.game__gfx__LightTimeTableList", ENVSET("EnvTest"), ENVSET("EnvBase"), MGR("Main"), DIR("dir_main"),
            HEMI("hemi_a"), WORLD("TestWorld"), WORLD("TestWorldBase"), FOG("FogA"), FOG("FogBase"))]
        out += [("Banc/TestLoc/%s_Static.bcett.byml.zs" % SCENE, self.static, self.dict_list),
                ("Banc/TestLoc/%s_Dynamic.bcett.byml.zs" % SCENE, self.dynamic, self.dict_list),
                ("Pack/EnvPalette.pack.zs", self.pal_pack, self.dict_pack),
                ("Bake/Light/%s.bklight.zs" % SCENE, self.baked, self.dict_zs),
                ("Pack/ZsDic.pack.zs", None, None)]
        return out

    def cuts(self, rel, content, dictionary, out):
        """every cut of the file (and of its content, in a frame that is whole): files 0..n-1 in out"""
        whole = self.files[rel]
        # (a plain file is a BYML: cut at every length. A frame is the vendored decoder's to refuse: cut at the first 128 lengths
        # and at every fifth after, in the first byte order only)
        plain = rel.endswith(".bgyml")
        pieces = [whole[:k] for k in range(len(whole)) if plain or (not self.be and (k < 128 or k % 5 == 0))]
        if content:
            step = (1 if len(content) < 1500 else 3) if not self.be else 5   # (the second byte order: the BYML reader's own cuts above, here a sample)
            pieces += [frame(content[:k], dictionary) for k in range(1, len(content), step)]
        out.mkdir(parents=True)
        for i, p in enumerate(pieces):
            (out / str(i)).write_bytes(p)
        return len(pieces)


def c_str(p):
    return '"%s"' % str(p).replace("\\", "/")


HARNESS = r"""
#include "oot_banc.h"
#include "oot_scene_light.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
const char *hos_romfs_dir;
static const char *mod_file;
/* (the host's file layer: the mods' index has one file, the point light PointA) */
int hos_mods_romfs(const char *rel, char *out, size_t cap) {
    if (strcmp(rel, "System/GameGraphics/LocationalLightPointSetting/PointA.game__gfx__LocationalLightPointSetting.bgyml")) return 0;
    snprintf(out, cap, "%s", mod_file);
    return 1;
}
void hos_log(const char *fmt, ...) { (void)fmt; }

static int failed;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); failed = 1; } } while (0)

static int str_is(const char *a, const char *b) { return a && !strcmp(a, b); }
static int same(const float *a, int n, ...) {
    va_list ap;
    va_start(ap, n);
    int ok = 1;
    for (int i = 0; i < n; i++) ok &= a[i] == (float)va_arg(ap, double);
    va_end(ap);
    return ok;
}

static const SlPlacedLight *placed(const char *group, const char *name) {
    for (size_t i = 0; i < sl_placed_count(); i++) {
        const SlPlacedLight *p = sl_placed(i);
        if (str_is(p->group, group) && str_is(p->name, name)) return p;
    }
    return NULL;
}

static const SlValue *V(const SlParams *p, const char *k, int kind) {
    const SlValue *v = sl_param(p, k);
    if (!v || v->kind != kind) { fprintf(stderr, "missing value %s\n", k); failed = 1; return NULL; }
    return v;
}
#define NUM(p, k, x) do { const SlValue *v_ = V(p, k, SL_V_NUMBER); CHECK(v_ && v_->v[0] == (float)(x)); } while (0)
#define BOOLV(p, k, x) do { const SlValue *v_ = V(p, k, SL_V_BOOL); CHECK(v_ && v_->v[0] == (float)(x)); } while (0)
#define COLORV(p, k, r, g, b, a) do { const SlValue *v_ = V(p, k, SL_V_COLOR); CHECK(v_ && same(v_->v, 4, r, g, b, a)); } while (0)
#define VEC3V(p, k, x, y, z) do { const SlValue *v_ = V(p, k, SL_V_VEC3); CHECK(v_ && same(v_->v, 3, x, y, z)); } while (0)
#define STRV(p, k, s) do { const SlValue *v_ = V(p, k, SL_V_STRING); CHECK(v_ && str_is(v_->str, s)); } while (0)

static void full(void) {
    BancCounts bc;
    SlCounts c;
    char why[160] = "";
    CHECK(banc_load("TestScene_Adult", &bc, why, sizeof why));
    CHECK(!sl_load("Other", &c, why, sizeof why) && why[0] && sl_placed_count() == 0 && !sl_scene()[0]);   /* (not the scene banc holds) */
    CHECK(sl_load("TestScene_Adult", &c, why, sizeof why));
    CHECK(str_is(sl_scene(), "TestScene_Adult"));
    CHECK(c.failures == 2 && c.missing_parents == 0 && c.env_set_missing == 0);   /* (the rig group that is not there, the env mgr that is not) */

    /* 1. the lights placed in the scene */
    CHECK(c.placed_files == 2 && c.placed == 9 && sl_placed_count() == 9 && !sl_placed(9) && c.placed_unresolved == 1);
    static const char *const order[9][2] = {{"GroupA", "L_amp"}, {"GroupA", "L_inferred"}, {"GroupA", "L_missing"}, {"GroupA", "L_none"},
        {"GroupA", "L_point"}, {"GroupA", "L_spot"}, {"GroupA", "L_parent"}, {"GroupB", "\xe3\x83\xa9\xe3\x83\xb3\xe3\x83\x97"}, {"GroupP", "L_only_parent"}};
    for (size_t i = 0; i < 9; i++) CHECK(str_is(sl_placed(i)->group, order[i][0]) && str_is(sl_placed(i)->name, order[i][1]));   /* (child first, then the parent's) */
    const SlPlacedLight *p = placed("GroupA", "L_point");
    CHECK(p && p->kind == SL_POINT && p->flags == SL_PLACED_KIND_FROM_FILE && p->settings_present == 1);
    CHECK(p->group_hash == 11 && p->group_offset == 1 && p->random_hash == 77 && str_is(p->search_hash, "find_me") && p->bake_type == 0);
    CHECK(same(p->position, 3, 1.0, 2.0, 3.0));   /* (the child's position, not the parent's 9, 9, 9) */
    CHECK(p->light.found && str_is(p->light.name, "PointA") && p->light.has == (SL_HAS_COLOR | SL_HAS_TEMPERATURE | SL_HAS_USE_TEMPERATURE |
          SL_HAS_INTENSITY | SL_HAS_EXPOSURE | SL_HAS_RADIUS));
    CHECK(same(p->light.color, 4, 1.0, 0.5, 0.25, 0.75) && p->light.color_temperature == 2000.0f && p->light.use_temperature == 1);
    CHECK(p->light.intensity == 99.0f && p->light.source_radius == 2.5f && p->light.enable_exposure == 0);   /* (the mod's file) */
    CHECK(str_is(p->light.file, "System/GameGraphics/LocationalLightPointSetting/PointA.game__gfx__LocationalLightPointSetting.bgyml"));
    p = placed("GroupA", "L_spot");
    CHECK(p && p->kind == SL_SPOT && p->settings_present == 3);
    CHECK(p->flags == (SL_PLACED_LATLON | SL_PLACED_DIRECT | SL_PLACED_VOLUME_FOG | SL_PLACED_KIND_FROM_FILE) && p->direct == 1 && p->volume_fog == 0);
    CHECK(p->latitude == -45.0f && p->longitude == 90.0f && p->bake_type == 3672686866u && p->random_hash == 78 && same(p->position, 3, -4.0, 5.5, 6.0));
    CHECK(p->group_hash == 11 && str_is(p->search_hash, ""));
    CHECK(p->light.found && str_is(p->light.name, "SpotB") && p->light.intensity == 150.0f && p->light.outer_angle == 30.0f);   /* (its own) */
    CHECK(p->light.inner_angle == 10.0f && p->light.color_temperature == 5000.0f && p->light.source_radius == 0.5f);   /* ($parent's, a whole number as a float) */
    CHECK(p->light.attenuation_distance == 3.0f && same(p->light.color, 4, 1.0, 1.0, 1.0, 1.0));   /* (an alpha left out is 1) */
    CHECK(p->light.has == (SL_HAS_COLOR | SL_HAS_TEMPERATURE | SL_HAS_USE_TEMPERATURE | SL_HAS_INTENSITY | SL_HAS_INNER | SL_HAS_OUTER | SL_HAS_RADIUS | SL_HAS_ATTENUATION));
    p = placed("GroupA", "L_inferred");
    CHECK(p && p->kind == SL_POINT && p->flags == 0 && p->settings_present == 1 && str_is(p->light.name, "PointB"));
    CHECK(p->light.has == (SL_HAS_INTENSITY | SL_HAS_FLICKER | SL_HAS_FLICKER_SPEED | SL_HAS_FLICKER_RATE) && p->light.flicker == 1);
    CHECK(p->light.flicker_speed == 0.25f && p->light.flicker_rate == 0.125f && p->light.intensity == 3.0f && !(p->light.has & SL_HAS_COLOR));
    p = placed("GroupA", "L_none");
    CHECK(p && p->kind == 0 && p->settings_present == 0 && !p->light.found && str_is(p->light.file, "") && p->light.has == 0 && same(p->position, 3, 7.0, 8.0, 9.0));
    p = placed("GroupA", "L_amp");
    CHECK(p && p->kind == SL_AMPLIFIER && p->settings_present == 4 && p->light.found && str_is(p->light.name, "AmpS"));
    CHECK(p->light.amplify_coef == 2.5f && same(p->light.scale, 3, 1.0, 2.0, 3.0) && same(p->light.rot, 3, 0.0, 0.5, 0.0));
    CHECK(same(p->light.start_dist, 3, 0.25, 0.25, 0.25) && same(p->light.end_dist, 3, 4.0, 5.0, 6.0) && (p->light.has & SL_HAS_END_DIST));   /* (EndShangeDist) */
    p = placed("GroupA", "L_missing");
    CHECK(p && p->kind == SL_POINT && p->settings_present == 1 && !p->light.found && p->light.has == 0 &&
          str_is(p->light.file, "System/GameGraphics/LocationalLightPointSetting/Nope.game__gfx__LocationalLightPointSetting.bgyml"));
    p = placed("GroupA", "L_parent");   /* (a light only the parent has, in a group both have: the child's group values) */
    CHECK(p && p->kind == SL_SPOT && p->group_hash == 11 && p->group_offset == 1 && same(p->position, 3, 10.0, 20.0, 30.0) && p->latitude == 10.0f);
    CHECK(!(p->flags & SL_PLACED_LATLON) && str_is(p->light.name, "SpotBase"));   /* (a latitude without a longitude is none) */
    p = placed("GroupB", "\xe3\x83\xa9\xe3\x83\xb3\xe3\x83\x97");
    CHECK(p && p->kind == SL_SPOT && p->flags == SL_PLACED_LATLON && p->settings_present == 2 && p->latitude == 30.0f && p->longitude == -60.0f && p->group_hash == 12 && p->group_offset == 0);
    p = placed("GroupP", "L_only_parent");
    CHECK(p && p->kind == 0 && p->settings_present == 0 && p->group_hash == 13 && same(p->position, 3, 0.5, 0.5, 0.5));
    float d[3];
    sl_direction(0, 0, d);
    CHECK(fabsf(d[0]) < 1e-6f && fabsf(d[1]) < 1e-6f && fabsf(d[2] - 1) < 1e-6f);
    sl_direction(-90, 33, d);
    CHECK(fabsf(d[0]) < 1e-6f && fabsf(d[1] + 1) < 1e-6f && fabsf(d[2]) < 1e-6f);
    sl_direction(0, 90, d);
    CHECK(fabsf(d[0] - 1) < 1e-6f && fabsf(d[2]) < 1e-6f);

    /* 2. the lights rigged to objects */
    CHECK(c.rig_entries == 5 && c.rig_main == 4 && sl_rig_count() == 5 && !sl_rig(5) && c.rig_unresolved == 1 && c.rig_actor_found == 3);
    const SlRig *r = sl_rig(0);
    CHECK(r->key_kind == SL_RIG_ACTOR && str_is(r->actor, "Actor_Lamp") && r->instance_id == 0 && str_is(r->bone, "Bone_A") && r->bone_exact == 1);
    CHECK(r->list == 0 && str_is(r->group_file, "System/GameGraphics/LocationalLightRigGroupSetting/G1.game__gfx__LocationalLightRigGroupSetting.bgyml"));
    CHECK(r->kind == SL_SPOT && r->refine_type == 2517686024u && r->has_exclusive_bind == 1 && r->exclusive_bind == 1 && str_is(r->fmdb, ""));
    CHECK(r->has_slot[0] == 0 && r->has_slot[1] == 1 && r->has_slot[2] == 0 && r->rig_hash[0] == 1002 && r->rig_hash[1] == 1001 && r->rig_hash[2] == 0);
    CHECK(!r->slot[0].found && r->slot[1].found && r->scene_objects == 3);
    const SlLight *s = &r->slot[1];
    CHECK(str_is(s->name, "RigSpotA") && s->intensity == 20.0f && same(s->color, 4, 1.0, 0.5, 0.25, 1.0) && s->color_temperature == 3000.0f);   /* (the child's intensity, the parent's rest) */
    CHECK(same(s->position_offset, 3, 0.0, 4.0, 0.0) && s->latitude == -35.5f && s->longitude == 0.5f && s->outer_angle == 35.0f && s->inner_angle == 5.0f);
    CHECK(s->attenuation_distance == 1.0f && s->source_radius == 0.25f && s->enable == 1 && s->volume_fog == 1 && s->use_time_table == 1 && s->flicker == 1);
    CHECK(s->flicker_speed == 0.125f && s->flicker_rate == 0.0625f && s->use_temperature == 1 && s->enable_exposure == 0);
    CHECK(s->has == (SL_HAS_COLOR | SL_HAS_TEMPERATURE | SL_HAS_USE_TEMPERATURE | SL_HAS_INTENSITY | SL_HAS_EXPOSURE | SL_HAS_FLICKER | SL_HAS_FLICKER_SPEED |
          SL_HAS_FLICKER_RATE | SL_HAS_INNER | SL_HAS_OUTER | SL_HAS_RADIUS | SL_HAS_ATTENUATION | SL_HAS_OFFSET | SL_HAS_LATLON | SL_HAS_ENABLE | SL_HAS_VOLUME_FOG | SL_HAS_TIME_TABLE));
    r = sl_rig(1);
    CHECK(r->key_kind == SL_RIG_INSTANCE && r->instance_id == 2 && str_is(r->actor, "") && str_is(r->bone, "pre") && r->bone_exact == 0 && r->kind == SL_AMPLIFIER);
    CHECK(r->has_slot[2] == 1 && r->rig_hash[2] == 1003 && r->slot[2].found && str_is(r->slot[2].name, "RigAmp") && r->scene_objects == 1 && r->has_exclusive_bind == 0);
    CHECK(r->slot[2].amplify_coef == 1.5f && same(r->slot[2].position_offset, 3, 0.0, 0.5, 0.0) && same(r->slot[2].scale, 3, 2.0, 2.0, 2.0));
    CHECK(same(r->slot[2].rot, 3, 0.0, 0.0, 0.25) && same(r->slot[2].start_dist, 3, 0.5, 0.5, 0.5) && same(r->slot[2].end_dist, 3, 1.0, 1.0, 1.0));   /* (EndChangeDist) */
    CHECK(r->slot[2].flicker == 1 && r->slot[2].flicker_speed == 0.5f && r->slot[2].flicker_rate == 0.75f);
    r = sl_rig(2);   /* (an Actor and an InstanceID: RefineType says which) */
    CHECK(r->key_kind == SL_RIG_INSTANCE && r->instance_id == 0x40 && str_is(r->actor, "Actor_Lamp") && str_is(r->fmdb, "ModelX") && r->kind == SL_POINT);
    CHECK(r->slot[0].found && str_is(r->slot[0].name, "RigPointA") && r->slot[0].intensity == 2.5f && same(r->slot[0].position_offset, 3, 1.0, -2.0, 3.0));
    CHECK(r->scene_objects == 1 && r->has_exclusive_bind == 1 && r->exclusive_bind == 0);
    r = sl_rig(3);
    CHECK(r->key_kind == SL_RIG_ACTOR && str_is(r->actor, "Actor_Plain") && r->kind == 0 && !r->has_slot[0] && !r->has_slot[1] && !r->has_slot[2] && r->scene_objects == 1);
    r = sl_rig(4);   /* (the UI list) */
    CHECK(r->list == 1 && r->key_kind == SL_RIG_NONE && str_is(r->bone, "UI_bone") && r->has_slot[1] == 1 && !r->slot[1].found && r->rig_hash[1] == 2001 && r->scene_objects == 0);
    size_t idx[8];
    CHECK(sl_rig_for_object(1, idx, 8) == 1 && idx[0] == 0);       /* (an Actor_Lamp) */
    CHECK(sl_rig_for_object(0x50, idx, 8) == 1 && idx[0] == 0);
    CHECK(sl_rig_for_object(2, idx, 8) == 2 && idx[0] == 1 && idx[1] == 3);   /* (an Actor_Plain: the instance entry and the actor's) */
    CHECK(sl_rig_for_object(0x40, idx, 8) == 1 && idx[0] == 2);    /* (an Actor_Door: the entry of its hash) */
    CHECK(sl_rig_for_object(2, idx, 1) == 2 && idx[0] == 1);       /* (the count is all, the indices at most cap) */
    CHECK(sl_rig_for_object(0x99, idx, 8) == 0 && sl_rig_for_object(0x31, NULL, 0) == 0);
    CHECK(str_is(sl_object_time_key(0x40), "TableA") && str_is(sl_object_time_key(0x50), "TableB") && str_is(sl_object_time_key(1), ""));
    CHECK(c.time_tables == 2 && sl_light_time_table_count() == 2 && !sl_light_time_table(2));
    const SlLightTimeTable *lt = sl_light_time_table(0);
    CHECK(str_is(lt->name, "TableA") && lt->count == 2 && lt->entries[0].hour == 8 && lt->entries[0].intensity == 2000.0f && str_is(lt->entries[0].entry_name, "Morning"));
    CHECK(same(lt->entries[0].color, 4, 1.0, 0.5, 0.25, 1.0) && lt->entries[1].hour == 20 && same(lt->entries[1].color, 4, 0.25, 0.25, 1.0, 1.0));
    CHECK(str_is(sl_light_time_table(1)->name, "TableB") && sl_light_time_table(1)->count == 0);

    /* 3. the environment */
    const SlEnv *e = sl_env();
    CHECK(str_is(e->env_set, "EnvTest") && str_is(e->world, "Work/WorldMgr/WorldParam/TestWorld.game__wm__WorldParam.gyml"));
    CHECK(e->env_set_params.found && e->env_set_params.count == 2 && str_is(e->env_set_params.name, "EnvTest"));   /* (the child's Name; EnvObj is an array, no value) */
    STRV(&e->env_set_params, "Sky", "Work/agl/SkyParam/X.agl__SkyParam.gyml");
    CHECK(c.env_lights == 2 && e->light_count == 2 && e->env_objects_skipped == 1);   /* (the projector is none; the light named twice is once) */
    const SlEnvLight *l = &e->lights[0];
    CHECK(l->kind == SL_ENV_DIRECTIONAL && str_is(l->params.name, "dir_main") && str_is(l->params.file, "agl/DirectionalLightParam/dir_main.agl__DirectionalLightParam.bgyml"));
    VEC3V(&l->params, "Direction", -0.5, -0.5, -0.5);
    COLORV(&l->params, "DiffuseColor", 1.5, 0.75, 0.5, 1.0);
    COLORV(&l->params, "BacksideColor", 0.0, 0.0, 0.0, 1.0);
    NUM(&l->params, "Intensity", 40.0);
    BOOLV(&l->params, "Enable", 1);
    BOOLV(&l->params, "ViewCoordinate", 0);
    STRV(&l->params, "Group", "main_env");
    l = &e->lights[1];
    CHECK(l->kind == SL_ENV_HEMISPHERE && str_is(l->params.name, "hemi"));
    COLORV(&l->params, "SkyColor", 0.25, 0.5, 1.0, 1.0);
    COLORV(&l->params, "GroundColor", 0.5, 0.25, 0.125, 1.0);
    VEC3V(&l->params, "Direction", 0.0, 1.0, 0.0);
    NUM(&l->params, "Intensity", 0.5);
    CHECK(!sl_param(&l->params, "DiffuseColor") && !sl_param(&l->params, "$parent"));

    CHECK(e->world_params.found && e->world_params.count == 14 && str_is(e->world_params.name, "world child"));
    NUM(&e->world_params, "MainLightAzimuth", 123.5);   /* (the child's) */
    NUM(&e->world_params, "MainLightElevation", 55.0);
    BOOLV(&e->world_params, "IsSolarMotion", 0);
    NUM(&e->world_params, "SunriseHoure", 4);
    NUM(&e->world_params, "SunsetHoure", 18);
    VEC3V(&e->world_params, "VolumeFogNoiseParams.Noise1Velocity", 0.0, -0.5, 0.0);
    NUM(&e->world_params, "VolumeFogNoiseParams.Noise2Strength", 0.5);
    STRV(&e->world_params, "WeatherData.WeatherFileName", "Work/WorldMgr/ResWeatherInfluenceParam/Cloudy.game__wm__ResWeatherInfluenceParam.gyml");
    CHECK(c.slots == 7 && e->slot_count == 7 && c.palettes == 3 && e->palette_count == 3 && c.tables == 2 && e->table_count == 2);
    static const struct { int slot; const char *cond; int index; } want[7] = {
        {SL_SLOT_DEFAULT, NULL, 0}, {SL_SLOT_INDOOR, NULL, 1}, {SL_SLOT_AREA, NULL, -1}, {SL_SLOT_BLUESKY, NULL, 0}, {SL_SLOT_CLOUDY, NULL, 0},
        {SL_SLOT_BLUESKY, "FlagX", 1}, {SL_SLOT_CLOUDY, "FlagX", 1}};
    for (int i = 0; i < 7; i++)
        CHECK(e->slots[i].slot == want[i].slot && e->slots[i].index == want[i].index && (want[i].cond ? str_is(e->slots[i].condition, want[i].cond) : !e->slots[i].condition));
    CHECK(str_is(e->slots[0].file, "Work/WorldMgr/ResEnvPalette/PalDay.game__wm__ResEnvPalette.gyml") && str_is(e->slots[2].file, "Work/WorldMgr/ResEnvPaletteAreaUnique/AreaGone.game__wm__ResEnvPaletteAreaUnique.gyml"));

    const SlPalette *pal = &e->palettes[0];
    CHECK(pal->kind == SL_PAL_ENV && str_is(pal->params.name, "Day") && pal->params.found);
    NUM(&pal->params, "ExposureValue", 10.0);   /* (the child's, not the parent's 99) */
    NUM(&pal->params, "VolumeFogParams1.NearDensity", 3.0);   /* (a dictionary merges: the child's value, the parent's FarDensity) */
    NUM(&pal->params, "VolumeFogParams1.FarDensity", 5.0);
    COLORV(&pal->params, "VolumeFogParams1.MieColor", 0.8, 0.5, 0.25, 1.0);
    SlPaletteSummary ps;
    sl_palette_summary(&pal->params, &ps);
    CHECK(ps.has == 0xffffu);
    CHECK(ps.ambient_intensity == 2.0f && same(ps.hemi_top, 4, 1.0, 1.0, 1.0, 1.0) && same(ps.hemi_bottom, 4, 0.25, 0.25, 0.25, 1.0) && ps.hemi_intensity == 10.0f);
    CHECK(same(ps.sun_color, 4, 0.75, 0.5, 1.0, 1.0) && ps.sun_intensity == 2000.0f && same(ps.fog_color, 4, 0.5, 0.5, 0.5, 0.0) && ps.fog_start == -5.0f && ps.fog_end == 600.0f);
    CHECK(ps.exposure == 10.0f && ps.bloom_intensity == 0.125f && ps.bloom_threshold == 1.0f && same(ps.bg_dif_color, 4, 1.0, 0.75, 0.5, 1.0));
    CHECK(ps.bg_dif_intensity == 4000.0f && ps.bg_dif_temperature == 4500.0f && ps.white_balance_temperature == 7000.0f);
    pal = &e->palettes[1];
    CHECK(pal->kind == SL_PAL_FIXED && str_is(pal->params.name, "Fixed"));
    BOOLV(&pal->params, "IsOverwriteBloom", 1);
    sl_palette_summary(&pal->params, &ps);
    CHECK(ps.has == (SL_PS_EXPOSURE | SL_PS_BLOOM_INTENSITY) && ps.exposure == 7.0f && ps.bloom_intensity == 0.0625f);
    pal = &e->palettes[2];
    CHECK(pal->kind == SL_PAL_ENV && str_is(pal->params.name, "Night"));
    sl_palette_summary(&pal->params, &ps);
    CHECK(ps.has == (SL_PS_AMBIENT | SL_PS_EXPOSURE) && ps.ambient_intensity == 0.25f && ps.exposure == 8.0f);

    const SlTimeTable *t = &e->tables[0];
    CHECK(str_is(t->params.name, "Day table") && t->params.count == 4 && t->entry_count == 3);   /* (the child's array replaces the parent's) */
    NUM(&t->params, "MainLight_Azimuth", 10.5);
    NUM(&t->params, "MainLight_Elevation", 45.0);
    BOOLV(&t->params, "IsForceMainLight", 1);
    const SlTimeEntry *te = &t->entries[0];
    CHECK(str_is(te->name, "Sunrise") && te->hour == 5 && te->minute == 30 && te->has_minute && te->blend_time == 30.0f && te->has_curve && str_is(te->curve_type, "Hermit"));
    CHECK(te->curve_max_x == 1.0f && same(te->curve_data, 4, 0.0, 0.0, 1.0, 3.5) && te->is_blend_curve == 1 && te->palette == 0);
    CHECK(str_is(te->palette_file, "Work/WorldMgr/ResEnvPalette/PalDay.game__wm__ResEnvPalette.gyml"));
    te = &t->entries[1];
    CHECK(str_is(te->name, "Noon") && te->hour == 12 && !te->has_minute && te->blend_time == 15.0f && !te->has_curve && str_is(te->curve_type, "") && te->is_blend_curve == 0 && te->palette == 2);
    te = &t->entries[2];
    CHECK(str_is(te->name, "Dusk") && te->hour == 19 && te->palette == -1 && str_is(te->palette_file, "Work/WorldMgr/ResEnvPalette/PalGone.game__wm__ResEnvPalette.gyml"));
    CHECK(str_is(e->tables[1].params.name, "Cond") && e->tables[1].entry_count == 1 && e->tables[1].entries[0].palette == 2 && e->tables[1].entries[0].hour == 0);

    /* 4. the fog volumes */
    CHECK(c.fog_volumes == 3 && sl_fog_count() == 3 && !sl_fog(3) && c.fog_unresolved == 2);
    const SlFogVolume *f = sl_fog(0);
    CHECK(f->hash == 0x30 && f->list == 0 && f->has == 7 && same(f->translate, 3, 1.0, 2.0, 3.0) && same(f->rotate, 3, 0.0, 0.5, 0.0) && same(f->scale, 3, 4.0, 5.0, 6.0));
    CHECK(str_is(f->fog_params, "FogA") && f->params && f->params->found && f->params->count == 11 && str_is(f->params->name, "FogBaseName"));
    NUM(f->params, "Fog1Params.NearDensity", 2.0);   /* (the child's, not the parent's 99) */
    NUM(f->params, "Fog1Params.FarDensity", 8.0);
    COLORV(f->params, "Fog1Params.MieScatterRate", 1.0, 0.5, 0.25, 1.0);
    BOOLV(f->params, "Fog1Params.EnableHeightDecreasingDensity", 1);
    VEC3V(f->params, "NoiseParams.Noise1Scale", 1.0, 2.0, 3.0);
    NUM(f->params, "NoiseParams.Noise1Strength", 0.5);
    NUM(f->params, "MainLightScale", 0.5);
    BOOLV(f->params, "EnableFog1", 1);
    STRV(f->params, "UseThis", "text");
    const SlValue *shape = V(f->params, "ShapeType", SL_V_NUMBER);
    CHECK(shape && shape->u == 12345 && shape->v[0] == 12345.0f);
    f = sl_fog(1);
    CHECK(f->hash == 0x31 && f->list == 1 && f->has == 4 && same(f->scale, 3, 7.0, 8.0, 9.0) && str_is(f->fog_params, "FogGone") && !f->params);
    f = sl_fog(2);
    CHECK(f->hash == 0x32 && f->has == 0 && same(f->scale, 3, 1.0, 1.0, 1.0) && same(f->translate, 3, 0.0, 0.0, 0.0) && str_is(f->fog_params, "") && !f->params);

    /* 5. the baked light list */
    CHECK(c.baked[0] == 2 && c.baked[1] == 1 && c.baked[2] == 2 && sl_baked_count(SL_BAKED_POINT) == 2 && sl_baked_count(SL_BAKED_SPOT) == 1 &&
          sl_baked_count(SL_BAKED_RECT) == 2 && sl_baked_count(3) == 0 && sl_baked_count(-1) == 0 && !sl_baked(SL_BAKED_POINT, 2) && !sl_baked(3, 0));
    const SlBaked *b = sl_baked(SL_BAKED_POINT, 0);
    CHECK(b->kind == SL_BAKED_POINT && b->n == 7 && same(b->raw, 7, 1.0, 2.0, 3.0, 100.0, 50.0, -2.0, 0.25));
    SlBakedReading br;
    sl_baked_reading(b, &br);
    CHECK(br.kind == SL_BAKED_POINT && same(br.position, 3, 1.0, 2.0, 3.0) && same(br.color, 3, 100.0, 50.0, -2.0) && br.radius == 0.25f && same(br.direction, 3, 0.0, 0.0, 0.0));
    b = sl_baked(SL_BAKED_SPOT, 0);
    CHECK(b->n == 13 && b->raw[12] == 0.125f && b->raw[11] == 1.0f);
    sl_baked_reading(b, &br);
    CHECK(same(br.position, 3, 7.0, 8.0, 9.0) && same(br.direction, 3, 0.0, -1.0, 0.0) && same(br.color, 3, 10.0, 20.0, 30.0) && br.inner_angle == 5.0f && br.outer_angle == 40.0f && br.radius == 0.125f);
    b = sl_baked(SL_BAKED_RECT, 0);
    CHECK(b->n == 15 && b->raw[14] == 0.5f);
    sl_baked_reading(b, &br);
    CHECK(same(br.position, 3, 1.5, 2.5, 3.5) && same(br.axis_u, 3, 1.0, 0.0, 0.0) && same(br.axis_v, 3, 0.0, 1.0, 0.0) && same(br.direction, 3, 0.0, 0.0, 1.0));
    CHECK(same(br.color, 3, 0.5, 0.25, 0.125) && same(br.extent, 2, 2.0, 3.0) && br.weight == 0.5f);
    sl_baked_reading(sl_baked(SL_BAKED_RECT, 1), &br);
    CHECK(same(br.axis_u, 3, 0.0, 0.0, 1.0) && same(br.axis_v, 3, 1.0, 0.0, 0.0) && same(br.direction, 3, 0.0, 1.0, 0.0) && br.extent[0] == 0.0625f && br.weight == 1.0f);

    /* (a table is replaced by the next load, and gone with sl_free) */
    CHECK(sl_load("TestScene_Adult", &c, why, sizeof why) && sl_placed_count() == 9);
    sl_free();
    CHECK(sl_placed_count() == 0 && sl_rig_count() == 0 && sl_fog_count() == 0 && !sl_placed(0) && !sl_rig(0) && !sl_fog(0) && !sl_baked(0, 0) && !sl_scene()[0]);
    CHECK(sl_env()->light_count == 0 && sl_env()->palette_count == 0 && sl_light_time_table_count() == 0 && !sl_light_time_table(0));
    sl_free();
    banc_free();
    CHECK(!sl_load("TestScene_Adult", &c, why, sizeof why));   /* (banc holds none) */
}

/* a number that changes when anything the reader gives changes */
static unsigned long long signature(const SlCounts *c) {
    unsigned long long h = 1469598103934665603ull;
    const unsigned char *p = (const unsigned char *)c;
    for (size_t i = 0; i < sizeof *c; i++) h = (h ^ p[i]) * 1099511628211ull;
    const SlEnv *e = sl_env();
    const size_t parts[] = {sl_placed_count(), sl_rig_count(), sl_fog_count(), sl_baked_count(0), sl_baked_count(1), sl_baked_count(2), e->light_count,
                            e->palette_count, e->table_count, e->slot_count, e->world_params.count, e->env_set_params.count, sl_light_time_table_count()};
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) h = (h ^ parts[i]) * 1099511628211ull;
    for (size_t i = 0; i < sl_placed_count(); i++) h = (h ^ (unsigned)sl_placed(i)->light.found ^ sl_placed(i)->kind << 8 ^ sl_placed(i)->light.has << 12) * 1099511628211ull;
    for (size_t i = 0; i < sl_rig_count(); i++) h = (h ^ (unsigned)sl_rig(i)->slot[0].found ^ sl_rig(i)->slot[1].found << 1 ^ sl_rig(i)->slot[2].found << 2) * 1099511628211ull;
    for (size_t i = 0; i < e->palette_count; i++) h = (h ^ e->palettes[i].params.count) * 1099511628211ull;
    for (size_t i = 0; i < e->table_count; i++) h = (h ^ e->tables[i].entry_count) * 1099511628211ull;
    return h;
}

static void sane_params(const SlParams *p) {
    CHECK(p->file && p->name && (p->count == 0 || p->values));
    for (size_t i = 0; i < p->count; i++) {
        const SlValue *v = &p->values[i];
        CHECK(v->key && v->key[0] && v->str && v->kind >= SL_V_BOOL && v->kind <= SL_V_STRING && strlen(v->key) < 400);
    }
}

static void sane_light(const SlLight *l) { CHECK(l->file && l->name && (l->found || l->has == 0)); }

/* every pointer of the table points at a string or an element that is there */
static void walk(const SlCounts *c) {
    CHECK(c->placed == (int)sl_placed_count() && c->rig_entries == (int)sl_rig_count() && c->fog_volumes == (int)sl_fog_count());
    for (size_t i = 0; i < sl_placed_count(); i++) {
        const SlPlacedLight *p = sl_placed(i);
        CHECK(p && p->group && p->name && p->search_hash && p->kind <= 3 && p->settings_present <= 7);
        sane_light(&p->light);
    }
    for (size_t i = 0; i < sl_rig_count(); i++) {
        const SlRig *r = sl_rig(i);
        CHECK(r && r->actor && r->fmdb && r->bone && r->group_file && r->key_kind <= SL_RIG_INSTANCE && r->kind <= 3 && r->scene_objects >= 0);
        for (int k = 0; k < 3; k++) sane_light(&r->slot[k]);
        size_t idx[4];
        (void)sl_rig_for_object(1, idx, 4);
    }
    const SlEnv *e = sl_env();
    CHECK(e->env_set && e->world);
    sane_params(&e->env_set_params);
    sane_params(&e->world_params);
    for (size_t i = 0; i < e->light_count; i++) {
        CHECK(e->lights[i].kind >= 1 && e->lights[i].kind <= 2);
        sane_params(&e->lights[i].params);
    }
    for (size_t i = 0; i < e->palette_count; i++) {
        SlPaletteSummary ps;
        CHECK(e->palettes[i].kind >= 1 && e->palettes[i].kind <= 3);
        sane_params(&e->palettes[i].params);
        sl_palette_summary(&e->palettes[i].params, &ps);
    }
    for (size_t i = 0; i < e->table_count; i++) {
        sane_params(&e->tables[i].params);
        for (size_t j = 0; j < e->tables[i].entry_count; j++) {
            const SlTimeEntry *te = &e->tables[i].entries[j];
            CHECK(te->name && te->curve_type && te->palette_file && te->palette >= -1 && te->palette < (int)e->palette_count);
        }
    }
    for (size_t i = 0; i < e->slot_count; i++) {
        const SlSlot *s = &e->slots[i];
        CHECK(s->file && s->slot >= 1 && s->slot <= 5 && s->index >= -1 && s->index < (int)(s->slot >= SL_SLOT_BLUESKY ? e->table_count : e->palette_count));
    }
    for (size_t i = 0; i < sl_fog_count(); i++) {
        CHECK(sl_fog(i)->fog_params);
        if (sl_fog(i)->params) sane_params(sl_fog(i)->params);
    }
    for (int k = 0; k < 3; k++)
        for (size_t i = 0; i < sl_baked_count(k); i++) {
            SlBakedReading br;
            CHECK(sl_baked(k, i)->kind == k);
            sl_baked_reading(sl_baked(k, i), &br);
        }
    for (size_t i = 0; i < sl_light_time_table_count(); i++) {
        const SlLightTimeTable *t = sl_light_time_table(i);
        CHECK(t->name && (t->count == 0 || t->entries));
        for (size_t j = 0; j < t->count; j++) CHECK(t->entries[j].entry_name && t->entries[j].name);
    }
    CHECK(sl_object_time_key(0x40) != NULL);
}

/* each file in cutdir (0 ... count - 1) in place of the RomFS file rel, and the scene loaded: a table that holds together */
static void cut(const char *dir, const char *rel, const char *cutdir, int count) {
    char path[1024], src[1024];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    FILE *f = fopen(path, "rb");
    if (!f) { CHECK(0); return; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *orig = malloc((size_t)n), *buf = malloc(1 << 20);
    CHECK(fread(orig, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    BancCounts bc;
    char why[160];
    CHECK(banc_load("TestScene_Adult", &bc, why, sizeof why));
    SlCounts c;
    CHECK(sl_load("TestScene_Adult", &c, why, sizeof why));
    const unsigned long long whole = signature(&c);
    int loaded = 0, changed = 0;
    for (int k = 0; k < count; k++) {
        snprintf(src, sizeof src, "%s/%d", cutdir, k);
        f = fopen(src, "rb");
        const size_t m = f ? fread(buf, 1, 1 << 20, f) : 0;
        if (f) fclose(f);
        f = fopen(path, "wb");
        fwrite(buf, 1, m, f);
        fclose(f);
        if (sl_load("TestScene_Adult", &c, why, sizeof why)) {
            loaded++;
            changed += signature(&c) != whole;
            walk(&c);
        } else {
            CHECK(0);
        }
    }
    f = fopen(path, "wb");
    fwrite(orig, 1, (size_t)n, f);
    fclose(f);
    free(orig), free(buf);
    sl_free();
    banc_free();
    printf("cut %s: %d loaded, %d changed\n", rel, loaded, changed);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    hos_romfs_dir = argv[1], mod_file = argv[2];
    if (argc == 3) full();
    else cut(argv[1], argv[3], argv[4], atoi(argv[5]));
    if (!failed) puts("ok");
    return failed;
}
"""


def check_source():
    """the enumeration constants in the source are the hashes of their names, and the new file is where the build and the checks look"""
    src = (HOST / "oot_scene_light.c").read_text(encoding="utf-8")
    for const, name in (("H_POINT", "Point"), ("H_SPOT", "Spot"), ("H_AMPLIFIER", "Amplifier"), ("H_ACTOR", "Actor"), ("H_INSTANCE_ID", "InstanceID")):
        m = re.search(r"^#define %s (\d+)u\b" % const, src, re.M)
        if not m or int(m.group(1)) != murmur3(name):
            raise SystemExit("host/oot_scene_light.c: %s is not the MurmurHash3 of \"%s\" (%d)" % (const, name, murmur3(name)))
    if murmur3("Spot") != 1420666488:   # (the value the game's files hold: the hash function itself)
        raise SystemExit("the MurmurHash3 of this test is not the game's")
    for f in ("oot_scene_light.h", "oot_scene_light.c", "oot_scene_light_baked.c", "oot_scene_light_baked.h", "oot_banc.c", "oot_byml.c", "oot_romfs.c"):
        if not (HOST / f).is_file():
            raise SystemExit("host/%s is gone" % f)
    for f in ("oot_scene_light.c", "oot_scene_light_baked.c"):
        text = (HOST / f).read_text(encoding="utf-8")
        if "ZSTD_freeDDict" not in text or '#include "zstd.h"' in text:
            raise SystemExit("host/%s: it declares the one zstd function it frees with itself and includes no zstd.h (nx2/build.py's ZSTD_HOST)" % f)


def compile_harness(cc, tmp, src, exe):
    sources = [str(HOST / f) for f in ("oot_scene_light.c", "oot_scene_light_baked.c", "oot_banc.c", "oot_byml.c", "oot_romfs.c", "oot_heart_containers.c")]
    zstd = [str(tb.ZSTD / f) for f in tb.ZSTD_FILES]
    base = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-DHEART_CONTAINERS_NO_GAME", "-I", str(HOST), "-I", str(tb.ZSTD), str(src)] + sources
    libs = [] if os.name == "nt" else ["-lm"]
    extra = {"creationflags": subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS} if os.name == "nt" else {}
    objs = []
    for z in zstd:   # (zstd compiled apart, as nx2/build.py does, without the warnings of the vendored code)
        o = tmp / (Path(z).stem + ".o")
        r = subprocess.run([cc, "-c", "-O1", "-w", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I", str(tb.ZSTD), z, "-o", str(o)], **extra)
        if r.returncode:
            raise SystemExit("zstd did not compile")
        objs.append(str(o))
    build = subprocess.run(base[:1] + ["-fsanitize=address", "-g"] + base[1:] + objs + libs + ["-o", str(exe)], capture_output=True, **extra)
    if build.returncode:   # (no sanitizer on this compiler: the plain build)
        build = subprocess.run(base + objs + libs + ["-o", str(exe)], capture_output=True, text=True, **extra)
        if build.returncode:
            print(build.stderr)
            raise SystemExit("the host did not compile: see the compiler's output above")
    return extra


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="scene-light-") as tmp:
        base = Path(tmp).resolve()
        src, exe = base / "scene_light_test.c", base / ("scene_light_test.exe" if os.name == "nt" else "scene_light_test")
        src.write_text(HARNESS, encoding="utf-8")
        extra = compile_harness(a.cc, base, src, exe)

        def run(*args):
            r = subprocess.run([str(exe)] + [str(x) for x in args], capture_output=True, text=True, **extra)
            print(r.stderr, end="")
            if r.returncode or not r.stdout.strip().endswith("ok"):
                raise SystemExit("the scene light check failed (%s)" % " ".join(str(x) for x in args[2:]))
            return r.stdout
        cut_runs = 0
        for be in (False, True):
            rom = Rom(base, be)
            run(rom.dir, rom.mod)
            for i, (rel, content, dictionary) in enumerate(rom.inputs()):
                if be and rel == "Pack/ZsDic.pack.zs":   # (the same file in either byte order)
                    continue
                if be and rel.startswith("Bake/"):
                    continue
                out = base / ("cuts_%d_%d" % (be, i))
                count = rom.cuts(rel, content, dictionary, out)
                text = run(rom.dir, rom.mod, rel, out, count)
                changed = int(text.split("loaded, ")[1].split(" changed")[0])
                if changed == 0:   # (a cut that changes nothing the reader gives would prove nothing)
                    raise SystemExit("%s cut at every length changed nothing of the table" % rel)
                cut_runs += count
                shutil.rmtree(out)
    print("PASS: a scene's placed lights, rig lights, environment (set lights, world slots, palettes with $parent, time tables), fog volumes and "
          "baked light list are read from either byte order (mods first, merged parents, the right dictionaries), and %d cut inputs leave a table "
          "that holds together" % cut_runs)


if __name__ == "__main__":
    main()
