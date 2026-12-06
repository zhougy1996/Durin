#include "Engine/MapChangeHandler.h"

#include "Engine/Engine.h"
#include "Engine/AssetManager.h"
#include "Engine/World.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/StreamableManager.h"
#include "Engine/Level.h"
#include "Asset/Redirector.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Archive.h"
#include "IRendererModule.h"
#include "Rendering/SceneInterface.h"
#include "Threading/RunnableThread.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	namespace
	{
		auto FindPackagedWorld(const DPackage& Package) -> std::expected<DWorld*, std::string_view>
		{
			const auto Exports = Package.GetTopLevelAssets();
			DWorld* World = nullptr;
			for (DObject* Export : Exports)
			{
				if (auto* Candidate = Cast<DWorld>(Export))
				{
					if (World) return std::unexpected("Map package contains multiple top-level Worlds.");
					World = Candidate;
				}
			}
			if (World) return World;

			// A single redirector export preserves the identity of a renamed map.
			if (Exports.size() == 1)
			{
				DObject* Object = Exports.front();
				std::unordered_set<const DAssetRedirector*> Visited;
				while (const auto* Redirector = Cast<DAssetRedirector>(Object))
				{
					if (!Visited.insert(Redirector).second) return std::unexpected("Map package has a cyclic World redirect.");
					Object = Redirector->GetDestinationObject();
				}
				if (auto* Destination = Cast<DWorld>(Object)) return Destination;
			}
			return std::unexpected("Map package contains no top-level World.");
		}
	}

	auto FMapChangeHandler::DescribeException() -> std::string
	{
		try { throw; }
		catch (const std::exception& Error) { return Error.what(); }
		catch (...) { return "Unknown native exception."; }
	}

	auto FMapChangeHandler::SetPhase(EMapChangePhase Next) -> void
	{
		if (Phase == Next) return;
		const auto Now = std::chrono::steady_clock::now();
		if (Profiling::AreStartupDiagnosticsEnabled())
			DURIN_DEBUG("Map change {}: {} -> {} | phase {:.2f} ms", Id,
				GetMapChangePhaseLabel(Phase), GetMapChangePhaseLabel(Next),
				std::chrono::duration<double, std::milli>(Now - PhaseStarted).count());
		Phase = Next; PhaseStarted = Now;
	}
	auto FMapChangeHandler::RetireCandidate() -> void
	{
		if (World)
		{
			auto* Retired = World.Get();
			Retired->BeginTearingDown();
			Retired->EndPlay(EEndPlayReason::LevelTransition);
			Retired->CleanupWorld();
			World.Reset();
			MarkObjectHierarchyAsGarbage(Retired);
		}
		if (Scene) { Scene->Release(); Scene.reset(); }
		if (Assets) Assets->CancelHandle();
		Assets.reset();
		Preload.reset();
		PackagedWorld.Reset();
	}
	auto FMapChangeHandler::Fail(std::string Cause) -> void
	{
		// A callback may cancel and then return/throw an error while unwinding.
		// The Tick guard will finish that cancellation exactly once.
		if (bCancelRequested || IsMapChangeComplete(Phase)) return;
		Error = std::format("Map change {} / {}: {}", Id, GetMapChangePhaseLabel(Phase), Cause);
		SetPhase(EMapChangePhase::Failed);
		RetireCandidate();
	}
	FMapChangeHandler::FMapChangeHandler(DEngine& InHost, FMapChangeRequest Request)
		: Host(InHost), Path(std::move(Request.Path)), GameMode(Request.GameMode), bStartPlay(Request.bStartPlay),
		  Preload(std::move(Request.Preload)),
		  OnComplete(std::move(Request.OnComplete))
	{
		CheckGameThread();
		static uint64 NextId = 0;
		Id = ++NextId;
		if (Profiling::AreStartupDiagnosticsEnabled())
			DURIN_DEBUG("Map change {}: Loading {}", Id, Path.ToString());
	}
	FMapChangeHandler::~FMapChangeHandler() { Cancel(); }
	auto FMapChangeHandler::GetProgress() const -> FMapChangeProgress
	{
		CheckGameThread();
		const auto Now = std::chrono::steady_clock::now();
		return {Id, Phase, std::chrono::duration<double>(Now - Started).count(),
			std::chrono::duration<double>(Now - PhaseStarted).count(), Error};
	}
	auto FMapChangeHandler::CapturePackagedWorld(FStreamableHandle& Handle) -> void
	{
		if (!Handle.HasLoadCompleted() || Handle.HasError()) return;
		try
		{
			if (const auto* Package = Handle.GetLoadedPackage())
			{
				const auto Found = FindPackagedWorld(*Package);
				if (Found) PackagedWorld = *Found;
				else PackageWorldError = Found.error();
			}
		}
		catch (...) { PackageWorldError = DescribeException(); }
	}

	auto FMapChangeHandler::GetMapAsset() const -> DWorld*
	{
		if (Path.IsPackage()) return PackagedWorld.Get();
		return Assets ? Cast<DWorld>(Assets->GetLoadedAsset()) : nullptr;
	}
	auto FMapChangeHandler::Cancel() -> void
	{
		CheckGameThread();
		if (bPublicationStarted || IsMapChangeComplete(Phase)) return;
		if (bAdvancing)
		{
			bCancelRequested = true;
			if (World)
			{
				World->BeginTearingDown();
				World->EndPlay(EEndPlayReason::LevelTransition);
			}
			return;
		}
		Error = "Map change canceled.";
		SetPhase(EMapChangePhase::Canceled);
		RetireCandidate();
	}
	auto FMapChangeHandler::Tick() -> void
	{
		CheckGameThread();
		if (bAdvancing) return;
		bAdvancing = true;
		struct FTickScope
		{
			FMapChangeHandler& Loading;
			const EMapChangePhase Phase = Loading.Phase;
			const std::chrono::steady_clock::time_point Started = std::chrono::steady_clock::now();
			~FTickScope()
			{
				Loading.bAdvancing = false;
				const double Milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Started).count();
				if (Milliseconds >= 16.0)
					DURIN_DEBUG("Map change {}: {} | tick {:.2f} ms | thread=GameThread", Loading.Id, GetMapChangePhaseLabel(Phase), Milliseconds);
				if (Loading.bCancelRequested) Loading.Cancel();
			}
		} Scope{*this};
		try
		{
			Advance();
		}
		catch (...) { Fail(DescribeException()); }
		// Publishing the World is irreversible. Do not turn a publication fault
		// into a recoverable preparation failure and tear down an adopted World.
		if (Phase == EMapChangePhase::Ready)
		{
			if (bCancelRequested || World->IsShutdownRequested()) Cancel();
			else Commit();
		}
	}

	auto FMapChangeHandler::Advance() -> void
	{
		switch (Phase)
		{
		case EMapChangePhase::LoadingAssets:
			if (!Assets)
			{
				Assets = GetStreamableManager().RequestAsyncLoad(Path, {}, Path.IsPackage() ? nullptr : DWorld::StaticClass());
				if (Path.IsPackage())
					Assets->SetLoadCompletedCallback([this](FStreamableHandle& Handle) { CapturePackagedWorld(Handle); });
			}
			if (!Assets->IsComplete() || (Preload && !Preload->IsComplete())) return;
			if (Preload)
			{
				if (const auto& Failure = Preload->GetError()) return Fail(Failure->ToString());
			}
			if (const auto& Failure = Assets->GetError()) return Fail(Failure->ToString());
			if (Assets->WasCanceled() || (Preload && Preload->WasCanceled())) return Cancel();
			if (!PackageWorldError.empty()) return Fail(std::move(PackageWorldError));
			if (!GetMapAsset() || !GetMapAsset()->GetPersistentLevel()) return Fail("Map World or PersistentLevel is missing.");
			if (auto* Manager = Path.IsPackage() && !Preload ? Host.GetAssetManager() : nullptr)
			{
				FTopLevelAssetPath WorldPath;
				if (FTopLevelAssetPath::TryCreate(PackagedWorld->GetObjectPath(), WorldPath))
				{
					const auto PrimaryId = Manager->GetPrimaryAssetIdForPath(WorldPath);
					if (PrimaryId.IsValid()) Preload = Manager->PreloadPrimaryAssets(std::span(&PrimaryId, 1));
				}
				if (Preload) return;
			}
			SetPhase(EMapChangePhase::RegisteringWorld);
			return;
		case EMapChangePhase::RegisteringWorld:
			if (!Host.GetRendererModule()) return Fail("renderer services are unavailable.");
			Scene = Host.GetRendererModule()->CreateScene();
			if (!Scene) return Fail("candidate scene creation failed.");
			if (bCancelRequested) return;
			{
				const auto Instance = DuplicateObject(GetMapAsset(), &Host, FName(std::format("SceneCandidate{}", Id)));
				if (!Instance) return Fail(ToString(Instance.error()));
				World = *Instance;
			}
			World->SetWorldType(Host.GetInitialWorldType());
			World->SetRenderScene(Scene.get());
			World->InitializeSubsystems(&Host);
			if (bCancelRequested) return;
			if (World->IsShutdownRequested()) return Fail("Candidate World retired during initialization.");
			if (!World->SetRootLevel(World->GetPersistentLevel())) return Fail("Level registration was rejected; the previous document remains active.");
			if (bCancelRequested) return;
			if (bStartPlay || GameMode.has_value())
			{
				const auto Mode = ResolveWorldGameMode(*World, GameMode);
				if (!Mode) return Fail(Mode.Result.Message);
				World->BeginPlay({.GameModeClass = Mode.GameModeClass});
				if (World->GetPlayState() != EWorldPlayState::Playing) return Fail("The loaded World could not begin play. See World diagnostics for details.");
				if (bCancelRequested) return;
			}
			SetPhase(EMapChangePhase::Ready);
			return;
		default: return;
		}
	}
	auto FMapChangeHandler::Commit() -> void
	{
		World->LevelResidency = std::move(Assets);
		World->PackageWorldResidency = std::move(PackagedWorld);
		Preload.reset();
		// Scene adoption can invoke the departing World's EndPlay callbacks.
		bPublicationStarted = true;
		Host.AdoptSceneWorld(World.Get(), std::move(Scene), Id);
		World.Reset();
		SetPhase(EMapChangePhase::Committed);
	}
}
