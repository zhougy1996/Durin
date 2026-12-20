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
		explicit FActorEditorFixture(IRendererModule* Renderer = nullptr)
		{
			Testing::InitializeDObjectSystemForTests();
			Editor = NewObject<DEditorEngine>();
			auto* WorldPackage = NewObject<DPackage>(nullptr, MakeUniqueObjectName(nullptr, DPackage::StaticClass(), "/Temp/ActorTestWorld"));
			World = NewObject<DWorld>(WorldPackage, "ActorTestWorld");
			if (!World->InitWorld({.Type = EWorldType::Editor, .Host = Editor.Get(), .Renderer = Renderer})) throw std::runtime_error("Actor fixture World initialization failed.");
			if (!World->ActivatePersistentLevel())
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
		auto OpenMap(DWorld* Map, IRendererModule* Renderer = nullptr) -> bool
		{
			if (!Map->InitWorld({.Type = EWorldType::Editor, .Host = Editor.Get(), .Renderer = Renderer})) return false;
			if (!Map->ActivatePersistentLevel()) return false;
			FEditorEngineTestAccess::SetEditorWorld(*Editor, Map);
			return true;
		}
		auto CloseMap() -> void
		{
			if (auto* Map = Editor->GetWorld(); Map && Map != World.Get())
			{
				Map->CleanupWorld();
				FEditorEngineTestAccess::SetEditorWorld(*Editor, World.Get());
			}
		}
		auto Shutdown() -> void { CloseMap(); Editor->PreExit(); }
		auto GetEditor() const -> DEditorEngine* { return Editor.Get(); }
		auto GetWorld() const -> DWorld* { return Editor->GetWorld(); }
		auto GetActorEditor() const -> DEditorActorSubsystem* { return Editor->GetEditorSubsystem<DEditorActorSubsystem>(); }
		auto GetTransactions() const -> DTransBuffer* { return Cast<DTransBuffer>(Editor->GetTransactor()); }
	private:
		TStrongObjectPtr<DEditorEngine> Editor;
		TStrongObjectPtr<DWorld> World;
	};
}
