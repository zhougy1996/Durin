#include "LevelEditorCustomizations.h"
#include "DObject/Class.h"

namespace Durin::LevelEditor
{
	namespace
	{
		template<typename T, typename TMap>
		auto FindMostSpecific(const DClass* Class, const TMap& Entries) -> std::shared_ptr<T>
		{
			for (const DClass* Current = Class; Current != nullptr; Current = Current->GetSuperClass())
			{
				if (const auto It = Entries.find(const_cast<DClass*>(Current)); It != Entries.end()) return It->second.Customization;
			}
			return nullptr;
		}
	} // namespace

	auto FLevelEditorCustomizationRegistry::Get() -> FLevelEditorCustomizationRegistry&
	{
		static FLevelEditorCustomizationRegistry Registry;
		return Registry;
	}

	auto FLevelEditorCustomizationRegistry::RegisterComponentVisualizer(
		DClass* Class, std::shared_ptr<IComponentEditorVisualizer> Visualizer) -> FLevelEditorCustomizationHandle
	{
		if (!Class || !Visualizer || ComponentVisualizers.contains(Class)) return {};
		const uint64 Id = NextHandleId++;
		ComponentVisualizers.emplace(Class, TEntry<IComponentEditorVisualizer>{Id, std::move(Visualizer)});
		return {Id, ELevelEditorCustomizationKind::ComponentVisualizer};
	}

	auto FLevelEditorCustomizationRegistry::RegisterActorVisualizer(
		DClass* Class, std::shared_ptr<IActorEditorVisualizer> Visualizer) -> FLevelEditorCustomizationHandle
	{
		if (!Class || !Visualizer || ActorVisualizers.contains(Class)) return {};
		const uint64 Id = NextHandleId++;
		ActorVisualizers.emplace(Class, TEntry<IActorEditorVisualizer>{Id, std::move(Visualizer)});
		return {Id, ELevelEditorCustomizationKind::ActorVisualizer};
	}

	auto FLevelEditorCustomizationRegistry::Unregister(FLevelEditorCustomizationHandle Handle) -> bool
	{
		if (!Handle) return false;
		if (Handle.Kind == ELevelEditorCustomizationKind::ActorVisualizer)
		{
			const auto It = std::ranges::find_if(ActorVisualizers, [Handle](const auto& Pair) { return Pair.second.HandleId == Handle.Id; });
			if (It == ActorVisualizers.end()) return false;
			ActorVisualizers.erase(It);
			return true;
		}
		if (Handle.Kind == ELevelEditorCustomizationKind::ComponentVisualizer)
		{
			const auto It = std::ranges::find_if(ComponentVisualizers, [Handle](const auto& Pair) { return Pair.second.HandleId == Handle.Id; });
			if (It == ComponentVisualizers.end()) return false;
			ComponentVisualizers.erase(It);
			return true;
		}
		return false;
	}

	auto FLevelEditorCustomizationRegistry::FindActorVisualizer(const DClass* Class) const -> std::shared_ptr<IActorEditorVisualizer>
	{
		return FindMostSpecific<IActorEditorVisualizer>(Class, ActorVisualizers);
	}

	auto FLevelEditorCustomizationRegistry::FindComponentVisualizer(const DClass* Class) const -> std::shared_ptr<IComponentEditorVisualizer>
	{
		return FindMostSpecific<IComponentEditorVisualizer>(Class, ComponentVisualizers);
	}

} // namespace Durin::LevelEditor
