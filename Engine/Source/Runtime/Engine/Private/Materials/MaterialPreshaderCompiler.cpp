#if DURIN_WITH_EDITOR
#include "MaterialEvaluation.h"
#include "Materials/MaterialFunctionTypes.h"
#include "MaterialNumericOperations.h"
#include "MaterialPreshaderValidation.h"

namespace Durin
{
	static auto DeclareInputs(const MIR::FModule& IR, std::span<const uint32> LiveNodes)
		-> std::expected<FUniformExpressionData, FMaterialLayoutValidationResult>
	{
		// MIR interns parameters and the live set visits each node once.
		std::vector<const MIR::FParameter*> Parameters;
		for (const auto Index : LiveNodes)
		{
			const auto* Parameter = IR.GetValues()[Index].As<MIR::FParameter>();
			if (!Parameter) continue;
			if (Parameters.size() == MaterialMaxParameterDefinitionCount)
				return std::unexpected(FMaterialLayoutValidationResult{EMaterialLayoutError::ResourceLimit});
			Parameters.push_back(Parameter);
		}
		std::ranges::sort(Parameters, {}, &MIR::FParameter::GetId);
		FUniformExpressionData Result;
		for (const auto* Parameter : Parameters)
		{
			const auto Type = Parameter->GetParameterType();
			if (Type == EMaterialParameterType::Texture)
			{
				Result.TextureParameters.push_back({Parameter->GetId(), static_cast<uint16>(Result.Layout.Resources.size())});
				Result.Layout.Resources.push_back(Parameter->ResultType == EMaterialProgramValueType::TextureCube
					? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D);
			}
			else
				Result.NumericParameters.push_back({Parameter->GetId(), Type});
		}
		return Result;
	}

	// Pack widest first, leaving free lanes at the end of each slot.
	static auto AllocateOutput(FMaterialPreshader& Program, uint8 Width) -> std::optional<uint16>
	{
		auto& Widths = Program.OutputWidths;
		const auto It = std::ranges::find_if(Widths, [Width](uint8 Used) { return Used + Width <= 4; });
		if (It == Widths.end())
		{
			if (Widths.size() >= FMaterialPreshader::MaxOutputs) return {};
			Widths.push_back(Width);
			return static_cast<uint16>(4 * (Widths.size() - 1));
		}
		const auto Offset = static_cast<uint16>(4 * (It - Widths.begin()) + *It);
		*It += Width;
		return Offset;
	}

	namespace
	{
		enum class EDependency : uint8 { Shader, Literal, Parameter };

		struct FValuePlan
		{
			EDependency Dependency = EDependency::Shader;
			std::optional<EPreshaderOpcode> Opcode;
			bool bOutput = false;
			bool bPublished = false;
			bool bNeeded = false;
			uint32 Owner = 0;
			uint32 Reads = 0;
			uint16 Offset = 0;
			uint8 Width = 0;
			uint8 Lane = 0;
			uint8 FirstInputLane = 0;
			std::optional<uint16> Input;

			auto Range(std::span<const FValuePlan> Plans) const -> FPreshaderRange
			{
				return {static_cast<uint16>(Plans[Owner].Offset + Lane), Width};
			}
		};

		auto Classify(const MIR::FValue& Value, std::span<const FValuePlan> Plans) -> FValuePlan
		{
			if (Value.ResultType > EMaterialProgramValueType::Float4) return {};
			if (Value.As<MIR::FConstant>()) return {EDependency::Literal};
			if (Value.As<MIR::FParameter>()) return {EDependency::Parameter};
			std::optional<EPreshaderOpcode> Op;
			if (const auto* Arithmetic = Value.As<MIR::FOperator>())
				Op = MaterialNumeric::Describe(Arithmetic->Op).UniformOpcode;
			else if (const auto* Composite = Value.As<MIR::FComposite>())
				Op = Composite->Op >= MIR::EComposite::Splat2 ? EPreshaderOpcode::Swizzle : EPreshaderOpcode::Make;
			else if (Value.As<MIR::FSwizzle>()) Op = EPreshaderOpcode::Swizzle;
			if (!Op) return {};
			auto Dependency = EDependency::Literal;
			for (const auto Input : Value.GetUses())
			{
				if (Plans[Input].Dependency == EDependency::Shader) return {};
				if (Plans[Input].Dependency == EDependency::Parameter) Dependency = EDependency::Parameter;
			}
			return {Dependency, Op};
		}

		// Reuse the validated dependency order. A shared value can be an output
		// for one entry and an internal operand for another.
		auto SelectShaderUses(const MIR::FValueList& Values, FLinkedMaterialEvaluation& Evaluation,
			std::span<FValuePlan> Plans) -> void
		{
			std::vector<bool> Needed(Values.size());
			for (auto& [Variant, Entry] : Evaluation.Entries)
			{
				std::fill(Needed.begin(), Needed.end(), false);
				for (const auto* Roots : {&Entry.AttributeRoots, &Entry.CustomOutputRoots})
					for (const auto& Root : *Roots)
						if (Root.bExpression) Needed[Root.ExpressionIndex] = true;
				if (Entry.bVertex)
					for (const auto& Crossing : Evaluation.Interpolators) Needed[Crossing.VertexValue] = true;
				for (const auto Index : Entry.Nodes | std::views::reverse)
				{
					if (!Needed[Index]) continue;
					if (Plans[Index].Dependency == EDependency::Parameter)
						Plans[Index].bOutput = true;
					else if (!Values[Index].As<MIR::FVertexInterpolator>())
						for (const auto Input : Values[Index].GetUses()) Needed[Input] = true;
				}
				std::erase_if(Entry.Nodes, [&](uint32 Index) { return !Needed[Index]; });
			}
		}

		// A physical range is reclaimed only after the last read of any of its views.
		struct FScratch
		{
			uint16 Base;
			std::vector<uint8> Occupied;

			auto Allocate(uint8 Width) -> uint16
			{
				for (uint32 Slot = 0; Slot < Occupied.size(); ++Slot)
					for (uint32 Lane = 0; Lane + Width <= 4; ++Lane)
					{
						const FPreshaderRange Range{static_cast<uint16>(Slot * 4 + Lane), Width};
						if (Occupied[Slot] & Range.Mask()) continue;
						Occupied[Slot] |= Range.Mask();
						return Base + Range.Offset;
					}
				Occupied.push_back(static_cast<uint8>((1u << Width) - 1));
				return static_cast<uint16>(Base + (Occupied.size() - 1) * 4);
			}

			auto Release(const FValuePlan& Plan) -> void
			{
				const FPreshaderRange Range{static_cast<uint16>(Plan.Offset - Base), Plan.Width};
				Occupied[Range.Slot()] &= ~Range.Mask();
			}
		};

		auto ResolveViews(const MIR::FValueList& Values, std::span<const uint32> Order,
			std::span<FValuePlan> Plans, const FUniformExpressionData& Uniforms) -> void
		{
			std::vector<std::optional<uint32>> Parameters(Uniforms.NumericParameters.size());
			for (const auto Index : Order)
			{
				auto& Plan = Plans[Index];
				if (!Plan.bOutput && !Plan.bNeeded) continue;
				const auto& Value = Values[Index];
				Plan.Owner = Index;
				Plan.bPublished = Plan.bOutput;
				Plan.Width = static_cast<uint8>(uint8(Value.ResultType) + 1);
				if (const auto* Parameter = Value.As<MIR::FParameter>())
				{
					const auto Input = static_cast<uint16>(Uniforms.FindInput(Parameter->GetParameterType(), Parameter->GetId())->Index);
					auto& First = Parameters[Input];
					if (!First) First = Index;
					Plan.Owner = *First;
					Plans[*First].Input = Input;
					Plans[*First].bOutput |= Plan.bOutput;
				}
				for (const auto Use : Value.GetUses()) ++Plans[Plans[Use].Owner].Reads;
			}

			for (const auto Index : Order)
			{
				auto& Plan = Plans[Index];
				if (!Plan.Width) continue;
				const auto* Mask = Values[Index].As<MIR::FSwizzle>();
				if (!Mask) continue;
				const uint8 Start = Mask->Components[0];
				bool Contiguous = true;
				for (uint8 I = 1; I < Mask->Length; ++I)
					Contiguous &= Mask->Components[I] == Start + I;
				if (!Contiguous) continue;

				const auto& Source = Plans[Mask->GetUses().front()];
				auto& Owner = Plans[Source.Owner];
				auto Lane = static_cast<uint8>(Source.Lane + Start);
				if (Plan.bOutput && !Owner.bOutput)
				{
					// A lone parameter projection can load just the required lanes.
					// Never promote a larger shared temporary into GPU storage.
					if (!Owner.Input || Owner.Reads != 1) continue;
					Owner.FirstInputLane = Lane;
					Owner.Width = Plan.Width;
					Owner.bOutput = true;
					Lane = 0;
				}
				Plan.Owner = Source.Owner;
				Plan.Lane = Lane;
				Owner.Reads += Plan.Reads;
				--Owner.Reads;
			}
		}

	}

	auto CompileMaterialPreshader(const MIR::FModule& IR, FLinkedMaterialEvaluation& Evaluation,
		const FMaterialResourceLimits& Limits)
		-> FUniformProgramResult
	{
		const auto& Values = IR.GetValues();
		std::vector<FValuePlan> Plans(Values.size());
		for (const auto Index : Evaluation.LiveNodes) Plans[Index] = Classify(Values[Index], Plans);
		SelectShaderUses(Values, Evaluation, Plans);

		// Only constants feeding a selected CPU operation need physical slots.
		for (const auto Index : Evaluation.LiveNodes | std::views::reverse)
		{
			const auto& Plan = Plans[Index];
			if (Plan.bOutput || Plan.bNeeded)
				for (const auto Input : Values[Index].GetUses()) Plans[Input].bNeeded = true;
		}

		auto Declared = DeclareInputs(IR, Evaluation.LiveNodes);
		if (!Declared) return std::unexpected(Declared.error());
		auto& Uniforms = *Declared;
		auto& Program = Uniforms.Preshader;
		for (auto& [Variant, Entry] : Evaluation.Entries)
			for (const auto Index : Entry.Nodes)
				if (const auto* Parameter = Values[Index].As<MIR::FParameter>())
				{
					if (Parameter->Op != MIR::EParameter::TextureParameter) continue;
					const auto Texture = Uniforms.FindInput(Parameter->GetParameterType(), Parameter->GetId()).value();
					Entry.ResourceIndices.push_back(Uniforms.TextureParameters[Texture.Index].ResourceIndex);
				}

		// MIR admission bounds the whole graph. Each owner takes at most one scratch slot.
		static_assert(MaterialFunctionMaxExpandedNodes <= FMaterialPreshader::MaxScratchSlots);
		ResolveViews(Values, Evaluation.LiveNodes, Plans, Uniforms);
		for (uint8 Width = 4; Width > 0; --Width)
			for (const auto Index : Evaluation.LiveNodes)
			{
				auto& Plan = Plans[Index];
				if (Plan.Owner != Index || !Plan.bOutput || Plan.Width != Width) continue;
				const auto Offset = AllocateOutput(Program, Width);
				if (!Offset) return std::unexpected(FMaterialLayoutValidationResult{EMaterialLayoutError::ResourceLimit});
				Plan.Offset = *Offset;
			}

		// Loads and constants are resident together before the first operation.
		FScratch Scratch{static_cast<uint16>(4 * Uniforms.Preshader.OutputWidths.size())};
		for (const auto Index : Evaluation.LiveNodes)
		{
			auto& Plan = Plans[Index];
			if (!Plan.Width || Plan.Owner != Index || Plan.Opcode) continue;
			if (!Plan.bOutput) Plan.Offset = Scratch.Allocate(Plan.Width);
			if (Plan.Input)
				Program.Loads.push_back({*Plan.Input, Plan.Offset, Plan.FirstInputLane, Plan.Width});
			else
			{
				const auto& V = Values[Index].Get<MIR::FConstant>().Literal;
				Program.Constants.push_back({Plan.Offset, Plan.Width, {V.X, V.Y, V.Z, V.W}});
			}
		}

		Evaluation.Outputs.resize(Values.size());
		for (const auto Index : Evaluation.LiveNodes)
		{
			auto& Plan = Plans[Index];
			if (Plan.bPublished) Evaluation.Outputs[Index] = Plan.Range(Plans);
			if (!Plan.Width || Plan.Owner != Index || !Plan.Opcode) continue;
			const auto& Value = Values[Index];
			const auto Uses = Value.GetUses();
			FPreshaderInstruction Instruction{.Op = *Plan.Opcode, .Width = Plan.Width,
				.Arity = static_cast<uint8>(Uses.size())};
			for (size_t I = 0; I < Uses.size(); ++I)
			{
				const auto& Source = Plans[Uses[I]];
				Instruction.Sources[I] = Source.Range(Plans);
				auto& Owner = Plans[Source.Owner];
				if (--Owner.Reads == 0 && !Owner.bOutput) Scratch.Release(Owner);
			}
			if (const auto* Mask = Value.As<MIR::FSwizzle>())
				for (uint8 I = 0; I < Mask->Length; ++I)
					Instruction.Swizzle |= Mask->Components[I] << (2 * I);
			if (!Plan.bOutput) Plan.Offset = Scratch.Allocate(Plan.Width);
			Instruction.Destination = Plan.Offset;
			Program.Instructions.push_back(Instruction);
		}
		Program.ScratchSlots = static_cast<uint16>(Scratch.Occupied.size());
		Uniforms.Layout.UniformPayloadSize = MaterialUniformHeaderBytes + static_cast<uint32>(Program.OutputWidths.size()) * 16;
		Uniforms.Layout.Identity = ComputeRenderLayoutIdentity(Uniforms.Layout);
		return FUniformProgramAdmission::Admit(std::move(Uniforms), Limits);
	}
}
#endif
