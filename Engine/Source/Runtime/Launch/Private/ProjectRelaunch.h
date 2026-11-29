#pragma once
#include "CoreMinimal.h"
#include "Project/ProjectError.h"
namespace Durin { auto LaunchPendingEditorRelaunch(const std::optional<std::string>& RequestFile) -> std::expected<void, FProjectError>; }
