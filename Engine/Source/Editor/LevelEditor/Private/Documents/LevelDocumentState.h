#pragma once

#include "CoreMinimal.h"
#include "Tools/EditorScriptCall.h"

namespace Durin
{
	class DWorld;
	class DLevel;
}

namespace Durin::LevelEditor
{
	struct FLevelEditorContext;

	// Tracks the displayed editor or play world for the lifetime of a document controller.
	class FLevelDocumentState
	{
	public:
		explicit FLevelDocumentState(FLevelEditorContext& InContext);
		~FLevelDocumentState();
		FLevelDocumentState(const FLevelDocumentState&) = delete;
		auto operator=(const FLevelDocumentState&) -> FLevelDocumentState& = delete;
		auto SynchronizeActiveWorld() -> void;
		auto Synchronize(DWorld* CurrentWorld) -> void;
		auto GetWorld() const -> DWorld* { return World; }
		auto GetLevel() const -> DLevel* { return Level; }
		auto IsReadOnly() const -> bool { return bReadOnly; }

	private:
		FLevelEditorContext& Context;
		DWorld* World = nullptr;
		DLevel* Level = nullptr;
		bool bReadOnly = false;
		std::unique_ptr<FEditorScriptTargetPolicyRegistration> ScriptEditPolicy;
	};
}
