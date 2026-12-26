#include "Materials/MaterialObjectValidation.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialCustomVersion.h"
#include "MaterialExpressionOwnership.h"
#include "Asset/Load.h"

#include "DObject/Property.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialExpressionParameter.h"
#include "DObject/Archive.h"
#include "DObject/Package.h"
#include "Threading/RunnableThread.h"

namespace Durin
{

	static auto DeriveSignature(const auto& Expressions, std::unordered_map<FGuid, size_t>* TerminalIndices = nullptr)
		-> FMaterialFunctionSignature
	{
		FMaterialFunctionSignature Result;
		for (size_t Index = 0; Index < Expressions.size(); ++Index)
		{
			const DMaterialExpression* Expression = Expressions[Index];
			if (const auto* Input = Cast<DMaterialExpressionFunctionInput>(Expression))
			{
				Result.Inputs.push_back(Input->Port);
				if (TerminalIndices) TerminalIndices->emplace(Input->Port.Id, Index);
			}
			else if (const auto* Output = Cast<DMaterialExpressionFunctionOutput>(Expression))
			{
				Result.Outputs.push_back(Output->Port);
				if (TerminalIndices) TerminalIndices->emplace(Output->Port.Id, Index);
			}
		}
		return Result;
	}

	auto DeriveMaterialFunctionSignature(std::span<DMaterialExpression* const> Expressions) -> FMaterialFunctionSignature
	{
		return DeriveSignature(Expressions);
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialFunction::FindTerminal(FGuid PortId) const -> DMaterialExpression*
	{
		GetFunctionSignature();
		const auto Found = CachedTerminalIndices.find(PortId);
		const auto& Expressions = GetExpressionCollection().Expressions;
		if (Found == CachedTerminalIndices.end() || Found->second >= Expressions.size()) return nullptr;
		return Expressions[Found->second].Get();
	}

	auto DMaterialFunction::FindInputPort(FGuid PortId) const -> const FMaterialFunctionPort*
	{
		const auto* Input = Cast<DMaterialExpressionFunctionInput>(FindTerminal(PortId));
		return Input && Input->Port.Id == PortId ? &Input->Port : nullptr;
	}

	auto DMaterialFunction::FindOutputTerminal(FGuid PortId) const -> DMaterialExpressionFunctionOutput*
	{
		auto* Output = Cast<DMaterialExpressionFunctionOutput>(FindTerminal(PortId));
		return Output && Output->Port.Id == PortId ? Output : nullptr;
	}

	auto DMaterialFunction::InvalidateSignature() -> bool
	{
		const auto Previous = std::move(CachedSignature);
		bSignatureCached = false;
		return GetFunctionSignature() != Previous;
	}
#endif

	auto DMaterialFunction::GetFunctionSignature() const -> const FMaterialFunctionSignature&
	{
#if DURIN_WITH_EDITORONLY_DATA
		if (!bSignatureCached)
		{
			CachedTerminalIndices.clear();
			CachedSignature = DeriveSignature(GetExpressionCollection().Expressions, &CachedTerminalIndices);
			bSignatureCached = true;
		}
#endif
		return CachedSignature;
	}

	auto DMaterialFunction::PostLoad() -> void
	{
		Super::PostLoad();
		bSignatureCached = false;
#if DURIN_WITH_EDITORONLY_DATA
		if (GetConstructionPurpose() != EObjectConstructionPurpose::Duplication || !HasAnyObjectFlags(EObjectFlags::Transient))
			for (const auto& Expression : GetExpressionCollection().Expressions)
				if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get())) Call->UpdateFromFunctionResource(false);
		GraphChanges.Publish(*this);
#endif
	}

	auto DMaterialFunction::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (Context.bCooked) return {};
#if DURIN_WITH_EDITORONLY_DATA
		if (!IsValid(GetEditorOnlyData()) || GetEditorOnlyData()->GetOuter() != this)
			return RejectLoadedObjectGraph(GetObjectPath(), "Material function requires DMaterialFunctionInterface::EditorOnlyData to reference an editor-data object owned by the function.");
		const auto OwnershipError = Private::ValidateExpressionOwnership(*this, GetExpressionCollection());
		if (!OwnershipError) return RejectMaterialObjectGraph(GetObjectPath(), {{.Message = OwnershipError.error()}});
		auto Validation = FMaterialExpressionEditing::ValidateStorage(*this, GetExpressionCollection());
		if (!Validation)
		{
			return RejectMaterialObjectGraph(GetObjectPath(), std::move(Validation.Diagnostics));
		}
		return {};
#else
		return RejectLoadedObjectGraph(GetObjectPath(),
			"Authored material functions require editor-only data support.");
#endif
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto Private::ValidateFunctionStorage(std::span<DMaterialExpression* const> Expressions) -> FMaterialProgramValidationResult
	{
		if (Expressions.size() > MaterialProgramMaxNodeCount)
			return {.Diagnostics = {{.Message = "Function graph exceeds the node limit."}}};
		std::unordered_set<FGuid> Ids;
		for (auto* Expression : Expressions)
		{
			if (!IsValid(Expression) || !Expression->Id.IsValid() || !Ids.insert(Expression->Id).second)
				return {.Diagnostics = {{.Message = "Expression identities must be valid and unique."}}};
			if (Cast<DMaterialExpressionParameter>(Expression))
				return {.Diagnostics = {{.Message = "Functions cannot own root parameters."}}};
		}
		return ValidateMaterialFunctionSignature(DeriveSignature(Expressions));
	}

	auto DMaterialFunction::SetFunctionExpressions(std::span<DMaterialExpression* const> Expressions) -> FMaterialProgramValidationResult
	{
		check(IsInGameThread());
		auto* Data = GetEditorOnlyData();
		if (!Data) return {.Diagnostics = {{.Message = "Material function editor data is unavailable."}}};
		auto Result = Private::ValidateFunctionStorage(Expressions);
		if (!Result) return Result;
		Result = Private::ReplaceOwnedExpressions(*this, Data->ExpressionCollection, Expressions);
		if (!Result) return Result;
		const bool SignatureChanged = InvalidateSignature();
		StateId = FGuid::NewGuid();
		Revision = Revision == std::numeric_limits<uint64>::max() ? 1 : Revision + 1;
		NotifyMaterialFunctionChanged(*this, SignatureChanged);
		MarkPackageDirty();
		GraphChanges.Publish(*this);
		return Result;
	}
#endif

	auto DMaterialFunction::Serialize(FArchive& Ar) -> void
	{
		if (!FMaterialGraphVersion::Serialize(Ar) || !FMaterialFunctionVersion::Serialize(Ar)) return;
		Super::Serialize(Ar);
		if (!Ar.IsError() && !IsTemplateObject() && Ar.IsSaving() && Ar.GetPurpose() == EArchivePurpose::AuthoredPackage)
		{
			const auto Validation = ValidateLoadedObjectGraph({});
			if (!Validation)
			{
				if (auto* ObjectArchive = dynamic_cast<FObjectArchive*>(&Ar)) ObjectArchive->FailValidation(Validation.error());
				else Ar.Fail(EArchiveFailureCode::InvalidData, ToString(Validation.error()));
			}
		}
	}

	namespace
	{
		auto AdvanceFunctionRevision(uint64& Revision) -> void
			{ Revision = Revision == std::numeric_limits<uint64>::max() ? 1 : Revision + 1; }
	}

	DMaterialFunctionInterface::DMaterialFunctionInterface(const FObjectInitializer& Initializer)
		: Super(Initializer) {}

	auto DMaterialFunctionInterface::PostInitProperties() -> void
	{
		Super::PostInitProperties();
#if DURIN_WITH_EDITORONLY_DATA
		const auto Purpose = GetConstructionPurpose();
		if (IsTemplateObject() || Purpose == EObjectConstructionPurpose::AssetLoad
			|| Purpose == EObjectConstructionPurpose::Duplication || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		const auto Flags = EObjectFlags::Transactional | (GetObjectFlags() & EObjectFlags::Transient);
		EditorOnlyData = NewObject<DMaterialFunctionInterfaceEditorOnlyData>(GetEditorOnlyDataClass(), this, "EditorOnlyData", Flags);
#endif
	}

	DMaterialFunction::DMaterialFunction(const FObjectInitializer& Initializer)
		: Super(Initializer), StateId(IsTemplateConstructionPurpose(Initializer.Purpose)
			|| Initializer.Purpose == EObjectConstructionPurpose::AssetLoad ? FGuid{} : FGuid::NewGuid()) {}

	auto DMaterialFunction::GetStateId() const -> FGuid
	{
		return StateId;
	}

	auto DMaterialFunction::PostInitProperties() -> void
	{
		Super::PostInitProperties();
#if DURIN_WITH_EDITORONLY_DATA
		if (!GetEditorOnlyData()) return;
		auto* Input = NewObject<DMaterialExpressionFunctionInput>(this, "FunctionInput");
		auto* Output = NewObject<DMaterialExpressionFunctionOutput>(this, "FunctionOutput");
		Input->Id = FGuid::NewGuid();
		Input->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::MaterialAttributes,
			.Name = "Surface", .Default = {.Kind = EMaterialFunctionDefaultKind::MaterialAttributes}};
		Output->Id = FGuid::NewGuid();
		Output->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::MaterialAttributes, .Name = "Surface"};
		Output->Source = {Input};
		Input->EditorLayout = {.bAuthored = true};
		Output->EditorLayout = {.bAuthored = true, .X = 320};
		GetEditorOnlyData()->ExpressionCollection.Expressions = {Input, Output};
#endif
	}

	auto DMaterialFunction::GetFunctionDependencies() const
		-> std::vector<TObjectPtr<DMaterialFunctionInterface>>
	{
		check(IsInGameThread());
		std::vector<TObjectPtr<DMaterialFunctionInterface>> Dependencies;
#if DURIN_WITH_EDITORONLY_DATA
		for (const auto& Expression : GetExpressionCollection().Expressions)
			if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()); Call && Call->Function
				&& !std::ranges::contains(Dependencies, Call->Function)) Dependencies.push_back(Call->Function);
#endif

		return Dependencies;
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialFunction::GetFunctionPresentation() const -> FMaterialFunctionPresentation
	{
		return {.Nodes = Private::CollectExpressionLayout(GetExpressionCollection()).Nodes};
	}

	auto DMaterialFunction::SetFunctionPresentation(FMaterialFunctionPresentation Candidate) -> bool
	{
		check(IsInGameThread());
		if (Candidate.SchemaVersion != CurrentMaterialFunctionPresentationSchemaVersion) return false;
		if (!Private::ApplyExpressionLayout(GetExpressionCollection(), {.Nodes = std::move(Candidate.Nodes)})) return true;
		MarkPackageDirty();
		GraphChanges.PublishPresentation(*this);
		return true;
	}
#endif

	auto DMaterialFunction::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		if ((Event.Origin == EPropertyChangeOrigin::Undo || Event.Origin == EPropertyChangeOrigin::Redo)
			&& Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("ExpressionCollection")) return;
		Super::PostEditChangeProperty(Event);
#if DURIN_WITH_EDITORONLY_DATA
		if (Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("ExpressionCollection"))
		{
			if (Event.ChangeType & EPropertyChangeType::Interactive) return;
			const bool SignatureChanged = InvalidateSignature();
			StateId = FGuid::NewGuid();
			AdvanceFunctionRevision(Revision);
			NotifyMaterialFunctionChanged(*this, SignatureChanged);
		}
		GraphChanges.Publish(*this);
#endif
	}
}
