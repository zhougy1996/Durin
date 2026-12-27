#include "Engine/MapChangeHandler.h"

#include "Engine/Engine.h"
#include "Engine/AssetManager.h"
#include "Engine/World.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/StreamableManager.h"
#include "Engine/Level.h"
#include "Engine/LevelPackageResolution.h"
#include "Asset/Redirector.h"
#include "Asset/Load.h"
#include "Asset/RegistryOperations.h"
#include "Actors/GameMode.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Internal/GarbageCollection.h"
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
			if (auto* World = Cast<DWorld>(Package.GetMapAsset())) return World;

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
	auto FMapChangeHandler::Fail(std::string Cause) -> void
	{
		if (IsMapChangeComplete(Phase)) return;
		Error = std::format("Map change {} / {} / {}: {}", Id, Path.ToString(), GetMapChangePhaseLabel(Phase), Cause);
		const bool bTravelStarted = !KeepsSourceWorld();
		SetPhase(EMapChangePhase::Failed);
		if (bTravelStarted) Host.ReleaseSceneWorld();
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
	FMapChangeHandler::~FMapChangeHandler()
	{
		// Shutdown may destroy the owner in the middle of package loading.
		if (Assets && !Assets->IsComplete()) Assets->CancelHandle();
	}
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
			if (const auto* Package = Cast<DPackage>(Handle.GetLoadedAsset()))
			{
				const auto Found = FindPackagedWorld(*Package);
				if (Found) PackagedWorld.Reset(*Found);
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
		if (Phase != EMapChangePhase::Preflight && !(Handoff && Phase == EMapChangePhase::LoadingAssets)) return;
		Error = "Map change canceled.";
		SetPhase(EMapChangePhase::Canceled);
	}
	auto FMapChangeHandler::Tick() -> void
	{
		CheckGameThread();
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
			}
		} Scope{*this};
		try { Advance(); }
		catch (...) { Fail(DescribeException()); }
	}

	auto FMapChangeHandler::Preflight() -> std::expected<void, std::string>
	{
		if (!Host.GetRendererModule()) return std::unexpected("Renderer services are unavailable.");
		if (!Path.IsPackage() && !Path.IsTopLevelAsset()) return std::unexpected("Travel requires a package or top-level World.");
		if (GameMode && *GameMode && !CanConstructObjectOfClass(*GameMode, AGameMode::StaticClass()))
			return std::unexpected("GameMode override must be a constructible AGameMode.");

		// Consult the registry or an already resident source. Never load the map here.
		DWorld* Resident = nullptr;
		if (Path.IsPackage())
		{
			if (auto* Package = FindResidentPackage(Path.GetPackagePath()); Package && Package->IsFullyLoaded())
			{
				auto Found = FindPackagedWorld(*Package);
				if (!Found) return std::unexpected(std::string(Found.error()));
				Resident = *Found;
			}
			else
			{
				FSoftObjectPath Resolved;
				if (auto Result = ResolveLevelPackage(Path.GetPackagePath(), Resolved); !Result)
					return std::unexpected(Result.error().ToString());
				Resident = TSoftObjectPtr<DWorld>(Resolved).Get();
			}
		}
		else
		{
			Resident = TSoftObjectPtr<DWorld>(Path).Get();
			if (!Resident)
			{
				const auto Resolved = ResolveAssetObjectPathForOperation(Path, {.ExpectedClass = DWorld::StaticClass()});
				if (!Resolved) return std::unexpected("Cannot resolve the requested World asset.");
				if (Resolved.FinalPackageData && !IsMapEntry(Resolved.FinalPackageData->PackageFlags))
					return std::unexpected("Map entry requires a non-generated World package.");
			}
		}
		if (Resident)
		{
			if (!IsMapEntry(Resident->GetPackage()->GetPackageFlags()))
				return std::unexpected("Map entry requires a non-generated World package.");
			if (!Resident->GetPersistentLevel()) return std::unexpected("Map World or PersistentLevel is missing.");
			if (bStartPlay && !GameMode)
			{
				const auto Mode = ResolveWorldGameMode(*Resident);
				if (!Mode) return std::unexpected(Mode.Result.Message);
				GameMode = Mode.GameModeClass;
			}
		}
		return {};
	}

	auto FMapChangeHandler::Advance() -> void
	{
		switch (Phase)
		{
		case EMapChangePhase::Preflight:
			if (Preload)
			{
				if (!Preload->IsComplete()) return;
				if (const auto& Failure = Preload->GetError()) return Fail(Failure->ToString());
				if (Preload->WasCanceled()) return Cancel();
			}
			if (auto Result = Preflight(); !Result) return Fail(Result.error());
			if (Phase != EMapChangePhase::Preflight) return;
			SetPhase(EMapChangePhase::LoadingAssets);
			if (!Handoff && Host.GetWorld())
			{
				Host.ReleaseSceneWorld();
				// The frame owner must purge the old generation before reusing its package names.
				Host.ForceGarbageCollection(true);
				return;
			}
			[[fallthrough]];
		case EMapChangePhase::LoadingAssets:
			if (!Assets)
			{
				if (Host.IsShutdownRequested() || Private::IsFullPurgeRequested()) return;
				Assets = GetStreamableManager().RequestAsyncLoad(Path, {}, Path.IsPackage() ? nullptr : DWorld::StaticClass());
				if (Path.IsPackage())
					Assets->SetLoadCompletedCallback([this](FStreamableHandle& Handle) { CapturePackagedWorld(Handle); });
				return;
			}
			if (!Assets->IsComplete() || (Preload && !Preload->IsComplete())) return;
			if (Preload)
			{
				if (const auto& Failure = Preload->GetError()) return Fail(Failure->ToString());
			}
			if (const auto& Failure = Assets->GetError()) return Fail(Failure->ToString());
			if (Assets->WasCanceled() || (Preload && Preload->WasCanceled())) return Fail("Destination loading was canceled.");
			if (!PackageWorldError.empty()) return Fail(std::move(PackageWorldError));
			if (!GetMapAsset() || !GetMapAsset()->GetPersistentLevel()) return Fail("Map World or PersistentLevel is missing.");
			if (!IsMapEntry(GetMapAsset()->GetPackage()->GetPackageFlags()))
				return Fail("Map entry requires a non-generated World package.");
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
			if (bStartPlay && !GameMode)
			{
				const auto Mode = ResolveWorldGameMode(*GetMapAsset());
				if (!Mode) return Fail(Mode.Result.Message);
				GameMode = Mode.GameModeClass;
			}
			SetPhase(EMapChangePhase::RegisteringWorld);
			if (Handoff)
			{
				auto Result = Handoff(Id, *GetMapAsset());
				if (!Result) return Fail(std::move(Result.error()));
				SetPhase(EMapChangePhase::Committed);
				return;
			}
			PublishWorld();
			if (Phase != EMapChangePhase::PreparingLevels) return;
			[[fallthrough]];
		case EMapChangePhase::PreparingLevels:
		{
			auto* World = Host.GetWorld();
			if (!World) return Fail("The destination World was removed.");
			const auto Prepared = World->PrepareStartupLevels();
			if (!Prepared) return Fail(Prepared.error());
			if (!*Prepared) return;
			if (GameMode)
			{
				SetPhase(EMapChangePhase::StartingPlay);
				if (auto Result = World->TryStartPlay(*GameMode); !Result) return Fail(Result.error());
			}
			SetPhase(EMapChangePhase::Committed);
			return;
		}
		default: return;
		}
	}

	auto FMapChangeHandler::PublishWorld() -> void
	{
		const auto Instance = DuplicateObject(GetMapAsset(), &Host, FName(std::format("TravelWorld{}", Id)));
		if (!Instance) return Fail(ToString(Instance.error()));
		TStrongObjectPtr<DWorld> World(*Instance);
		World->LevelResidency = std::move(Assets);
		World->PackageWorldResidency = std::move(PackagedWorld);
		Preload.reset();
		Host.PublishWorld(World.Get(), Id);
		if (!World->InitWorld({.Host = &Host, .Renderer = Host.GetRendererModule()}))
			return Fail("Destination World or scene initialization failed.");
		SetPhase(EMapChangePhase::PreparingLevels);
	}
}
