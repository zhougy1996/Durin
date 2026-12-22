#include "Rendering/MonaSurface.h"

namespace Durin::Mona
{
	auto PrepareSurfacePacket(const FMonaPaintList& Paint, FVector2f Logical, FVector2f Pixels) -> FSurfacePacket
	{
		FSurfacePacket Packet{Pixels};
		if (Logical.x <= 0 || Logical.y <= 0 || Pixels.x <= 0 || Pixels.y <= 0) return Packet;
		const FVector2f Scale = Pixels / Logical;
		auto Edge = [](float Value, float Limit) {
			return static_cast<int32>(std::round(std::clamp(Value, 0.f, Limit)));
		};
		Packet.Vertices.reserve(Paint.size() * 6);
		for (const auto& Box : Paint)
		{
			const auto Min = Box.Clip.Min * Scale;
			const auto Max = Box.Clip.Max * Scale;
			const auto X = Edge(Min.x, Pixels.x), Y = Edge(Min.y, Pixels.y);
			const std::array Clip{X, Y, Edge(Max.x, Pixels.x) - X, Edge(Max.y, Pixels.y) - Y};
			if (Clip[2] <= 0 || Clip[3] <= 0) continue;

			FTextureRHIRef Texture;
			std::shared_ptr<FViewportOutputReceipt> Receipt;
			if (Box.Image)
			{
				auto Source = Box.Image->lock();
				if (!Source) continue;
				Source->PrepareDisplay((Box.Bounds.Max - Box.Bounds.Min) * Scale);
				Texture = Source->GetDisplayTexture();
				if (!Texture) continue;
				Receipt = Source->GetOutputReceipt();
				Source->OnDisplaySubmitted();
			}

			if (Packet.Batches.empty() || Packet.Batches.back().Scissor != Clip
				|| Packet.Batches.back().Texture != Texture || Packet.Batches.back().Receipt != Receipt
				|| Packet.Batches.back().Text != Box.Text)
			{
				Packet.Batches.push_back({static_cast<uint32>(Packet.Vertices.size()), 0, Clip, Texture, Receipt, Box.Text});
			}
			Packet.Batches.back().Count += 6;
			const auto A = Box.Bounds.Min / Logical * 2.f - 1.f;
			const auto B = Box.Bounds.Max / Logical * 2.f - 1.f;
			const auto U = Box.UV.Min, V = Box.UV.Max;
			const FSurfaceVertex TL{A, U, Box.Color}, BR{B, V, Box.Color};
			Packet.Vertices.insert(Packet.Vertices.end(), {
				TL, {{B.x, A.y}, {V.x, U.y}, Box.Color}, BR,
				TL, BR, {{A.x, B.y}, {U.x, V.y}, Box.Color}});
		}
		return Packet;
	}
}
