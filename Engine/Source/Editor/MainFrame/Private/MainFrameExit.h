#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Project/Project.h"
#include "ProjectDescriptor.h"
#include "Subsystems/AssetEditorSubsystem.h"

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

		auto RequestProjectSwitch(const DAssetEditorSubsystem& Editors, std::string Path) -> bool
		{
			if (State != EState::Idle || Path.empty() || Editors.GetNextCloseToolkit()) return false;
			Request(std::move(Path));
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

		bool bSaveFailed = false;

	private:
		enum class EState { Idle, Pending, Approved };
		EState State = EState::Idle;
		bool Switching = false;
		std::string RestartProject;
	};
}
