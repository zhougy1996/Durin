#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"
#include "Viewport/TransformGizmoTypes.h"
#include "SceneView.h"

namespace Durin
{
	class DTransactor;
	class DEditorEngine;
}

namespace Durin::LevelEditor
{
	class FLevelEditorViewportClient;
	class ILevelEditor;
	struct FLevelEditorViewportInput;

	class ILevelViewportEditMode
	{
	public:
		virtual ~ILevelViewportEditMode() = default;
		virtual auto Enter(ILevelEditor&) -> void {}
		virtual auto Exit(ILevelEditor&, bool) -> void {}
		virtual auto Tick(ILevelEditor&, FLevelEditorViewportClient&, const FSceneView&, FLevelEditorViewportInput&, DTransactor*) -> bool = 0;
		virtual auto GetGizmoTargets(const ILevelEditor&) const -> FTransformGizmoTargetSet { return {}; }
		// Defers self-requested mode switches until Tick has returned to the manager.
		virtual auto ShouldExit() const -> bool { return false; }
	};

	struct FLevelViewportEditModeDescriptor
	{
		std::string Id;
		std::string DisplayName;
		int32 Priority = 0;
		std::function<bool(const ILevelEditor&)> CanActivate;
		std::function<std::unique_ptr<ILevelViewportEditMode>()> Factory;
	};

	struct FLevelViewportEditModeHandle
	{
		uint64 Id = 0;
		explicit operator bool() const { return Id != 0; }
	};

	// Stores immutable mode descriptors; live mode state belongs to a workspace manager.
	class FLevelViewportEditModeRegistry
	{
	public:
		DURINED_API static auto Get() -> FLevelViewportEditModeRegistry&;
		DURINED_API auto Register(
			FLevelViewportEditModeDescriptor Descriptor) -> FLevelViewportEditModeHandle;

		DURINED_API auto Unregister(FLevelViewportEditModeHandle Handle) -> bool;
		DURINED_API auto Find(std::string_view Id) const -> const FLevelViewportEditModeDescriptor*;
		DURINED_API auto GetAvailable(const ILevelEditor& Editor) const -> std::vector<const FLevelViewportEditModeDescriptor*>;

	private:
		uint64 NextHandleId = 1;
		struct FEntry
		{
			uint64 HandleId = 0;
			FLevelViewportEditModeDescriptor Descriptor;
		};
		std::vector<FEntry> Entries;
	};

	class FEditorModeTools
	{
	public:
		DURINED_API FEditorModeTools();
		DURINED_API ~FEditorModeTools();
		DURINED_API auto Activate(std::string_view Id, ILevelEditor& Editor) -> bool;
		DURINED_API auto Synchronize(ILevelEditor& Editor) -> void;
		DURINED_API auto Tick(ILevelEditor& Editor, FLevelEditorViewportClient& Client, const FSceneView& View,
			FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool;
		DURINED_API auto DeactivateAllModes(ILevelEditor* Editor = nullptr) -> void;
		auto GetActiveModeId() const -> std::string_view { return ActiveId; }
		auto GetActiveMode() const -> ILevelViewportEditMode* { return ActiveMode.get(); }

	private:
		std::string ActiveId;
		std::unique_ptr<ILevelViewportEditMode> ActiveMode;
		ILevelEditor* LastEditor = nullptr;
	};
} // namespace Durin::LevelEditor

namespace Durin
{
	// Returns the actual host-owned Level Editor mode manager.
	DURINED_API auto GLevelEditorModeTools(DEditorEngine& Editor) -> LevelEditor::FEditorModeTools&;
}
