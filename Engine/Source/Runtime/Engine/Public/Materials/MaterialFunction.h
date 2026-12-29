#pragma once

#include "CoreMinimal.h"
#include "Hash/XxHash.h"
#include "Serialization/StructuredArchive.h"
#include "Materials/MaterialExpression.h"

#include "Materials/MaterialFunctionInterface.h"

#include "Materials/MaterialGraphChanges.h"

#include "MaterialFunction.gen.h"

namespace Durin
{
	class DMaterialExpressionFunctionInput;
	class DMaterialExpressionFunctionOutput;

	DCLASS()
	class DMaterialFunctionEditorOnlyData : public DMaterialFunctionInterfaceEditorOnlyData
	{
		GENERATED_BODY()
	public:
		explicit DMaterialFunctionEditorOnlyData(const FObjectInitializer& Initializer) : Super(Initializer) {}
#if DURIN_WITH_EDITORONLY_DATA
		ENGINE_API auto PostEditUndo() -> void override;
		ENGINE_API auto PostTransacted(const FTransactionObjectEvent& Event) -> void override;
	private:
		friend class DMaterialFunction;
		friend struct FMaterialExpressionEditing;
		DPROPERTY(EditorOnly, AlwaysSerialize)
		FMaterialExpressionCollection ExpressionCollection;
#endif
	};

	// Owns the editable function graph and presentation; rendering consumes detached expansion.
	DCLASS()
	class DMaterialFunction : public DMaterialFunctionInterface
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMaterialFunction(const FObjectInitializer& Initializer);
		ENGINE_API auto Serialize(FStructuredArchive::FRecord& Record) -> void override;
#if DURIN_WITH_EDITORONLY_DATA
		ENGINE_API auto GetFunctionSignature() const -> const FMaterialFunctionSignature& override;
		ENGINE_API auto GetFunctionDependencies() const
			-> std::vector<TObjectPtr<DMaterialFunctionInterface>> override;
		ENGINE_API auto GetStateId() const -> FGuid;
		auto GetFunctionRevision() const -> uint64 override { return Revision; }
		auto GetEditorOnlyData() -> DMaterialFunctionEditorOnlyData* override { return Cast<DMaterialFunctionEditorOnlyData>(Super::GetEditorOnlyData()); }
		auto GetEditorOnlyData() const -> const DMaterialFunctionEditorOnlyData* override { return Cast<DMaterialFunctionEditorOnlyData>(Super::GetEditorOnlyData()); }
		auto GetExpressionCollection() const -> const FMaterialExpressionCollection& {
			static const FMaterialExpressionCollection Empty;
			const auto* Data = GetEditorOnlyData();
			return Data ? Data->ExpressionCollection : Empty;
		}
		ENGINE_API auto FindInputTerminal(FGuid PortId) const -> DMaterialExpressionFunctionInput*;
		ENGINE_API auto FindOutputTerminal(FGuid PortId) const -> DMaterialExpressionFunctionOutput*;
		[[nodiscard]] ENGINE_API auto SetFunctionExpressions(std::span<DMaterialExpression* const> Expressions) -> FMaterialProgramValidationResult;
		ENGINE_API auto GetFunctionPresentation() const -> FMaterialFunctionPresentation;
		// Position-only edits never advance the semantic dependency revision.
		ENGINE_API auto SetFunctionPresentation(FMaterialFunctionPresentation Candidate) -> bool;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		ENGINE_API auto PostInitProperties() -> void override;
		ENGINE_API auto PostLoad() -> void override;
		ENGINE_API auto ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError> override;
		auto GetGraphChanges() -> FMaterialGraphChangeSource& { return GraphChanges; }
#endif

	private:
		friend struct FMaterialExpressionEditing;
#if DURIN_WITH_EDITORONLY_DATA
		auto FindTerminal(FGuid PortId) const -> DMaterialExpression*;
		auto InvalidateSignature() -> bool;
		friend ENGINE_API auto NotifyMaterialFunctionChanged(const DMaterialFunctionInterface&, EMaterialFunctionChange) -> void;
		auto RecordBodyChange() -> EMaterialFunctionChange;
		std::optional<FXxHash128> PublishedStructure;
		mutable std::unordered_map<FGuid, size_t> CachedTerminalIndices;
		FMaterialGraphChangeSource GraphChanges;
		uint64 LastGraphReplayOperation = 0;

		// Read-only projection; never serialized or independently edited.
		uint64 Revision = 1;
		mutable FMaterialFunctionSignature CachedSignature;
		mutable bool bSignatureCached = false;

		auto GetEditorOnlyDataClass() const -> DClass* override { return DMaterialFunctionEditorOnlyData::StaticClass(); }
#endif

		DPROPERTY(AlwaysSerialize)
		FGuid StateId;
	};
}
