#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Project/Project.h"
#include "ProjectDescriptor.h"

namespace Durin::MainFrame
{
	class FMainFrameExit
	{
	public:
		auto Request(std::string Restart = {}) -> bool
		{
			if (State != EState::Idle) return false;
			State = EState::Pending;
			RestartProject = std::move(Restart);
			return true;
		}

		auto RequestProjectSwitch(std::string Path) -> bool
		{
			if (Path.empty() || !Request(std::move(Path))) return false;
			Switching = true;
			return true;
		}

		auto IsProjectSwitch() const -> bool { return Switching; }
		auto IsPending() const -> bool { return State == EState::Pending; }
		auto IsApproved() const -> bool { return State == EState::Approved; }
		auto IsRestart() const -> bool { return !RestartProject.empty(); }
		auto GetRestartProject() const -> const std::string& { return RestartProject; }

		auto Cancel() -> void
		{
			if (IsPending()) *this = {};
		}

		auto Approve() -> std::string
		{
			if (!IsPending()) return {};
			// The target can disappear while a dirty-document prompt is open.
			std::string Error;
			if (Switching && !FProjectDescriptor{}.Load(RestartProject, Error))
			{
				Cancel();
				return Error;
			}
			State = EState::Approved;
			// Independent asset windows outlive the primary hierarchy. PreExit owns
			// their teardown once the current editor callback has returned.
			if (IsRestart()) RelaunchEditorForProject(RestartProject);
			else RequestEngineExit();
			return {};
		}

	private:
		enum class EState { Idle, Pending, Approved };
		EState State = EState::Idle;
		bool Switching = false;
		std::string RestartProject;
	};
}
