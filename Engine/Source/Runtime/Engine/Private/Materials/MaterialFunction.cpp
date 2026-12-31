#include "Materials/MaterialObjectValidation.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialCustomVersion.h"
#include "MaterialExpressionOwnership.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Serialization/MemoryArchive.h"
#include "DObject/Class.h"
#include "Asset/Load.h"

#include "DObject/Property.h"
#include "Materials/MaterialExpressionEditing.h"
#include "DObject/Archive.h"
#include "DObject/Package.h"
#include "Threading/RunnableThread.h"

namespace Durin
{

#if DURIN_WITH_EDITORONLY_DATA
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

	auto DMaterialFunction::FindTerminal(FGuid PortId) const -> DMaterialExpression*
	{
		GetFunctionSignature();
		const auto Found = CachedTerminalIndices.find(PortId);
		const auto& Expressions = GetExpressionCollection().Expressions;
		if (Found == CachedTerminalIndices.end() || Found->second >= Expressions.size()) return nullptr;
		return Expressions[Found->second].Get();
	}

	auto DMaterialFunction::FindInputTerminal(FGuid PortId) const -> DMaterialExpressionFunctionInput*
	{
		auto* Input = Cast<DMaterialExpressionFunctionInput>(FindTerminal(PortId));
		return Input && Input->Port.Id == PortId ? Input : nullptr;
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

	auto DMaterialFunction::GetFunctionSignature() const -> const FMaterialFunctionSignature&
	{
		if (!bSignatureCached)
		{
			CachedTerminalIndices.clear();
			CachedSignature = DeriveSignature(GetExpressionCollection().Expressions, &CachedTerminalIndices);
			bSignatureCached = true;
		}
		return CachedSignature;
	}

	// Compare edits within this process only. The persisted StateId remains the shader dependency.
	static auto CaptureFunctionStructure(const FMaterialExpressionCollection& Body) -> std::optional<FXxHash128>
	{
		FByteBuffer DataStorage;
		FMemoryWriter Data(DataStorage);
		for (const auto& Node : Body.Expressions)
		{
			if (!Node) return {};
			Data.WriteString(Node->GetClass()->GetQualifiedName().ToString());
			const auto* Parameter = Cast<DMaterialExpressionParameter>(Node.Get());
			if (Parameter)
			{
				const auto Definition = Parameter->GetParameterValue().value();
				Data.WriteGuid(Definition.Id);
				Data.WriteString(Definition.Name.ToString());
				Data.WriteInteger<uint8>(static_cast<uint8>(Definition.GetType()));
				if (Definition.GetType() == EMaterialParameterType::Texture)
					Data.WriteInteger<uint8>(static_cast<uint8>(Definition.Value.GetTexture().Dimension));
			}
			bool bValid = true;
			Node->GetClass()->ForEachProperty([&](FProperty* Property) {
				const auto Name = Property->NamePrivate;
				if (!bValid || Name == "EditorLayout") return;
				if (Parameter && (Name == "Metadata" || Name == "DefaultValue" || Name == "bHasRange"
					|| Name == "MinimumValue" || Name == "MaximumValue")) return;
				for (uint32 Index = 0; Index < Property->GetArrayDim(); ++Index)
				{
					FPropertyValueSnapshotPayload Field;
					if (!CapturePropertyValuePayload(Property, Node.Get(), Index, Field)) { bValid = false; return; }
					Data.WriteVarUInt(Field.GetBytes().size());
					Data.WriteBytes(Field.GetBytes());
					// Replacement duplicates the body. Links retain their node IDs across that copy.
					Data.WriteVarUInt(Field.GetReferencedObjectKeys().size());
					for (const auto& Key : Field.GetReferencedObjectKeys())
					{
						const auto* Object = Key.ResolveObjectPtr();
						if (const auto* Source = Cast<DMaterialExpression>(Object)) Data.WriteGuid(Source->Id);
						else if (Object) Data.WriteString(Object->GetObjectPath());
						else { bValid = false; return; }
					}
				}
			});
			if (!bValid) return {};
		}
		if (Data.IsError()) return {};
		return FXxHash128::HashBuffer(DataStorage);
	}

	auto DMaterialFunction::PostLoad() -> void
	{
		Super::PostLoad();
		bSignatureCached = false;
		if (GetConstructionPurpose() != EObjectConstructionPurpose::Duplication || !HasAnyObjectFlags(EObjectFlags::Transient))
			for (const auto& Expression : GetExpressionCollection().Expressions)
				if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get())) Call->RefreshFunctionBindings();
		GetFunctionSignature();
		PublishedStructure = CaptureFunctionStructure(GetExpressionCollection());
		GraphChanges.Publish();
	}

	auto DMaterialFunction::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (Context.bCooked) return {};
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
	}

	auto Private::ValidateFunctionPorts(const FMaterialExpressionCollection& Collection) -> FMaterialProgramValidationResult
	{
		return ValidateMaterialFunctionSignature(DeriveSignature(Collection.Expressions));
	}

	auto DMaterialFunction::SetFunctionExpressions(std::span<DMaterialExpression* const> Expressions) -> FMaterialProgramValidationResult
	{
		check(IsInGameThread());
		auto* Data = GetEditorOnlyData();
		if (!Data) return {.Diagnostics = {{.Message = "Material function editor data is unavailable."}}};
		FMaterialExpressionCollection Candidate;
		for (auto* Expression : Expressions) Candidate.Expressions.emplace_back(Expression);
		const auto CandidateData = Private::BuildCachedExpressionData(*this, Candidate);
		if (CandidateData->Error) return {.Diagnostics = {*CandidateData->Error}};
		auto Result = Private::ReplaceOwnedExpressions(*this, Data->ExpressionCollection, Expressions);
		if (!Result) return Result;
		NotifyMaterialFunctionChanged(*this, RecordBodyChange());
		MarkPackageDirty();
		GraphChanges.Publish();
		return Result;
	}
#endif

	auto DMaterialFunction::Serialize(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		if (!FMaterialGraphVersion::Serialize(Ar) || !FMaterialFunctionVersion::Serialize(Ar)) return;
		Super::Serialize(Record);
#if DURIN_WITH_EDITORONLY_DATA
		if (!Ar.IsError() && !IsTemplateObject() && Ar.IsSaving() && Ar.GetPurpose() == EArchivePurpose::AuthoredPackage)
		{
			const auto Validation = ValidateLoadedObjectGraph({});
			if (!Validation)
			{
				if (auto* ObjectArchive = dynamic_cast<FObjectArchive*>(&Ar)) ObjectArchive->FailValidation(Validation.error());
				else Ar.Fail(EArchiveFailureCode::InvalidData, ToString(Validation.error()));
			}
		}
#endif
	}

#if DURIN_WITH_EDITORONLY_DATA
	namespace
	{
		auto AdvanceFunctionRevision(uint64& Revision) -> void
			{ Revision = Revision == std::numeric_limits<uint64>::max() ? 1 : Revision + 1; }
	}
#endif

	DMaterialFunctionInterface::DMaterialFunctionInterface(const FObjectInitializer& Initializer)
		: Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialFunctionInterface::PostInitProperties() -> void
	{
		Super::PostInitProperties();
		const auto Purpose = GetConstructionPurpose();
		if (IsTemplateObject() || Purpose == EObjectConstructionPurpose::AssetLoad
			|| Purpose == EObjectConstructionPurpose::Duplication || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		const auto Flags = EObjectFlags::Transactional | (GetObjectFlags() & EObjectFlags::Transient);
		EditorOnlyData = NewObject<DMaterialFunctionInterfaceEditorOnlyData>(GetEditorOnlyDataClass(), this, "EditorOnlyData", Flags);
	}
#endif

	DMaterialFunction::DMaterialFunction(const FObjectInitializer& Initializer)
		: Super(Initializer), StateId(IsTemplateConstructionPurpose(Initializer.Purpose)
			|| Initializer.Purpose == EObjectConstructionPurpose::AssetLoad ? FGuid{} : FGuid::NewGuid()) {}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialFunction::GetStateId() const -> FGuid
	{
		return StateId;
	}

	auto DMaterialFunction::PostInitProperties() -> void
	{
		Super::PostInitProperties();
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
	}

	auto DMaterialFunction::GetFunctionDependencies() const
		-> std::vector<TObjectPtr<DMaterialFunctionInterface>>
	{
		check(IsInGameThread());
		std::vector<TObjectPtr<DMaterialFunctionInterface>> Dependencies;
		for (const auto& Expression : GetExpressionCollection().Expressions)
			if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()); Call && Call->Function
				&& !std::ranges::contains(Dependencies, Call->Function)) Dependencies.push_back(Call->Function);

		return Dependencies;
	}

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
		GraphChanges.Publish(EMaterialGraphChange::Layout);
		return true;
	}

	auto DMaterialFunction::RecordBodyChange() -> EMaterialFunctionChange
	{
		const bool SignatureChanged = InvalidateSignature();
		const auto Structure = CaptureFunctionStructure(GetExpressionCollection());
		const bool ShaderChanged = SignatureChanged || !Structure || Structure != PublishedStructure;
		PublishedStructure = Structure;
		if (ShaderChanged) StateId = FGuid::NewGuid();
		AdvanceFunctionRevision(Revision);
		if (SignatureChanged) return EMaterialFunctionChange::Signature;
		return ShaderChanged ? EMaterialFunctionChange::Body : EMaterialFunctionChange::Parameters;
	}

	auto DMaterialFunction::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		if ((Event.Origin == EPropertyChangeOrigin::Undo || Event.Origin == EPropertyChangeOrigin::Redo)
			&& Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("ExpressionCollection")) return;
		Super::PostEditChangeProperty(Event);
		if (Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("ExpressionCollection"))
		{
			if (Event.ChangeType & EPropertyChangeType::Interactive) return;
			NotifyMaterialFunctionChanged(*this, RecordBodyChange());
		}
		GraphChanges.Publish();
	}
#endif
}
