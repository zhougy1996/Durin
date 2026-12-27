#include "Settings/EditorSettings.h"

namespace Durin
{
	auto FEditorSettingsRegistry::Get() -> FEditorSettingsRegistry&
	{
		static FEditorSettingsRegistry Registry;
		return Registry;
	}

	auto FEditorSettingsRegistry::Register(FEditorSettingsPage Page) -> uint64
	{
		if (Page.Id.empty() || Page.Label.empty() || !Page.Describe
			|| std::ranges::find(Pages, Page.Id, &FEditorSettingsPage::Id) != Pages.end())
			return 0;
		const uint64 Handle = NextHandle++;
		Page.RegistrationId = Handle;
		Pages.push_back(std::move(Page));
		++Revision;
		return Handle;
	}

	auto FEditorSettingsRegistry::Unregister(uint64 Handle) -> void
	{
		if (!Handle) return;
		if (std::erase_if(Pages, [Handle](const auto& Page) { return Page.RegistrationId == Handle; })) ++Revision;
	}

	auto FEditorSettingsRegistry::RequestOpen(std::string PageId) -> void
	{
		OpenRequest = std::move(PageId);
	}

	auto FEditorSettingsRegistry::TakeOpenRequest() -> std::optional<std::string>
	{
		return std::exchange(OpenRequest, std::nullopt);
	}

	FEditorSettingsPageRegistration::FEditorSettingsPageRegistration(FEditorSettingsPage Page)
		: Handle(FEditorSettingsRegistry::Get().Register(std::move(Page))) {}
	FEditorSettingsPageRegistration::~FEditorSettingsPageRegistration()
	{
		FEditorSettingsRegistry::Get().Unregister(Handle);
	}
	FEditorSettingsPageRegistration::FEditorSettingsPageRegistration(FEditorSettingsPageRegistration&& Other) noexcept
		: Handle(std::exchange(Other.Handle, 0)) {}
	auto FEditorSettingsPageRegistration::operator=(FEditorSettingsPageRegistration&& Other) noexcept
		-> FEditorSettingsPageRegistration&
	{
		if (this != &Other)
		{
			FEditorSettingsRegistry::Get().Unregister(Handle);
			Handle = std::exchange(Other.Handle, 0);
		}
		return *this;
	}
}
