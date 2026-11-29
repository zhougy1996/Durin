#pragma once

#include "CoreMinimal.h"
#include "Actors/EditorActorSubsystem.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Package.h"
#include "Editor/EditorEngineTestSupport.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "NativeDObjectTestSupport.h"

namespace Durin::Tests
{
	// Real editor-owned services without application, renderer or window startup.
	class FActorEditorFixture
	{
	public:
		FActorEditorFixture()
		{
			Testing::InitializeDObjectSystemForTests();
			Editor = NewObject<DEditorEngine>();
			auto* WorldPackage = NewObject<DPackage>(nullptr, MakeUniqueObjectName(nullptr, DPackage::StaticClass(), "/Temp/ActorTestWorld"));
			World = NewObject<DWorld>(WorldPackage, "ActorTestWorld");
			if (!World->SetWorldType(EWorldType::Editor)) throw std::runtime_error("Actor fixture world type is immutable.");
			World->InitializeSubsystems();
			if (!World->SetCurrentLevel(NewObject<DLevel>(World.Get(), "ActorTestLevel")))
				throw std::runtime_error("Actor editor fixture world initialization failed.");
			FEditorEngineTestAccess::SetEditorWorld(*Editor, World.Get());
			FEditorEngineTestAccess::StartEditor(*Editor);
		}
		~FActorEditorFixture()
		{
			Shutdown();
			MarkObjectHierarchyAsGarbage(World->GetOuter());
			MarkObjectHierarchyAsGarbage(Editor.Get());
			World = nullptr;
			Editor = nullptr;
			CollectGarbage(Durin::EObjectFlags::Standalone);
		}
		auto Shutdown() -> void { Editor->PreExit(); }
		auto GetEditor() const -> DEditorEngine* { return Editor.Get(); }
		auto GetWorld() const -> DWorld* { return World.Get(); }
		auto GetActorEditor() const -> DEditorActorSubsystem* { return Editor->GetEditorSubsystem<DEditorActorSubsystem>(); }
		auto GetTransactions() const -> DTransBuffer* { return Cast<DTransBuffer>(Editor->GetTransactor()); }
	private:
		TStrongObjectPtr<DEditorEngine> Editor;
		TStrongObjectPtr<DWorld> World;
	};
}
