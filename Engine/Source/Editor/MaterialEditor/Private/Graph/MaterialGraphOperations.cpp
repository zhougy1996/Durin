#include "MaterialGraphEditInternals.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Materials/Material.h"
#include "Graph/MaterialEditingOperations.h"
#include "MaterialGraphCommands.h"
#include "MaterialExpressionParameters.h"
#include "Asset/Asset.h"

#include "Graph/MaterialGraphValueTypes.h"

namespace Durin::MaterialEditor
{
	using namespace GraphEditInternals;

	auto FormatMaterialGraphCommandResult(const FMaterialGraphCommandResult& Result) -> std::string
	{
		if (Result) return {};
		std::string Message = Result.Message;
		if (!Result.Diagnostics.empty())
		{
			if (!Message.empty()) Message += " ";
			Message += Result.Diagnostics.front().Message;
		}
		return Message.empty() ? "The material graph command failed." : Message;
	}

	auto MaterialEditing::SurfaceTextureOutput(const DMaterial& Material, EMaterialProperty Property) -> std::optional<EMaterialSampleOutput>
	{
		if (!Material.GetNumericInputForProperty(Property)) return {};
		using P = EMaterialProperty;
		switch (Property)
		{
		case P::MP_Normal: case P::MP_BaseColor: case P::MP_EmissiveColor: return EMaterialSampleOutput::RGB;
		case P::MP_Metallic: return EMaterialSampleOutput::B;
		case P::MP_Roughness: return EMaterialSampleOutput::G;
		case P::MP_Opacity: return EMaterialSampleOutput::A;
		case P::MP_AmbientOcclusion: case P::MP_OpacityMask: case P::MP_Specular:
		case P::MP_ClearCoat: case P::MP_ClearCoatRoughness: case P::MP_Refraction: return EMaterialSampleOutput::R;
		default: return {}; // The compact sample uses implicit pixel derivatives.
		}
	}

	namespace GraphEditInternals
	{
		auto UniqueParameterName(DObject& Owner, std::string_view BaseName) -> FName
		{
			const auto* Material = Cast<DMaterial>(&Owner);
			const auto Taken = [&](FName Name) {
				if (Material) return std::ranges::contains(Material->GetParameterDefinitions(), Name, &FMaterialParameterDefinition::Name);
				return std::ranges::any_of(FMaterialExpressionEditing::GetExpressions(Owner), [Name](const auto& Node) {
					const auto* Parameter = Cast<DMaterialExpressionParameter>(Node.Get());
					return Parameter && Parameter->Metadata.Name == Name;
				});
			};
			FName Name(BaseName);
			for (uint32 Suffix = 1; Taken(Name); ++Suffix)
				Name = FName(std::format("{}{}", BaseName, Suffix));
			return Name;
		}

		auto InitializeParameter(DMaterialExpressionParameter& Parameter, DObject& Owner, std::string_view BaseName) -> void
		{
			auto& Metadata = Parameter.Metadata;
			Metadata.Id = FGuid::NewGuid();
			Metadata.Name = UniqueParameterName(Owner, BaseName);
			Metadata.DisplayName = Metadata.Name.ToString();
		}

		auto ResolveParameterExpression(std::span<const TObjectPtr<DMaterialExpression>> Expressions,
			DMaterialExpressionParameter& Parameter, const DMaterialExpressionParameter* Previous,
			std::vector<DMaterialExpression*>* Peers) -> FMaterialGraphCommandResult
		{
			auto Definition = Parameter.GetParameterDefinition();
			const auto Validation = ValidateMaterialParameterDefinitions(std::span(&Definition, 1));
			if (!Validation) return RejectCommand("The parameter definition is invalid. " + std::format("{} [parameter {}]", GetMaterialParameterErrorText(Validation.Error), Validation.ParameterId.ToString()));
			const bool bEditingShared = Previous && Previous->Metadata.Name == Definition.Name
				&& Previous->Metadata.Id == Definition.Id;
			if (bEditingShared)
			{
				check(Peers);
				for (const auto& Expression : Expressions)
					if (auto* Peer = Cast<DMaterialExpressionParameter>(Expression.Get()); Peer && Peer->Id != Parameter.Id
						&& Peer->Metadata.Id == Definition.Id)
					{
						const auto Existing = Peer->GetParameterDefinition();
						if (Existing.Type != Definition.Type)
							return RejectCommand("Shared parameter types must match; use a new parameter name to change type.");
						if (const auto Sample = Peer->GetTextureSampleInfo(); Sample && Sample->Dimension != Definition.Value.GetTexture().Dimension)
							return RejectCommand("A sample sharing this parameter requires its current texture dimension.");
						if (Existing != Definition) Peers->push_back(Peer);
					}
				return {};
			}
			for (const auto& Expression : Expressions)
				if (const auto* Peer = Cast<DMaterialExpressionParameter>(Expression.Get()); Peer && Peer->Id != Parameter.Id
					&& Peer->Metadata.Name == Definition.Name && Peer->GetParameterDefinition().Type == Definition.Type)
				{
					if (const auto Applied = Parameter.SetParameterDefinition(Peer->GetParameterDefinition()); !Applied)
						return RejectCommand("Incompatible shared parameter. " + Applied.error());
					return {};
				}
			if (Previous && Previous->Metadata.Name != Definition.Name)
			{
				Parameter.Metadata.Id = FGuid::NewGuid();
				if (Parameter.Metadata.DisplayName == Previous->Metadata.Name.ToString())
					Parameter.Metadata.DisplayName = Parameter.Metadata.Name.ToString();
			}
			return {};
		}

		auto MakeParameterExpression(const FMaterialParameterDefinition& InputDefinition) -> FParameterExpressionResult
		{
			auto Definition = InputDefinition;
			if (Definition.Type != Definition.Value.GetType())
				return {.Message = "The parameter type and default value disagree."};
			if (Definition.Type == EMaterialParameterType::Vector2 || Definition.Type == EMaterialParameterType::Vector)
			{
				Definition.Value = MakeParameterValue(EMaterialProgramValueType::Float4, ReadParameterLiteral(Definition.Value));
				Definition.Type = EMaterialParameterType::Vector4;
			}
			if (const auto Validation = ValidateMaterialParameterDefinitions(std::span(&Definition, 1)); !Validation)
				return {.Message = "The normalized parameter definition is invalid. " + std::format("{} [parameter {}]", GetMaterialParameterErrorText(Validation.Error), Validation.ParameterId.ToString())};
			TStrongObjectPtr<DMaterialExpressionParameter> Result;
			switch (Definition.Type)
			{
			case EMaterialParameterType::Scalar:
			{
				auto* E = NewObject<DMaterialExpressionScalarParameter>();
				E->DefaultValue = Definition.Value.GetScalar();
				E->bHasRange = Definition.bHasRange; E->MinimumValue = Definition.MinimumValue; E->MaximumValue = Definition.MaximumValue;
				Result.Reset(E); break;
			}
			case EMaterialParameterType::Vector4:
			{
				auto* E = NewObject<DMaterialExpressionVector4Parameter>();
				E->DefaultValue = Definition.Value.GetVector4(); Result.Reset(E); break;
			}
			case EMaterialParameterType::Texture:
			{
				auto* E = NewObject<DMaterialExpressionTextureParameter>();
				const auto& Value = Definition.Value.GetTexture();
				E->DefaultValue = Value;
				E->TextureUsage = Definition.TextureUsage; Result.Reset(E); break;
			}
			default: return {.Message = "The parameter expression type is unsupported."};
			}
			Result->Id = FGuid::NewGuid();
			Result->Metadata = {Definition.Id, Definition.Name, Definition.DisplayName, Definition.GroupName,
				Definition.SortOrder, Definition.Presentation};
			return {.Expression = std::move(Result)};
		}
	}

	auto MaterialEditing::CreateParameter(DMaterial& Material, FMaterialParameterDefinition Definition, bool bShouldTransact)
		-> DMaterialExpressionParameter*
	{
		if (!CanApplyEditorEdit()) return nullptr;
		if (!Definition.Id.IsValid()) Definition.Id = FGuid::NewGuid();
		auto Candidate = Material.GetExpressionCollection();
		auto Created = MakeParameterExpression(Definition);
		if (!Created) return nullptr;
		auto Parameter = std::move(Created.Expression);
		if (!ResolveParameterExpression(Candidate.Expressions, *Parameter)) return nullptr;
		SetNodeLayout(*Parameter, 0, 0);
		Candidate.Expressions.emplace_back(Parameter.Get());
		auto Result = CommitGraphEdit(Material, bShouldTransact, "Create Parameter", Candidate);
		if (!Result) return nullptr;
		return Parameter.Get();
	}

	auto MaterialEditing::SetParameterDefault(DMaterial& Material, FGuid Id, const FMaterialParameterValue& Value, bool bShouldTransact)
		-> FMaterialGraphCommandResult
	{
		const auto* Definition = Material.FindParameterDefinition(Id);
		if (!Definition) return RejectCommand("The material parameter no longer exists.");
		if (Definition->Value == Value) return {.Status = EMaterialGraphCommandStatus::NoChange};

		// The material records every declaring expression and publishes a value-only change.
		return RecordGraphObjects(Material, bShouldTransact, "Edit Parameter Default", {}, /*bBatchGraphChanges=*/true, [&]() -> FMaterialGraphCommandResult {
			const auto* Current = Material.FindParameterDefinition(Id);
			if (!Current || !Material.SetParameterValueEditorOnly(Current->Name, FMaterialParameterMetadata(Value)))
				return RejectCommand("The material parameter default was rejected.");
			return {};
		});
	}

	auto MaterialEditing::RenameParameter(DObject& Owner, const FGuid& ParameterId, FName Name, bool bShouldTransact)
		-> FMaterialGraphCommandResult
	{
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(Owner)};
		DMaterialExpressionParameter* Parameter = nullptr;
		for (const auto& Expression : Candidate.Expressions)
			if (auto* E = Cast<DMaterialExpressionParameter>(Expression.Get()); E && E->Metadata.Id == ParameterId) { Parameter = E; break; }
		if (!Parameter) return RejectCommand("Parameter owner is unavailable.");
		if (Parameter->Metadata.Name == Name && Parameter->Metadata.DisplayName == Name.ToString())
			return {.Status = EMaterialGraphCommandStatus::NoChange};
		auto Definition = Parameter->GetParameterDefinition();
		Definition.Name = Name;
		Definition.DisplayName = Name.ToString();
		if (auto Valid = ValidateProposedGraph(Owner, Candidate, {}, nullptr, &Definition); !Valid) return Valid;
		std::vector<DMaterialExpression*> Peers;
		for (const auto& Expression : Candidate.Expressions)
			if (auto* Peer = Cast<DMaterialExpressionParameter>(Expression.Get()); Peer && Peer->Metadata.Id == ParameterId)
				Peers.push_back(Peer);
		return EditExpressions(Owner, bShouldTransact, "Rename Parameter", Peers, [&] {
			for (auto* Peer : Peers)
			{
				auto& Metadata = Cast<DMaterialExpressionParameter>(Peer)->Metadata;
				Metadata.Name = Definition.Name;
				Metadata.DisplayName = Definition.DisplayName;
			}
		});
	}

	auto MaterialEditing::DeleteParameter(DMaterial& Material, const FGuid& ParameterId, bool bShouldTransact)
		-> FMaterialGraphCommandResult
	{
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		std::vector<FGuid> Nodes;
		for (const auto& Expression : Material.GetExpressionCollection().Expressions)
			if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get()); Parameter && Parameter->Metadata.Id == ParameterId)
				Nodes.push_back(Parameter->Id);
		if (Nodes.empty()) return RejectCommand("Parameter owner is unavailable.");
		return GraphEditInternals::RemoveGraphNodes(&Material, Nodes, bShouldTransact);
	}

	auto MaterialEditing::ConvertConstantToParameter(DObject& Owner, const FGuid& NodeId, FName Name, bool bShouldTransact)
		-> FMaterialGraphCommandResult
	{
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(Owner)};
		const auto It = std::ranges::find(Candidate.Expressions, NodeId, [](const auto& E) { return E->Id; });
		if (It == Candidate.Expressions.end()) return RejectCommand("Only a numeric constant can be promoted to a parameter.");
		FMaterialParameterDefinition Definition;
		Definition.Id = FGuid::NewGuid(); Definition.Name = Name; Definition.DisplayName = Name.ToString();
		if (const auto* E = Cast<DMaterialExpressionScalarConstant>(It->Get())) Definition.Value = FMaterialParameterValue::MakeScalar(E->Value);
		else if (const auto* E = Cast<DMaterialExpressionVector2Constant>(It->Get())) Definition.Value = FMaterialParameterValue::MakeVector2(E->Value);
		else if (const auto* E = Cast<DMaterialExpressionVector3Constant>(It->Get())) Definition.Value = FMaterialParameterValue::MakeVector(E->Value);
		else if (const auto* E = Cast<DMaterialExpressionVector4Constant>(It->Get())) Definition.Value = FMaterialParameterValue::MakeVector4(E->Value);
		else return RejectCommand("Only a numeric constant can be promoted to a parameter.");
		Definition.Type = Definition.Value.GetType();
		auto Created = MakeParameterExpression(Definition);
		if (!Created) return RejectCommand(std::move(Created.Message));
		auto Parameter = std::move(Created.Expression);
		const auto Width = GetProgramType(Definition.Type);
		const bool bMask = Width == EMaterialProgramValueType::Float2;
		if (!bMask) Parameter->Id = NodeId;
		if (const auto Error = ResolveParameterExpression(Candidate.Expressions, *Parameter); !Error) return Error;
		Definition = Parameter->GetParameterDefinition();
		std::optional<FMaterialRootInputs> Root;
		if (const auto* Material = Cast<DMaterial>(&Owner)) Root = Material->CaptureRootInputs();
		FProposedLinks Links;
		TStrongObjectPtr<DMaterialExpression> Mask;
		auto* Previous = It->Get();
		auto* Replacement = static_cast<DMaterialExpression*>(Parameter.Get());
		if (bMask)
		{
			Mask = MakeParameterRGMask(*Parameter.Get(), NodeId);
			Replacement = Mask.Get();
		}
		PrepareExpressionReplacement(Candidate, Root ? &*Root : nullptr, Links, *Previous, *Replacement,
			bMask ? 0 : GetPromotedParameterOutput(Width));
		const auto Layout = Replacement->EditorLayout;
		SetNodeLayout(*Replacement, Layout.X, Layout.Y, Definition.DisplayName);
		if (bMask)
		{
			SetNodeLayout(*Parameter, Layout.X - 260, Layout.Y);
			Candidate.Expressions.emplace_back(Parameter.Get());
		}
		return CommitGraphEdit(Owner, bShouldTransact, "Convert Constant to Parameter", Candidate, Root ? &*Root : nullptr, std::move(Links));
	}

	auto MaterialEditing::AddTextureToSurfaceOutput(DMaterial& Material, const FMaterialGraphSurfaceNodeRequest& Request, bool bShouldTransact)
		-> FMaterialGraphCommandResult
	{
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		auto Candidate = Material.GetExpressionCollection();
		const auto Channel = SurfaceTextureOutput(Material, Request.Output);
		if (!Channel) return RejectCommand("This root input cannot use a compact texture sample.");
		auto Root = Material.CaptureRootInputs();
		auto* Link = Root.GetExpressionInputForProperty(Request.Output);
		TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Texture(NewObject<DMaterialExpressionTextureSampleParameter2D>());
		Texture->Id = FGuid::NewGuid();
		Texture->Metadata.Id = FGuid::NewGuid();
		Texture->Metadata.Name = UniqueParameterName(Material, "TextureParameter");
		Texture->Metadata.DisplayName = Texture->Metadata.Name.ToString();
		if (Request.Output == EMaterialProperty::MP_Normal)
		{
			Texture->TextureUsage = ETextureUsage::Normal;
			Texture->DefaultValue.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
		}
		*Link = {Texture.Get(), static_cast<int32>(*Channel)};
		SetNodeLayout(*Texture, Request.X, Request.Y, Texture->Metadata.DisplayName);
		Candidate.Expressions.emplace_back(Texture.Get());
		return CommitGraphEdit(Material, bShouldTransact, "Add Material Surface Texture", Candidate, &Root);
	}
}
