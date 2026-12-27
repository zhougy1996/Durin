#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	class DLevel;
	class DWorld;
	// A document host keeps its current scene until it accepts the pinned asset.
	using FMapHandoff = std::function<std::expected<void, std::string>(uint64, DWorld&)>;
	class FStreamableHandle;
	class DClass;
	enum class EMapChangePhase : uint8
	{
		Preflight, LoadingAssets, RegisteringWorld, PreparingLevels,
		StartingPlay, Committed, Failed, Canceled
	};
	constexpr auto IsMapChangeComplete(EMapChangePhase Phase) -> bool
	{
		return Phase == EMapChangePhase::Committed || Phase == EMapChangePhase::Failed || Phase == EMapChangePhase::Canceled;
	}
	constexpr auto GetMapChangePhaseLabel(EMapChangePhase Phase) -> std::string_view
	{
		switch (Phase)
		{
		case EMapChangePhase::Preflight: return "Validating travel";
		case EMapChangePhase::LoadingAssets: return "Loading assets";
		case EMapChangePhase::RegisteringWorld: return "Registering scene";
		case EMapChangePhase::PreparingLevels: return "Preparing startup levels";
		case EMapChangePhase::StartingPlay: return "BeginPlay";
		case EMapChangePhase::Committed: return "Committed";
		case EMapChangePhase::Failed: return "Failed";
		case EMapChangePhase::Canceled: return "Canceled";
		}
		return "Unknown";
	}
	struct FMapChangeProgress
	{
		uint64 Id = 0;
		EMapChangePhase Phase = EMapChangePhase::Preflight;
		double ElapsedSeconds = 0;
		double PhaseSeconds = 0;
		std::string Diagnostic;
	};
	struct FMapChangeRequest
	{
		FSoftObjectPath Path;
		// Optional scenario/bundle preload; normal scene ownership remains in the World.
		std::shared_ptr<FStreamableHandle> Preload;
		// An engaged null class requests lifecycle-only BeginPlay.
		std::optional<DClass*> GameMode;
		// Start with the map or project default when GameMode is unspecified.
		bool bStartPlay = false;
		// Delivered once at an ordinary frame boundary, including cancellation.
		// Host shutdown discards callbacks before retiring their owners.
		std::function<void(const FMapChangeProgress&)> OnComplete;
	};
}
