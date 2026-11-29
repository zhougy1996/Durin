"""Create the single-layer water demo in an empty writable Level with Water enabled."""

import math

import durin


def create_water_demo():
    types = durin.types.Durin
    actors = durin.get_editor_subsystem(types.DEditorActorSubsystem)
    level = actors.GetEditorLevel()
    if level is None or actors.GetAllLevelActors(level):
        raise RuntimeError("Open an empty writable Level before creating the water demo.")

    assets = durin.get_editor_subsystem(types.DAssetEditorSubsystem)
    box = assets.LoadAsset("/Engine/Models/Box.Box")
    sky = assets.LoadAsset("/Engine/Renderer/DefaultStudioCube.DefaultStudioCube")
    if box is None or sky is None:
        raise RuntimeError("The water demo requires the Engine Box and DefaultStudioCube assets.")
    side = box.GetNormalizedSize()
    if not math.isfinite(side) or side <= 0:
        raise ValueError("The Box mesh must have a positive finite normalized size.")

    def spawn(actor_type, name, position=(0, 0, 0), scale=(1, 1, 1), pitch=0, yaw=0):
        half_pitch = math.radians(pitch) / 2
        half_yaw = math.radians(yaw) / 2
        sp, cp = math.sin(half_pitch), math.cos(half_pitch)
        sy, cy = math.sin(half_yaw), math.cos(half_yaw)
        pose = types.FTransform(
            Translation=types.FVector3(x=position[0], y=position[1], z=position[2]),
            Rotation=types.FQuat(w=cp * cy, x=-sp * sy, y=sp * cy, z=cp * sy),
            Scale3D=types.FVector3(x=scale[0], y=scale[1], z=scale[2]),
        )
        actor = actors.SpawnActor(level, actor_type, pose, Name=name, Label=name,
                                  NameMode=types.ESpawnActorNameMode.RequiredReturnNull)
        if actor is None:
            raise RuntimeError(f"Could not create {name}.")
        return actors.GetActorInfo(level, actor).RootComponent

    def add_box(name, center, dimensions):
        mesh = spawn(types.AStaticMeshActor, name, center, tuple(d / side for d in dimensions))
        mesh.set_editor_property("StaticMesh", box)

    with durin.ScopedEditorTransaction("Create single-layer water demo"):
        water = spawn(types.AWaterSurfaceActor, "Water")
        settings = water.get_editor_property("Settings")
        settings.Extent = types.FVector2(x=16, y=12)
        water.set_editor_property("Settings", settings)

        # Bed tops are 25, 100 and 200 cm below the still surface.
        width = settings.Extent.x / 3
        add_box("Bed025cm", (-width, 0, -0.4), (width, 12, 0.3))
        add_box("Bed100cm", (0, 0, -1.15), (width, 12, 0.3))
        add_box("Bed200cm", (width, 0, -2.15), (width, 12, 0.3))
        add_box("PierShallow", (-4, 2, 0.35), (0.65, 0.65, 1.5))
        add_box("PierDeep", (4, -2, -0.45), (0.75, 0.75, 3.3))
        add_box("ObservationDeck", (-10, 0, -0.15), (4, 5, 0.6))
        spawn(types.APlayerStart, "PlayerStart", (-10.5, 0, 1.5))
        spawn(types.ACameraActor, "WaterOverview", (-12, 0, 7), pitch=27)
        sun = spawn(types.ADirectionalLightActor, "Sun", (0, 0, 5), pitch=52, yaw=-30)
        sun.set_editor_property("Intensity", 3.0)
        studio = spawn(types.ASkyLightActor, "StudioSky")
        studio.set_editor_property("TextureCube", sky)


create_water_demo()
