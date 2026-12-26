#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Project/Project.h"

namespace Durin::MainFrame
{
	class FMainFrameExit
	{
	public:
		auto Request(std::string Restart = {}) -> void
		{
			if (State != EState::Idle) return;
			State = EState::Pending;
			RestartProject = std::move(Restart);
		}

		auto IsPending() const -> bool { return State == EState::Pending; }
		auto IsApproved() const -> bool { return State == EState::Approved; }
		auto IsRestart() const -> bool { return !RestartProject.empty(); }

		auto Cancel() -> void
		{
			if (IsPending()) *this = {};
		}

		auto Approve() -> void
		{
			if (!IsPending()) return;
			State = EState::Approved;
			// Independent asset windows outlive the primary hierarchy. PreExit owns
			// their teardown once the current editor callback has returned.
			if (IsRestart()) RelaunchEditorForProject(RestartProject);
			else RequestEngineExit();
		}

		bool bSaveFailed = false;

	private:
		enum class EState { Idle, Pending, Approved };
		EState State = EState::Idle;
		std::string RestartProject;
	};
}
