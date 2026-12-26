#include "Materials/MaterialFunctionTypes.h"
#include "Materials/MaterialAttributeDefinitionMap.h"

namespace Durin
{
	auto IsValidMaterialFunctionValueConstraint(EMaterialProgramValueType Type,
		const FMaterialFunctionValueConstraint& Constraint) -> bool
	{
		return IsValidMaterialValueSemantics({Type, Constraint.Stages});
	}

	auto MatchesMaterialFunctionValueConstraint(const FMaterialValueSemantics& Semantics,
		const FMaterialFunctionValueConstraint& Constraint) -> bool
	{
		return IntersectMaterialStages(Constraint.Stages, Semantics.Stages) != EMaterialEvaluationStage::None;
	}

	namespace
	{
		auto IsType(EMaterialProgramValueType Type) -> bool
			{ return Type <= EMaterialProgramValueType::MaterialAttributes; }
		auto IsFinite(const FMaterialProgramLiteral& Value) -> bool
			{ return std::isfinite(Value.X) && std::isfinite(Value.Y)
				&& std::isfinite(Value.Z) && std::isfinite(Value.W); }
		auto IsDisconnected(const FMaterialProgramLink& Link) -> bool
			{ return !Link.SourceNodeId.IsValid() && !Link.SourceOutputId.IsValid()
				&& Link.SourceOutputIndex == 0; }
	}

	auto ValidateMaterialFunctionSignature(const FMaterialFunctionSignature& Signature)
		-> FMaterialProgramValidationResult
	{
		FMaterialProgramValidationResult Result;
		const auto Error = [&](const char* Message) {
			if (Result.Diagnostics.size() < MaterialProgramMaxDiagnosticCount)
				Result.Diagnostics.push_back({.Message = Message});
		};
		if (Signature.Inputs.size() > MaterialFunctionMaxInputs || Signature.Outputs.empty()
			|| Signature.Outputs.size() > MaterialFunctionMaxOutputs)
		{
			Error("Function signature exceeds input/output bounds.");
			return Result;
		}
		std::unordered_set<FGuid> Ids;
		std::unordered_map<FGuid, size_t> InputIndices;
		for (size_t Index = 0; Index < Signature.Inputs.size(); ++Index)
			InputIndices.emplace(Signature.Inputs[Index].Id, Index);
		for (bool bInput : {true, false})
			for (const auto& Port : bInput ? Signature.Inputs : Signature.Outputs)
			{
				if (!Port.Id.IsValid() || !Ids.emplace(Port.Id).second)
					Error("Function port GUID is missing or duplicated.");
				if (!IsType(Port.Type) || Port.Name.empty()
					|| Port.Name.size() > MaterialProgramMaxDisplayNameBytes)
					Error("Function port type or name is invalid.");
				if (!IsValidMaterialFunctionValueConstraint(Port.Type, Port.Constraint))
					Error("Function port has an invalid evaluation stage.");
				const auto& Default = Port.Default;
				if (!bInput || Port.bRequired)
				{
					if (Default.Kind != EMaterialFunctionDefaultKind::None || (!bInput && Port.bRequired))
						Error("Outputs and required inputs cannot declare defaults.");
					continue;
				}
				bool bValid = false;
				switch (Default.Kind)
				{
				case EMaterialFunctionDefaultKind::Numeric:
					bValid = Port.Type <= EMaterialProgramValueType::Float4 && IsFinite(Default.Numeric);
					break;
				case EMaterialFunctionDefaultKind::Texture:
					bValid = (Port.Type == EMaterialProgramValueType::Texture2D || Port.Type == EMaterialProgramValueType::TextureCube)
						&& Default.TextureFallback <= EMaterialTextureFallback::FlatRGNormal
						&& (Port.Type != EMaterialProgramValueType::TextureCube || Default.TextureFallback != EMaterialTextureFallback::FlatRGNormal);
					break;
				case EMaterialFunctionDefaultKind::MaterialAttributes:
				{
					bValid = Port.Type == EMaterialProgramValueType::MaterialAttributes
						&& IsDisconnected(Default.Surface.Attributes) && Default.Surface.Bindings.size() <= 64;
					std::unordered_set<FGuid> Seen;
					for (const auto& Value : Default.Surface.Bindings)
					{
						bValid &= FMaterialAttributeDefinitionMap::Find(Value.AttributeID)
							&& Seen.insert(Value.AttributeID).second && IsDisconnected(Value.Connection) && IsFinite(Value.Literal);
					}
					break;
				}
				case EMaterialFunctionDefaultKind::Input:
					if (const auto It = InputIndices.find(Default.InputId); It != InputIndices.end())
						bValid = Signature.Inputs[It->second].Type == Port.Type;
					break;
				case EMaterialFunctionDefaultKind::UV0:
					bValid = Port.Type == EMaterialProgramValueType::Float2;
					break;
				default: break;
				}
				if (!bValid) Error("Optional function input has a missing or incompatible default.");
			}
		std::vector<uint8> State(Signature.Inputs.size());
		const auto Visit = [&](auto&& Self, size_t Index) -> void {
			const auto& Port = Signature.Inputs[Index];
			if (State[Index] == 2) return;
			if (State[Index] == 1)
			{
				Error("Function input defaults contain a cycle.");
				return;
			}
			State[Index] = 1;
			if (!Port.bRequired && Port.Default.Kind == EMaterialFunctionDefaultKind::Input)
				if (const auto It = InputIndices.find(Port.Default.InputId); It != InputIndices.end())
					Self(Self, It->second);
			State[Index] = 2;
		};
		for (size_t Index = 0; Index < State.size(); ++Index) Visit(Visit, Index);
		Result.bSucceeded = Result.Diagnostics.empty();
		return Result;
	}

}
