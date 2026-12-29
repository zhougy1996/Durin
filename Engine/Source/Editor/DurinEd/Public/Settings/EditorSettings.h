#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class DClass;
	class FSoftObjectPath;

	struct FSettingsNumber
	{
		double Min, Max;
		double Step = 1;
		int Precision = 0;
		bool Integer = false;
		bool Slider = false;
		std::vector<double> Presets;
	};

	// Pages describe current values and operations. The host owns controls and edit lifetimes.
	class ISettingsForm
	{
	public:
		virtual ~ISettingsForm() = default;
		virtual auto Section(std::string Title) -> void = 0;
		virtual auto Note(std::string Text, std::string_view Tooltip = {}) -> void = 0;
		virtual auto Toggle(std::string Label, bool Value, std::function<bool(bool)> Save) -> void = 0;
		virtual auto Choice(std::string Label, std::vector<std::string> Options, size_t Index,
			std::function<bool(size_t)> Save) -> void = 0;
		virtual auto Number(std::string Label, double Value, FSettingsNumber Format,
			std::function<bool(double)> Save) -> void = 0;
		virtual auto Asset(std::string Label, const DClass* ExactClass, std::string Mount,
			const FSoftObjectPath& Value, std::function<bool(const FSoftObjectPath&)> Assign) -> void = 0;
		virtual auto Action(std::string Label, bool Enabled, std::function<bool(std::string&)> Execute, bool Primary = false) -> void = 0;
	};


	// A staged page shares the same apply operation between its footer and the leave prompt.
	struct FSettingsDraft
	{
		std::function<bool()> HasChanges;
		std::function<bool(std::string&)> Apply;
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
		std::optional<FSettingsDraft> Draft;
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
		auto GetPages() const -> std::vector<FEditorSettingsPage> { return Pages; }
		auto RequestOpen(std::string PageId = {}) -> void;
		TMulticastDelegate<void(std::string)> OnOpenRequested;
		TMulticastDelegate<void()> OnPagesChanged;
	private:
		friend class FEditorSettingsPageRegistration;
		auto Register(FEditorSettingsPage Page) -> uint64;
		auto Unregister(uint64 Handle) -> void;
		std::vector<FEditorSettingsPage> Pages;
		uint64 NextHandle = 1;
	};
}
