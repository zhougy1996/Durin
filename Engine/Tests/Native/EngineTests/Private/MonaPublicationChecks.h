#pragma once

#include "CoreMinimal.h"
#include "Rendering/MonaElementBatcher.h"
#include "Widgets/MonaWidgetRoot.h"
#include "gtest/gtest.h"

namespace Durin::Tests
{
	inline auto CompareMonaPublication(const FMonaWindowElementList& Incremental, const FMonaWindowElementList& Reference) -> void
	{
		ASSERT_EQ(Incremental.size(), Reference.size());
		for (size_t I = 0; I < Reference.size(); ++I)
		{
			SCOPED_TRACE(I);
			const auto& A = Incremental[I];
			const auto& B = Reference[I];
			EXPECT_EQ(A.Bounds, B.Bounds);
			EXPECT_EQ(A.Clip, B.Clip);
			EXPECT_EQ(A.Color, B.Color);
			EXPECT_EQ(A.Shape, B.Shape);
			EXPECT_EQ(A.Transform, B.Transform);
			EXPECT_EQ(A.LayerId, B.LayerId);
			EXPECT_EQ(A.Effect, B.Effect);
			EXPECT_EQ(A.ClipOffset, B.ClipOffset);
			auto Left = A.ClipZone, Right = B.ClipZone;
			while (Left && Right)
			{
				EXPECT_EQ(Left->Bounds, Right->Bounds);
				EXPECT_EQ(Left->Inverse, Right->Inverse);
				Left = Left->Parent;
				Right = Right->Parent;
			}
			EXPECT_EQ(bool(Left), bool(Right));
			ASSERT_EQ(A.Payload.index(), B.Payload.index());
			if (auto Lines = std::get_if<FMonaDrawElement::FLines>(&A.Payload))
			{
				const auto& Other = std::get<FMonaDrawElement::FLines>(B.Payload);
				ASSERT_TRUE(*Lines && Other);
				EXPECT_EQ((*Lines)->Points, Other->Points);
				EXPECT_EQ((*Lines)->Thickness, Other->Thickness);
			}
			if (auto Mesh = std::get_if<FMonaDrawElement::FCustomVerts>(&A.Payload))
			{
				const auto& Other = std::get<FMonaDrawElement::FCustomVerts>(B.Payload);
				ASSERT_TRUE(*Mesh && Other);
				EXPECT_EQ((*Mesh)->Vertices, Other->Vertices);
				EXPECT_EQ((*Mesh)->Indices, Other->Indices);
			}
			ASSERT_EQ(bool(A.GetText()), bool(B.GetText()));
			if (A.GetText())
			{
				EXPECT_EQ(A.GetText()->Size, B.GetText()->Size);
				ASSERT_EQ(A.GetText()->Glyphs.size(), B.GetText()->Glyphs.size());
				for (size_t J = 0; J < A.GetText()->Glyphs.size(); ++J)
					EXPECT_EQ(A.GetText()->Glyphs[J].Bounds, B.GetText()->Glyphs[J].Bounds);
			}
		}
	}

	// Exercise successive edits before forcing a fresh publication of the same state.
	inline auto CheckMonaUpdates(FMonaWidgetRoot& Root, auto Step, auto Check, float Scale = 1.f) -> void
	{
		Mona::FMonaElementBatcher Batcher;
		for (int I = 0; I < 4; ++I)
		{
			const auto Size = Step(I);
			Root.TickWidgets();
			Root.Pick({1, 1});
			const auto Frame = Root.Update();
			ASSERT_TRUE(Frame && !Frame->empty());
			const auto Packet = Batcher.AddCachedElements(Frame, Size, Size * Scale, &Root);
			ASSERT_NO_FATAL_FAILURE(Check(I));
			if (I < 2) continue;
			const auto Focus = Root.GetFocus();
			const auto Capture = Root.GetCapture();
			const auto Popup = Root.GetPopupLayer();
			Root.RequestFullRebuild();
			const auto Reference = Root.Update();
			ASSERT_TRUE(Reference);
			EXPECT_EQ(Focus, Root.GetFocus());
			EXPECT_EQ(Capture, Root.GetCapture());
			ASSERT_NO_FATAL_FAILURE(Check(I));
			ASSERT_NO_FATAL_FAILURE(CompareMonaPublication(*Frame, *Reference));
			const auto Full = Mona::FMonaElementBatcher::AddElements(*Reference, Size, Size * Scale);
			const auto& Actual = Packet.BatchData.GetQuads();
			const auto& Expected = Full.BatchData.GetQuads();
			ASSERT_EQ(Actual.size(), Expected.size());
			for (size_t J = 0; J < Actual.size(); ++J)
			{
				EXPECT_EQ(Actual[J].Position, Expected[J].Position);
				EXPECT_EQ(Actual[J].Sides, Expected[J].Sides);
				EXPECT_EQ(Actual[J].Color, Expected[J].Color);
			}
			const auto Rebuilt = Root.GetPopupLayer();
			EXPECT_EQ(Popup.Bounds, Rebuilt.Bounds);
			ASSERT_EQ(bool(Popup.Elements), bool(Rebuilt.Elements));
			if (Popup.Elements) ASSERT_NO_FATAL_FAILURE(CompareMonaPublication(*Popup.Elements, *Rebuilt.Elements));
		}
	}
}
