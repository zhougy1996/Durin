#pragma once

#include "Misc/FileHelper.h"
#include <glm/gtc/packing.hpp>
#include <iostream>
#include <gtest/gtest.h>

namespace Durin::Tests
{
	enum class ESceneCaptureFormat { PickingId, SRGBA8, RGBA16F };

	// A reference run and its replay can use different devices or processes.
	// Keep the original byte layout for all three images, including the absolute difference.
	inline void CheckSceneImage(const std::filesystem::path& Path, const FByteBuffer& Actual, ESceneCaptureFormat Format)
	{
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Actual, Path));
		const auto* Root = std::getenv("DURIN_SCENE_REFERENCE_DIR");
		if (!Root || !*Root) return;
		const auto Source = std::filesystem::path(Root) / Path.parent_path().filename() / Path.filename();
		std::error_code Error;
		ASSERT_FALSE(std::filesystem::equivalent(Source, Path, Error)) << Source;
		const auto Ref = FFileHelper::LoadFileToArray(Source, {.ExpectedBytes = Actual.size()});
		ASSERT_TRUE(Ref) << Source;
		FByteBuffer Difference(Actual.size());
		float Maximum = 0;
		const bool Half = Format == ESceneCaptureFormat::RGBA16F;
		ASSERT_TRUE(!Half || Actual.size() % sizeof(uint16) == 0);
		const float Limit = Half ? .001f : Format == ESceneCaptureFormat::PickingId ? 0.f : 1.f;
		for (size_t Offset = 0; Offset < Actual.size(); Offset += Half ? 2 : 1)
		{
			float Delta;
			if (Half)
			{
				uint16 A, B;
				std::memcpy(&A, Actual.data() + Offset, sizeof(A));
				std::memcpy(&B, Ref->data() + Offset, sizeof(B));
				Delta = std::abs(glm::unpackHalf1x16(A) - glm::unpackHalf1x16(B));
				const auto Bits = glm::packHalf1x16(Delta);
				std::memcpy(Difference.data() + Offset, &Bits, sizeof(Bits));
			}
			else
			{
				const auto Codes = std::abs(int(Actual[Offset]) - int((*Ref)[Offset]));
				Delta = static_cast<float>(Codes);
				Difference[Offset] = std::byte(Codes);
			}
			Maximum = std::isfinite(Delta) ? std::max(Delta, Maximum) : std::numeric_limits<float>::infinity();
		}
		std::cout << "Scene comparison " << Path.filename() << " max=" << Maximum << '\n';
		if (Maximum > Limit)
		{
			EXPECT_TRUE(FFileHelper::SaveArrayToFile(*Ref, Path.parent_path() / "reference" / Path.filename()));
			EXPECT_TRUE(FFileHelper::SaveArrayToFile(Difference, Path.parent_path() / "difference" / Path.filename()));
			ADD_FAILURE() << Path << " maximum difference " << Maximum << " exceeds " << Limit;
		}
	}
}
