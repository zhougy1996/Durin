"""Build the Sandbox water demo in an empty writable Level with Water enabled."""

import math

import durin


def create_water_bodies_demo():
    types = durin.types.Durin
    actors = durin.get_editor_subsystem(types.DEditorActorSubsystem)
    level = actors.GetEditorLevel()
    if level is None or actors.GetAllLevelActors(level):
        raise RuntimeError("Open an empty writable Level before creating the water demo.")

    assets = durin.get_editor_subsystem(types.DAssetEditorSubsystem)

    def load(path):
        asset = assets.LoadAsset(path)
        if asset is None:
            raise RuntimeError(f"Could not load {path}.")
        return asset

    box = load("/Engine/Models/Box.Box")
    sky = load("/Engine/Renderer/DefaultStudioCube.DefaultStudioCube")
    ocean_waves = load("/Plugins/Water/Waves/CoastalSwell.CoastalSwell")
    lake_waves = load("/Plugins/Water/Waves/LakeRipples.LakeRipples")
    side = box.GetNormalizedSize()
    if not math.isfinite(side) or side <= 0:
        raise RuntimeError("The Engine Box mesh must have a positive finite normalized size.")

    def xy(x, y):
        return types.FVector2(x=x, y=y)

    def xyz(x, y, z):
        return types.FVector3(x=x, y=y, z=z)

    def spawn(actor_type, name, position=(0, 0, 0), scale=(1, 1, 1), pitch=0, yaw=0):
        pitch, yaw = (math.radians(angle) / 2 for angle in (pitch, yaw))
        sp, cp = math.sin(pitch), math.cos(pitch)
        sy, cy = math.sin(yaw), math.cos(yaw)
        transform = types.FTransform(
            Translation=xyz(*position), Scale3D=xyz(*scale),
            Rotation=types.FQuat(w=cp * cy, x=-sp * sy, y=sp * cy, z=cp * sy),
        )
        actor = actors.SpawnActor(level, actor_type, transform, Name=name, Label=name,
                                  NameMode=types.ESpawnActorNameMode.RequiredReturnNull)
        if actor is None:
            raise RuntimeError(f"Could not create {name}.")
        return actors.GetActorInfo(level, actor).RootComponent

    def add_box(name, center, dimensions):
        mesh = spawn(types.AStaticMeshActor, name, center, tuple(value / side for value in dimensions))
        mesh.set_editor_property("StaticMesh", box)

    with durin.ScopedEditorTransaction("Create Water Bodies Demo"):
        zone = spawn(types.AWaterZoneActor, "WaterZone")
        zone.set_editor_property("Settings", types.FWaterZoneSettings(TilesPerAxis=4, TileSize=16, CellsPerTile=16))

        ocean = spawn(types.AOceanActor, "Ocean", (16, 0, 0))
        ocean.set_editor_property("Extent", xy(32, 64))
        ocean.set_editor_property("WaveSource", ocean_waves)

        lake = spawn(types.ALakeActor, "Lake", (-18, 12, 0.55))
        lake.set_editor_property("Boundary", types.FWaterBoundary(Vertices=[
            xy(-9, -5), xy(-4, -8), xy(5, -7), xy(9, -2),
            xy(7, 5), xy(0, 8), xy(-8, 5),
        ]))
        lake.set_editor_property("WaveSource", lake_waves)

        river = spawn(types.ARiverActor, "River")
        river.set_editor_property("Priority", 1)
        river.set_editor_property("MouthBlendWidth", 3.0)
        river.set_editor_property("Points", [
            types.FWaterRiverPoint(Position=xyz(x, y, z), Width=width, Speed=speed)
            for x, y, z, width, speed in (
                (-29, -9, 1.8, 3.2, 1.6), (-19, -12, 1.15, 4.0, 1.4),
                (-8, -9, 0.45, 4.8, 1.1), (0, -9, 0.10, 5.4, 0.8),
                (3, -9, 0.04, 5.8, 0.45),
            )
        ])

        # Beds and dry ground frame the water bodies and give refraction scene color.
        add_box("SeaBed", (16, 0, -2.35), (32, 64, 0.7))
        add_box("ShoreShelf", (2.5, 0, -0.75), (5, 64, 0.5))
        add_box("InlandBed", (-16, 0, -0.85), (32, 64, 0.8))
        add_box("NorthBank", (-16, 25, -0.03), (32, 10, 1.55))
        add_box("SouthBank", (-16, -24, 0.12), (32, 15, 1.55))
        add_box("CoastalBluff", (-4.2, 8, -0.2), (7.5, 21, 1.45))
        add_box("LakeBank", (-29.25, 12, -0.08), (4.5, 15, 1.45))
        add_box("BetweenWaters", (-17, -0.2, -0.04), (17, 5.8, 1.5))
        add_box("LookoutPlatform", (-6.5, -4.1, 0.35), (4.4, 3.6, 0.4))

        spawn(types.APlayerStart, "PlayerStart", (-6.5, -4.1, 1.8), yaw=-25)
        spawn(types.ACameraActor, "RiverMouth", (-9, -4, 3.2), pitch=14, yaw=-25)
        spawn(types.ACameraActor, "CoastOverview", (-37, -2, 39), pitch=50)
        sun = spawn(types.ADirectionalLightActor, "Sun", (0, 0, 5), pitch=52, yaw=-30)
        sun.set_editor_property("Intensity", 3.0)
        studio = spawn(types.ASkyLightActor, "StudioSky")
        studio.set_editor_property("TextureCube", sky)


create_water_bodies_demo()
