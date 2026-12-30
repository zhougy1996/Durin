#include "Materials/Material.h"
#include "MaterialCachedData.h"
#if DURIN_WITH_EDITOR
#include "MaterialExpressionOwnership.h"
#include "Materials/MaterialFunctionInterface.h"
#endif
#include "BufferVisualizationData.h"
#include "Texture/Texture.h"
#include "MaterialDependencyIndex.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/StrongObjectPtr.h"
#include "Materials/MaterialParameterCollection.h"

namespace Durin
{
	class FMaterialReferenceReplacementParticipant final : public IObjectReplacementParticipant
	{
		struct FCacheWrite
		{
			TStrongObjectPtr<DMaterial> Owner;
			std::shared_ptr<FMaterialCachedExpressionData> Before;
			std::shared_ptr<FMaterialCachedExpressionData> After;
		};
		std::vector<FCacheWrite> Writes;
		struct FVisualizationWrite
		{
			size_t Index;
			DMaterialInterface* Before;
			TStrongObjectPtr<DMaterialInterface> After;
		};
		std::vector<FVisualizationWrite> VisualizationWrites;
		struct FCollectionWrite
		{
			TStrongObjectPtr<DMaterialParameterCollectionSubsystem> Owner;
			FGuid Id;
			DMaterialParameterCollection* Before;
			DMaterialParameterCollectionSubsystem::FState After;
			size_t StateCount;
		};
		std::vector<FCollectionWrite> CollectionWrites;
		bool bCommitted = false;
		std::optional<Private::FMaterialDependencyIndex> PreparedDependencies;
		uint64 DependencyRevision = 0;
	public:
		auto Prepare(const FObjectReplacementMap& Map) -> std::expected<void, FObjectReplacementError> override
		{
			Writes.clear();
			VisualizationWrites.clear();
			CollectionWrites.clear();
			bCommitted = false;
			DependencyRevision = Private::GetMaterialDependencyIndex().Revision;
			PreparedDependencies = Private::PrepareMaterialDependencyReplacement(Map);
			const auto& Records = GetBufferVisualizationData().Records;
			for (size_t I = 0; I < Records.size(); ++I)
			{
				auto* Before = Records[I].Material.Get();
				if (const auto* Entry = Map.Find(Before))
				{
					auto* After = Cast<DMaterialInterface>(Entry->Replacement);
					if (!FBufferVisualizationData::IsSupported(After))
						return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Unsupported});
					VisualizationWrites.push_back({I, Before, TStrongObjectPtr<DMaterialInterface>(After)});
				}
			}
			for (const auto& Entry : Map.GetEntries())
				if (const auto* Before = Cast<DMaterialParameterCollection>(Entry.Previous))
				{
					const auto* After = Cast<DMaterialParameterCollection>(Entry.Replacement);
					if (!After || Before->GetCollectionId() != After->GetCollectionId() || !After->BuildLayout())
						return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Unsupported});
				}
			for (auto* Subsystem : GDObjectArray.GetObjectsOfClass<DMaterialParameterCollectionSubsystem>(EObjectQueryScope::IncludeUnpublished))
			{
				if (!IsValid(Subsystem)) continue;
				for (const auto& [Id, State] : Subsystem->States)
					if (const auto* Entry = Map.Find(State.Collection.Get()))
					{
						auto* Replacement = Cast<DMaterialParameterCollection>(Entry->Replacement);
						if (!Replacement || Replacement->GetCollectionId() != Id)
							return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Unsupported});
						auto Layout = Replacement->BuildLayout();
						if (!Layout) return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Unsupported});
						CollectionWrites.push_back({TStrongObjectPtr<DMaterialParameterCollectionSubsystem>(Subsystem), Id, State.Collection.Get(),
							{.Collection = Replacement, .Layout = std::move(*Layout),
								.bPendingPublication = true},
							Subsystem->States.size()});
					}
			}
#if DURIN_WITH_EDITOR
			const bool bReplacingFunctions = std::ranges::any_of(Map.GetEntries(), [](const auto& Entry) {
				return Cast<DMaterialFunctionInterface>(Entry.Previous) != nullptr;
			});
#endif
			for (auto* Material : GDObjectArray.GetObjectsOfClass<DMaterial>(EObjectQueryScope::IncludeUnpublished))
			{
				if (!IsValid(Material) || Map.Find(Material)) continue;
				auto Data = Material->CachedExpressionData;
#if DURIN_WITH_EDITOR
				if (bReplacingFunctions && Material->GetEditorOnlyData()
					&& std::ranges::any_of(Data->Functions, [&](const auto& Stamp) { return Map.Find(Stamp.Owner.ResolveObjectPtr()); }))
				{
					Data = Private::BuildCachedExpressionData(*Material, Material->GetExpressionCollection(), {.Replacements = &Map});
					if (Data->Error) return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Unsupported});
				}
#endif
				for (size_t Index = 0; Index < Data->Parameters.size(); ++Index)
				{
					const auto& Definition = Data->Parameters[Index];
					if (Definition.GetType() != EMaterialParameterType::Texture) continue;
					auto& Texture = Definition.Value.GetTexture().Texture;
					if (const auto* Entry = Map.Find(Texture.Get()))
					{
						if (Entry->Replacement && !Cast<DTexture>(Entry->Replacement))
							return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Unsupported});
						if (Data == Material->CachedExpressionData)
						{
							Data = std::make_shared<FMaterialCachedExpressionData>(*Data);
#if DURIN_WITH_EDITOR
							Data->Captures.clear();
#endif
						}
						auto& Value = Data->Parameters[Index].Value.GetTexture();
						Value.Texture = Cast<DTexture>(Entry->Replacement);
						if (!Value.IsValid()) return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Unsupported});
					}
				}
				if (Data != Material->CachedExpressionData) Writes.push_back({TStrongObjectPtr<DMaterial>(Material), Material->CachedExpressionData, std::move(Data)});
			}
			return {};
		}
		auto Validate() const -> bool override
		{
			const auto& Records = GetBufferVisualizationData().Records;
			for (const auto& Write : VisualizationWrites)
				if (Write.Index >= Records.size() || Records[Write.Index].Material.Get() != Write.Before) return false;
			return Private::GetMaterialDependencyIndex().Revision == DependencyRevision && std::ranges::all_of(Writes, [](const auto& Write) {
				return Write.Owner.Get() && Write.Owner->CachedExpressionData == Write.Before;
			}) && std::ranges::all_of(CollectionWrites, [](const auto& Write) {
				if (!Write.Owner.Get() || Write.Owner->States.size() != Write.StateCount) return false;
				const auto State = Write.Owner->States.find(Write.Id);
				return State != Write.Owner->States.end() && State->second.Collection.Get() == Write.Before;
			});
		}
		auto CoversNativeReferences(const DObject& Owner) const -> bool override
		{
			return std::ranges::any_of(Writes, [&](const auto& Write) { return Write.Owner.Get() == &Owner; })
				|| std::ranges::any_of(CollectionWrites, [&](const auto& Write) { return Write.Owner.Get() == &Owner; });
		}
		auto GetStrongReferenceCount(const DObject& Object) const -> uint32 override
		{
			return static_cast<uint32>(std::ranges::count(VisualizationWrites, &Object, &FVisualizationWrite::Before));
		}
		auto Commit() noexcept -> void override
		{
			for (auto& Write : VisualizationWrites)
				GetBufferVisualizationData().Records[Write.Index].Material = std::move(Write.After);
			for (auto& Write : Writes) Write.Owner->CachedExpressionData.swap(Write.After);
			for (auto& Write : CollectionWrites) Write.Owner->States.find(Write.Id)->second = std::move(Write.After);
			std::swap(Private::GetMaterialDependencyIndex(), *PreparedDependencies);
			bCommitted = true;
		}
		auto Abort() noexcept -> void override { Writes.clear(); VisualizationWrites.clear(); CollectionWrites.clear(); PreparedDependencies.reset(); }
		auto CanRetire() const -> bool override { return bCommitted; }
	};

	auto MakeMaterialReferenceReplacementParticipant() -> std::shared_ptr<IObjectReplacementParticipant>
	{
		return std::make_shared<FMaterialReferenceReplacementParticipant>();
	}
}
