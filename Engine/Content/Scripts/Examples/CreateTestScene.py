"""Create a small scripting test scene in the current writable Level.

Right-click this file in the Content Browser and choose Run Python Script.
Undo/Redo restores the whole example as one history entry. Geometry assets are
not loaded; this example exercises Actor creation, lighting and property edits.
"""

import durin


def create_test_scene():
    actors = durin.get_editor_subsystem(durin.types.Durin.DEditorActorSubsystem)
    level = actors.GetEditorLevel()
    if level is None:
        raise RuntimeError("Open a writable Level and stop Play before running this example.")

    # Internal object names can change after Undo while history retains old objects.
    # A persistent tag identifies this example independently of names and labels.
    marker = durin.FName("Durin.Examples.CreateTestScene")
    if any(marker in actor.get_editor_property("Tags")
           for actor in actors.GetAllLevelActors(level)):
        raise RuntimeError("The example is already present. Undo its creation or remove its Actors before running again.")

    def spawn(actor_type, name, position=(0.0, 0.0, 0.0)):
        pose = durin.types.Durin.FTransform()
        translation = pose.Translation
        translation.x, translation.y, translation.z = position
        pose.Translation = translation
        actor = actors.SpawnActor(level, actor_type, pose, Label=name)
        if actor is None:
            raise RuntimeError(f"Could not create {name}; check Level write access and Play state.")
        actor.set_editor_property("Tags", [marker])
        return actor

    def root(actor):
        return actors.GetActorInfo(level, actor).RootComponent

    with durin.ScopedEditorTransaction("Python: Create test scene"):
        spawn(durin.types.Durin.AActor, "Example_Origin")
        camera = spawn(durin.types.Durin.ACameraActor, "Example_Camera", (-8.0, 0.0, 3.0))
        sun = spawn(durin.types.Durin.ADirectionalLightActor, "Example_Sun", (0.0, 0.0, 6.0))
        spawn(durin.types.Durin.AProceduralSkyActor, "Example_Sky")
        fill = spawn(durin.types.Durin.APointLightActor, "Example_FillLight", (2.0, -2.0, 3.0))
        spawn(durin.types.Durin.APlayerStart, "Example_PlayerStart", (0.0, 0.0, 1.0))

        root(sun).set_editor_property("Intensity", 3.0)
        root(fill).set_editor_property("Intensity", 8.0)
        root(fill).set_editor_property("Range", 12.0)

        # Struct reads are detached copies; assign nested changes back explicitly.
        pose = root(camera).get_editor_property("RelativeTransform")
        position = pose.Translation
        position.z = 4.0
        pose.Translation = position
        root(camera).set_editor_property("RelativeTransform", pose)

    print("Created six Actors with Example_* labels. Ctrl+Z undoes the scene; Ctrl+Y restores it.")


create_test_scene()
