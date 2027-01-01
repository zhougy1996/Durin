#include "ClassIconFinder.h"
#include "DObject/Class.h"
#include "EditorIcons.h"
#include "Modules/ModularFeature.h"

namespace Durin
{
	// The publisher owns the mappings. Core supports unregistering during module teardown.
	struct FClassIconPublication final : IModularFeature
	{
		static constexpr std::string_view FeatureName = "Editor.ClassIcons";
		std::unordered_map<const DClass*, EEditorIcon> Icons;
		FModularFeatureRegistration Registration;
	};

	namespace
	{
		auto FindExact(const DClass* Class, const FScopedModularFeatureAccess&) -> std::optional<EEditorIcon>
		{
			static const FName Type(FClassIconPublication::FeatureName);
			auto& Features = IModularFeatures::Get();
			for (int32 Index = 0; ; ++Index)
			{
				auto* Feature = Features.GetModularFeatureImplementation(Type, Index);
				if (!Feature) return {};
				const auto& Icons = static_cast<FClassIconPublication*>(Feature)->Icons;
				if (const auto It = Icons.find(Class); It != Icons.end()) return It->second;
			}
		}
	}

	FClassIconSet::FClassIconSet() = default;
	FClassIconSet::~FClassIconSet() = default;

	auto FClassIconSet::Register(std::initializer_list<FEntry> Entries) -> bool
	{
		if (Publication || !Entries.size()) return false;
		auto Next = std::make_unique<FClassIconPublication>();
		{
			FScopedModularFeatureAccess Access;
			for (const auto& [Class, Icon] : Entries)
			{
				if (!Class || size_t(Icon) >= size_t(EEditorIcon::Count) || FindExact(Class, Access)) return false;
				if (!Next->Icons.try_emplace(Class, Icon).second) return false;
			}
		}
		Next->Registration = RegisterModularFeature(*Next);
		Publication = std::move(Next);
		return true;
	}

	auto FClassIconSet::Reset() -> void
	{
		Publication.reset();
	}

	auto FindClassIcon(const DClass* Class) -> std::optional<EEditorIcon>
	{
		FScopedModularFeatureAccess Access;
		for (auto* Current = Class; Current; Current = Current->GetSuperClass())
			if (auto Icon = FindExact(Current, Access)) return Icon;
		return {};
	}
}
