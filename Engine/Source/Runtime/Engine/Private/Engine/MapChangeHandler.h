#pragma once

#include "CoreMinimal.h"
#include "Engine/MapChange.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class DEngine;
	class DWorld;
	class FStreamableHandle;
	// Engine-owned package loading and World registration.
	class FMapChangeHandler
	{
	public:
		~FMapChangeHandler();
		FMapChangeHandler(const FMapChangeHandler&) = delete;
	private:
		friend class DEngine;
		FMapChangeHandler(DEngine& Host, FMapChangeRequest Request);
		auto KeepsSourceWorld() const -> bool { return Handoff || Phase == EMapChangePhase::Preflight; }
		auto Cancel() -> void;
		auto Tick() -> void;
		auto Advance() -> void;
		auto Preflight() -> std::expected<void, std::string>;
		auto PublishWorld() -> void;
		auto CapturePackagedWorld(FStreamableHandle& Handle) -> void;
		auto GetMapAsset() const -> DWorld*;
		auto GetProgress() const -> FMapChangeProgress;
		auto SetPhase(EMapChangePhase Next) -> void;
		auto Fail(std::string Cause) -> void;
		// Only called from an active exception handler, at owner boundaries.
		static auto DescribeException() -> std::string;

		DEngine& Host;
		FMapHandoff Handoff;
		FSoftObjectPath Path;
		uint64 Id = 0;
		EMapChangePhase Phase = EMapChangePhase::Preflight;
		std::chrono::steady_clock::time_point Started = std::chrono::steady_clock::now(), PhaseStarted = Started;
		std::string Error;
		std::shared_ptr<FStreamableHandle> Assets, Preload;
		TStrongObjectPtr<DWorld> PackagedWorld;
		std::string PackageWorldError;
		bool bAdvancing = false;
		std::optional<DClass*> GameMode;
		// Start with the map or project default when GameMode is unspecified.
		bool bStartPlay = false;
		std::function<void(const FMapChangeProgress&)> OnComplete;
	};
}
