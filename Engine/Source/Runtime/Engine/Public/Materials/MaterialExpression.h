#pragma once

#include "CoreMinimal.h"

#include "DObject/Object.h"
#include "DObject/ObjectPtr.h"
#include "EngineAPI.h"
#include "Materials/MaterialExpressionIO.h"
#if DURIN_WITH_EDITOR
#include "Materials/MaterialExpressionPins.h"
#endif

#include "MaterialExpression.gen.h"

namespace Durin
{
	struct FMaterialParameterMetadata;
	enum class EMaterialTextureReadMode : uint8;

#if DURIN_WITH_EDITOR
	enum class EMaterialExpressionSetParameterValueFlags : uint32
	{
		None = 0,
		SendPostEditChangeProperty = 1 << 0,
		NoUpdateExpressionGuid = 1 << 1,
		AssignGroupAndSortPriority = 1 << 2,
	};
	ENUM_CLASS_FLAGS(EMaterialExpressionSetParameterValueFlags);

	namespace MIR
	{
		class FEmitter;
	}
#endif

	DSTRUCT()
	struct FMaterialExpressionLayout
	{
		GENERATED_BODY()

		DPROPERTY()
		bool bAuthored = false;

		DPROPERTY()
		int32 X = 0;

		DPROPERTY()
		int32 Y = 0;

		DPROPERTY()
		std::string DisplayName;

		auto operator==(const FMaterialExpressionLayout&) const -> bool = default;
	};

#if DURIN_WITH_EDITOR
	struct FMaterialFunctionPort;

	struct FMaterialExpressionOutput
	{
		std::string_view Name;
		EMaterialProgramValueType Type;
		// Legacy selectors can differ from the ordinal passed to GetOutput.
		std::optional<int32> StoredIndex;
		FGuid PortId{};
		const FMaterialFunctionPort* FunctionPort = nullptr;
	};

	inline auto SingleMaterialOutput(int32 Index, EMaterialProgramValueType Type) -> std::optional<FMaterialExpressionOutput>
	{
		if (Index != 0) return {};
		return FMaterialExpressionOutput{.Name = {}, .Type = Type};
	}

	struct FMaterialExpressionInputInfo
	{
		std::string_view Name;
		std::optional<EMaterialProgramValueType> Type;
		bool bActive = true;
		bool bAllowImplicitCast = false;
		std::optional<int32> StoredIndex{};
		const FMaterialFunctionPort* FunctionPort = nullptr;
		// Overrides the creation catalog label while retaining the instance name.
		std::string_view CatalogAlias{};
		MaterialPins::FTypes AcceptedTypes = 0;

		ENGINE_API auto GetCatalogName() const -> std::string_view;
		ENGINE_API auto AcceptsType(EMaterialProgramValueType Source) const -> bool;
		ENGINE_API auto GetAcceptedValueTypes() const -> std::vector<EMaterialProgramValueType>;
	};
#endif

	// Package-internal expression identity. Family-specific state lives in derived types.
	DCLASS(Abstract, NoClassDefaultObject)
	class DMaterialExpression : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpression(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
		// Authored presentation. An unset layout uses the graph's default position.
		DPROPERTY(EditorOnly)
		FMaterialExpressionLayout EditorLayout;
#endif

		DPROPERTY()
		FGuid Id;

#if DURIN_WITH_EDITOR
		ENGINE_API auto PostInitProperties() -> void override;
		ENGINE_API auto PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		virtual auto GetTextureSampleInfo() const -> std::optional<FMaterialExpressionTextureSample> { return {}; }
		// A creation name opts the concrete class into reflection-based discovery.
		virtual auto GetCreationName() const -> std::string_view { return {}; }
		virtual auto GetCreationDescription() const -> std::string_view { return {}; }
		virtual auto GetMenuCategory() const -> std::string_view { return {}; }
		virtual auto GetKeywords() const -> std::string_view { return {}; }
		virtual auto RequiresAssetForCreation() const -> bool { return false; }
		virtual auto IsShownInPalette() const -> bool { return true; }
		virtual auto IsRegisteredForEditorCreation() const -> bool { return true; }
		ENGINE_API virtual auto IsAllowedIn(const DObject* MaterialOrFunction) const -> bool;
		virtual auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo { return {}; }
		virtual auto GetInputName(int32 Index) const -> std::string_view { return GetInputInfo(Index).Name; }
		// Borrows the retained value and connection at the expression's stored input index.
		ENGINE_API auto GetNumericInputDefault(int32 Index) const -> std::optional<FMaterialNumericInputView>;
		virtual auto GetScalarInputDefault(int32 Index) const -> const float* { return nullptr; }
		auto GetScalarInputDefault(int32 Index) -> float*
		{
			return const_cast<float*>(std::as_const(*this).GetScalarInputDefault(Index));
		}
		ENGINE_API auto FindNumericInput(const FMaterialExpressionInput& Input) const -> const FMaterialNumericInput*;
		auto FindNumericInput(const FMaterialExpressionInput& Input) -> FMaterialNumericInput*
		{
			return const_cast<FMaterialNumericInput*>(std::as_const(*this).FindNumericInput(Input));
		}
		using FStoredInputVisitor = std::function<void(uint32, FMaterialExpressionInput&)>;
		// Enumerates authored storage slots, including disconnected fields and retained bindings.
		// The callback must not change which slots exist during enumeration.
		ENGINE_API virtual auto VisitStoredInputs(const FStoredInputVisitor& Visit) -> void;
		// Query indices describe the current instance. Persisted links may use other selectors.
		ENGINE_API virtual auto GetInput(int32 Index) -> FMaterialExpressionInput*;
		auto GetInput(int32 Index) const -> const FMaterialExpressionInput*
		{
			return const_cast<DMaterialExpression*>(this)->GetInput(Index);
		}
		virtual auto GetInputValueType(int32 Index) const -> std::optional<EMaterialProgramValueType> { return GetInputInfo(Index).Type; }
		ENGINE_API virtual auto IsInputConnectionRequired(int32 Index) const -> bool;
		virtual auto GetTextureSampleReadMode() -> EMaterialTextureReadMode* { return nullptr; }
		virtual auto GetOutputs() const -> std::span<const FMaterialExpressionOutput> { return {}; }
		virtual auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
		{
			const auto Outputs = GetOutputs();
			if (Index < 0 || static_cast<size_t>(Index) >= Outputs.size()) return {};
			return Outputs[Index];
		}
		auto GetOutputValueType(int32 Index) const -> std::optional<EMaterialProgramValueType>
		{
			if (const auto Output = GetOutput(Index)) return Output->Type;
			return {};
		}
		virtual auto SetParameterValue(const FName& Name, const FMaterialParameterMetadata& Meta,
			EMaterialExpressionSetParameterValueFlags Flags = EMaterialExpressionSetParameterValueFlags::None) -> bool { return false; }
		virtual auto CanRenameNode() const -> bool { return false; }
		virtual auto GetEditableName() const -> std::string { return {}; }
		// Changes authored name only. The editor owns validation, transactions and publication.
		virtual auto SetEditableName(std::string NewName) -> void {}
		ENGINE_API auto PostTransacted(const FTransactionObjectEvent& Event) -> void override;
		auto PostEditUndo() -> void override {}
		virtual auto GetAuthoredInputCount() const -> uint32 { return static_cast<uint32>(FixedInputs.size()); }

		// Native plugin function body, resolved on the game thread during capture.
		virtual auto GetShaderFunctionSource() const -> std::string_view { return {}; }

		// Emits this node once per graph invocation and registers all of its outputs.
		ENGINE_API virtual auto Build(MIR::FEmitter& Emitter) const -> void = 0;

	private:
		// Addresses of reflected fixed fields remain valid for the lifetime of this object.
		struct FFixedInput
		{
			FMaterialExpressionInput* Connection;
			FMaterialNumericInput* Numeric;
		};
		std::vector<FFixedInput> FixedInputs;
#endif
	};

#if DURIN_WITH_EDITOR
	// Compare semantic fields across independently owned graphs using node identities.
	ENGINE_API auto HaveSameMaterialExpressionFields(DMaterialExpression& Left, DMaterialExpression& Right) -> bool;

	inline auto FindMaterialExpression(std::span<const TObjectPtr<DMaterialExpression>> Nodes, const FGuid& Id) -> DMaterialExpression*
	{
		const auto It = std::ranges::find_if(Nodes, [&](const auto& Node) { return Node && Node->Id == Id; });
		return It != Nodes.end() ? It->Get() : nullptr;
	}
#endif
	// The asset owns every expression referenced by this collection.
	DSTRUCT()
	struct FMaterialExpressionCollection
	{
		GENERATED_BODY()

		DPROPERTY()
		std::vector<TObjectPtr<DMaterialExpression>> Expressions;
	};
}
