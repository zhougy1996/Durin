#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class DClass;
	class FSoftObjectPath;

	// Pages describe current values and operations. The host owns controls and edit lifetimes.
	class ISettingsForm
	{
	public:
		virtual ~ISettingsForm() = default;
		virtual auto Note(std::string Text, std::string_view Tooltip = {}) -> void = 0;
		virtual auto Toggle(std::string Label, bool Value, std::function<bool(bool)> Save) -> void = 0;
		virtual auto Choice(std::string Label, std::vector<std::string> Options, size_t Index,
			std::function<bool(size_t)> Save) -> void = 0;
		virtual auto Number(std::string Label, double Value, double Min, double Max,
			std::function<bool(double)> Save, bool Integer = false) -> void = 0;
		virtual auto Asset(std::string Label, const DClass* ExactClass, std::string Mount,
			const FSoftObjectPath& Value, std::function<bool(const FSoftObjectPath&)> Assign) -> void = 0;
		virtual auto Action(std::string Label, bool Enabled, std::function<bool(std::string&)> Execute) -> void = 0;
	};


	struct FEditorSettingsPage
	{
		std::string Id;
		std::string Label;
		std::string Keywords;
		std::string Description;
		bool bProject = false;
		std::function<void(ISettingsForm&)> Describe;
		std::function<bool()> Reset;
		std::function<void()> OnOpen;
		std::function<bool()> CanEdit;
		uint64 RegistrationId = 0;
	};

	// Owns a page registration for exactly the lifetime of its feature UI.
	class DURINED_API FEditorSettingsPageRegistration
	{
	public:
		FEditorSettingsPageRegistration() = default;
		explicit FEditorSettingsPageRegistration(FEditorSettingsPage Page);
		~FEditorSettingsPageRegistration();
		FEditorSettingsPageRegistration(const FEditorSettingsPageRegistration&) = delete;
		auto operator=(const FEditorSettingsPageRegistration&) -> FEditorSettingsPageRegistration& = delete;
		FEditorSettingsPageRegistration(FEditorSettingsPageRegistration&& Other) noexcept;
		auto operator=(FEditorSettingsPageRegistration&& Other) noexcept -> FEditorSettingsPageRegistration&;
		auto IsValid() const -> bool { return Handle != 0; }
	private:
		uint64 Handle = 0;
	};

	// Registration and open requests are game-thread-only and independent of MainFrame.
	class DURINED_API FEditorSettingsRegistry
	{
	public:
		static auto Get() -> FEditorSettingsRegistry&;
		auto GetRevision() const -> uint64 { return Revision; }
		auto GetPages() const -> std::vector<FEditorSettingsPage> { return Pages; }
		auto RequestOpen(std::string PageId = {}) -> void;
		auto TakeOpenRequest() -> std::optional<std::string>;
	private:
		friend class FEditorSettingsPageRegistration;
		auto Register(FEditorSettingsPage Page) -> uint64;
		auto Unregister(uint64 Handle) -> void;
		std::vector<FEditorSettingsPage> Pages;
		uint64 NextHandle = 1;
		uint64 Revision = 0;
		std::optional<std::string> OpenRequest;
	};
}
