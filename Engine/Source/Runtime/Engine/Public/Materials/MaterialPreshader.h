#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Materials/MaterialCompiledLayout.h"

namespace Durin
{
	class FArchive;

	// Addresses count float lanes after the uniform header. Scratch begins
	// at the first lane after the padded output slots. No range straddles slots.
	struct FPreshaderRange
	{
		uint16 Offset;
		uint8 Width;
		auto Slot() const -> uint32 { return Offset / 4; }
		auto Lane() const -> uint32 { return Offset % 4; }
		auto IsValid() const -> bool { return Width && Lane() + Width <= 4; }
		auto Mask() const -> uint8 { return static_cast<uint8>(((1u << Width) - 1) << Lane()); }
		auto operator==(const FPreshaderRange&) const -> bool = default;
	};

	struct FMaterialNumericLoad
	{
		uint16 InputIndex;
		uint16 Destination;
		uint8 FirstLane;
		uint8 Width;
		auto operator==(const FMaterialNumericLoad&) const -> bool = default;
	};

	struct FPreshaderConstant
	{
		uint16 Destination;
		uint8 Width;
		std::array<float, 4> Value;
		auto operator==(const FPreshaderConstant&) const -> bool = default;
	};

	enum class EPreshaderOpcode : uint8
	{
		Make, Swizzle, Add, Subtract, Multiply, Minimum, Maximum,
		Negate, OneMinus, Absolute, Saturate, Lerp, Dot, Cross
	};

	struct FPreshaderInstruction
	{
		EPreshaderOpcode Op;
		uint8 Width; // Result width. Dot always produces one lane.
		uint16 Destination;
		std::array<FPreshaderRange, 4> Sources{};
		uint8 Arity;
		uint8 Swizzle = 0; // Two bits per result lane, low lane first. Zero also splats a scalar.
		auto operator==(const FPreshaderInstruction&) const -> bool = default;
	};

	struct FMaterialPreshader
	{
		static constexpr uint32 MaxOutputs = (MaterialRenderMaxUniformPayloadBytes - MaterialUniformHeaderBytes) / 16;
		static constexpr uint32 MaxConstants = 1024;
		static constexpr uint32 MaxScratchSlots = 4096;
		static constexpr uint32 MaxSerializedBytes = 64 * 1024;
		static constexpr uint32 HeaderBytes = 5 * sizeof(uint16);
		static constexpr uint32 InstructionBytes = 18;
		static constexpr uint32 MaxInstructions = (MaxSerializedBytes - HeaderBytes) / InstructionBytes;
		static_assert((MaxOutputs + MaxScratchSlots) * 4 - 1 <= UINT16_MAX);

		std::vector<FMaterialNumericLoad> Loads;
		std::vector<FPreshaderConstant> Constants;
		std::vector<FPreshaderInstruction> Instructions;
		// Occupied prefix per float4, excluding padding. Only these lanes may be written.
		std::vector<uint8> OutputWidths;
		uint16 ScratchSlots = 0;

		// First fit in a deterministic, widest-first traversal. Keep padding at the end of each slot.
		auto AllocateOutput(uint8 Width) -> std::optional<uint16>
		{
			if (!Width || Width > 4) return {};
			const auto It = std::ranges::find_if(OutputWidths, [Width](uint8 Used) { return Used + Width <= 4; });
			if (It == OutputWidths.end())
			{
				if (OutputWidths.size() >= MaxOutputs) return {};
				OutputWidths.push_back(Width);
				return static_cast<uint16>(4 * (OutputWidths.size() - 1));
			}
			const auto Offset = static_cast<uint16>(4 * (It - OutputWidths.begin()) + *It);
			*It += Width;
			return Offset;
		}

		auto operator==(const FMaterialPreshader&) const -> bool = default;
		ENGINE_API auto Serialize(FArchive& Ar) -> void;
		// Five uint16 counts followed by fixed-width canonical records.
		static constexpr auto RecordBytes(size_t Inputs, size_t Literals, size_t Ops, size_t Outputs) -> size_t
		{
			return Outputs + 6 * Inputs + 19 * Literals + InstructionBytes * Ops;
		}

		static constexpr auto Fits(size_t Inputs, size_t Literals, size_t Ops, size_t Scratch, size_t Outputs) -> bool
		{
			return Inputs <= MaterialMaxParameterDefinitionCount && Literals <= MaxConstants
				&& Ops <= MaxInstructions && Scratch <= MaxScratchSlots
				&& Outputs <= MaxOutputs
				&& HeaderBytes + RecordBytes(Inputs, Literals, Ops, Outputs) <= MaxSerializedBytes;
		}
	};
}
