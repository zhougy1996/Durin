#pragma once

#include "CoreMinimal.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialPreshaderValidation.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialPreshader.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	inline auto MakeUniformProgram(FUniformExpressionData Data = {}) -> FUniformProgramResult
	{
		Data.Layout.UniformPayloadSize = MaterialUniformHeaderBytes + static_cast<uint32>(Data.Preshader.OutputWidths.size()) * 16;
		Data.Layout.Identity = ComputeRenderLayoutIdentity(Data.Layout);
		return FUniformProgramAdmission::Admit(std::move(Data));
	}

	// Read the range consumed by the shader, independent of temporary storage and packing.
	inline void ExpectUniformOutput(const FMaterialRenderRepresentation& Data,
		std::optional<FPreshaderRange> Output, std::initializer_list<float> Expected)
	{
		ASSERT_TRUE(Output);
		ASSERT_TRUE(Output->IsValid());
		ASSERT_EQ(Output->Width, Expected.size());
		const auto Bytes = Data.GetUniformPayload();
		auto Offset = MaterialUniformHeaderBytes + Output->Offset * sizeof(float);
		ASSERT_LE(Offset + Expected.size() * sizeof(float), Bytes.size());
		for (const float Value : Expected)
		{
			float Actual;
			std::memcpy(&Actual, Bytes.data() + Offset, sizeof(Actual));
			EXPECT_FLOAT_EQ(Actual, Value) << "Uniform byte offset " << Offset;
			Offset += sizeof(float);
		}
	}

	inline auto EvaluateTestUniforms(FUniformProgram Expressions, FMaterialRenderRepresentation& Out,
		std::initializer_list<std::pair<FMaterialFieldKey, FMaterialParameterValue>> Values) -> bool
	{
		FMaterialUniformInputs Parameters(Expressions);
		for (const auto& [Key, Value] : Values)
		{
			const auto Input = Expressions->FindInput(Key);
			if (!Input || !Parameters.SetParameter(*Input, Value)) return false;
		}
		return FUniformExpressionSet::Evaluate(std::move(Expressions), Parameters, Out);
	}
}
