#pragma once

#include "CoreMinimal.h"
#include "Client/SceneViewport.h"

namespace Durin::MainFrame
{
	// Keep the committed owner stable until the destination actually presents.
	class FWorkspaceTransition
	{
		using FClock = std::chrono::steady_clock;
	public:
		enum class EResult { Wait, Commit, Restore };

		explicit FWorkspaceTransition(bool Retained = true) : bRetained(Retained) {}
		auto IsRetained() const -> bool { return bRetained; }
		auto IsPending() const -> bool { return Deadline.has_value(); }
		auto Begin(uint64 Scene, FClock::time_point Now = FClock::now()) -> void
		{
			Generation = Scene;
			Deadline = Now + std::chrono::seconds(3);
		}
		auto Resolve(bool Safe, uint64 Scene, EScenePresentationState Receipt,
			FClock::time_point Now = FClock::now()) -> EResult
		{
			if (!Deadline) return EResult::Wait;
			const bool Valid = Safe && Generation == Scene;
			if (Valid && Receipt == EScenePresentationState::Pending && Now < *Deadline) return EResult::Wait;
			Deadline.reset();
			if (!Valid || Receipt != EScenePresentationState::Presented) return EResult::Restore;
			bRetained = !bRetained;
			return EResult::Commit;
		}
	private:
		bool bRetained = true;
		uint64 Generation = 0;
		std::optional<FClock::time_point> Deadline;
	};
}
