#include "Misc/Clipboard.h"
#include "ApplicationCoreGlobals.h"
#include "ThirdParty/Glfw/GlfwCommon.h"

namespace Durin::Clipboard
{
	auto Copy(const std::string& Text) -> bool
	{
		if (!IsApplicationCoreInitialized() || Text.contains('\0')) return false;
		glfwSetClipboardString(nullptr, Text.c_str());
		return Paste() == Text;
	}

	auto Paste() -> std::optional<std::string>
	{
		if (IsApplicationCoreInitialized())
			if (const auto* Text = glfwGetClipboardString(nullptr)) return std::string(Text);
		return {};
	}
}
