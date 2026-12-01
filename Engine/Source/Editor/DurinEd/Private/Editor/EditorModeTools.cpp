#include "EditorModeManager.h"
#include "Editor/EditorEngine.h"
#include "Threading/RunnableThread.h"

namespace Durin::LevelEditor
{
	auto FLevelViewportEditModeRegistry::Get() -> FLevelViewportEditModeRegistry&
	{
		static FLevelViewportEditModeRegistry Registry;
		return Registry;
	}

	auto FLevelViewportEditModeRegistry::Register(
		FLevelViewportEditModeDescriptor Descriptor) -> FLevelViewportEditModeHandle
	{
		if (Descriptor.Id.empty() || Descriptor.DisplayName.empty() || !Descriptor.Factory || Find(Descriptor.Id)) return {};
		const uint64 Id = NextHandleId++;
		Entries.push_back({Id, std::move(Descriptor)});
		return {Id};
	}

	auto FLevelViewportEditModeRegistry::Unregister(FLevelViewportEditModeHandle Handle) -> bool
	{
		const auto It = std::ranges::find_if(Entries, [Handle](const FEntry& Entry) { return Entry.HandleId == Handle.Id; });
		if (It == Entries.end()) return false;
		Entries.erase(It);
		return true;
	}

	auto FLevelViewportEditModeRegistry::Find(std::string_view Id) const -> const FLevelViewportEditModeDescriptor*
	{
		const auto It = std::ranges::find_if(Entries,
			[Id](const FEntry& Entry) { return Entry.Descriptor.Id == Id; });
		return It == Entries.end() ? nullptr : &It->Descriptor;
	}

	auto FLevelViewportEditModeRegistry::GetAvailable(const ILevelEditor& Editor) const -> std::vector<const FLevelViewportEditModeDescriptor*>
	{
		std::vector<const FLevelViewportEditModeDescriptor*> Result;
		for (const FEntry& Entry : Entries)
		{
			if (!Entry.Descriptor.CanActivate || Entry.Descriptor.CanActivate(Editor))
				Result.push_back(&Entry.Descriptor);
		}
		std::ranges::sort(Result, [](const auto* A, const auto* B) { return A->Priority > B->Priority; });
		return Result;
	}

	FEditorModeTools::FEditorModeTools()
	{
	}

	FEditorModeTools::~FEditorModeTools()
	{
		try { DeactivateAllModes(); }
		catch (const std::exception& Error) { DURIN_ERROR("Editor mode shutdown failed: {}", Error.what()); }
	}

	auto FEditorModeTools::Activate(std::string_view Id, ILevelEditor& Editor) -> bool
	{
		const FLevelViewportEditModeDescriptor* Descriptor =
			FLevelViewportEditModeRegistry::Get().Find(Id);
		if (!Descriptor) return false;
		if (Descriptor->CanActivate && !Descriptor->CanActivate(Editor)) return false;
		if (ActiveId == Id && ActiveMode) return true;
		if (ActiveMode)
		{
			ActiveMode->Exit(Editor, false);
		}
		ActiveMode = Descriptor->Factory();
		if (!ActiveMode) { ActiveId.clear(); return false; }
		ActiveId = Descriptor->Id;
		LastEditor = &Editor;
		ActiveMode->Enter(Editor);
		return true;
	}

	auto FEditorModeTools::Synchronize(ILevelEditor& Editor) -> void
	{
		LastEditor = &Editor;
		const FLevelViewportEditModeDescriptor* Active =
			FLevelViewportEditModeRegistry::Get().Find(ActiveId);

		if (ActiveMode && (!Active
			|| (Active->CanActivate && !Active->CanActivate(Editor))))
		{
			ActiveMode->Exit(Editor, true);
			ActiveMode.reset();
			ActiveId.clear();
		}
		if (!ActiveMode) Activate("Select", Editor);
	}

	auto FEditorModeTools::Tick(ILevelEditor& Editor, FLevelEditorViewportClient& Client, const FSceneView& View,
		FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool
	{
		Synchronize(Editor);
		if (!ActiveMode) return false;
		const bool bHandled = ActiveMode->Tick(Editor, Client, View, Input, Transactions);
		if (ActiveMode && ActiveMode->ShouldExit()) Activate("Select", Editor);
		return bHandled;
	}

	auto FEditorModeTools::DeactivateAllModes(ILevelEditor* Editor) -> void
	{
		if (ActiveMode && (Editor || LastEditor)) ActiveMode->Exit(Editor ? *Editor : *LastEditor, true);
		ActiveMode.reset();
		ActiveId.clear();
		LastEditor = nullptr;
	}
} // namespace Durin::LevelEditor

namespace Durin
{
	auto GLevelEditorModeTools(DEditorEngine& Editor) -> LevelEditor::FEditorModeTools&
	{
		CheckGameThread();
		if (!Editor.LevelEditorModeTools) Editor.LevelEditorModeTools = std::make_unique<LevelEditor::FEditorModeTools>();
		return *Editor.LevelEditorModeTools;
	}
}
