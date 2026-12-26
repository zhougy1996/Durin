#pragma once

#include "CoreMinimal.h"
#include "Rendering/MonaSurfaceSubmission.h"

namespace Durin::Mona
{
	// Render-thread scratch. A submission can be recorded without modifying its sources.
	struct FMonaResourceBindings
	{
		std::vector<FTextureRHIRef> Textures;

		auto TextureFor(uint32 Slot) const -> FRHITexture*
		{
			return Slot == FMonaRenderBatch::Unbound ? nullptr : Textures[Slot].GetReference();
		}
	};

	// One cache per surface. An older submission can resolve again after eviction.
	class FSurfaceImageCache
	{
	public:
		auto GetPixelBytes() const -> uint64
		{
			uint64 Bytes = 0;
			for (const auto& [Image, Entry] : Images)
				if (Entry.Texture) Bytes += Image->Pixels.size();
			return Bytes;
		}

		template<typename FUpload>
		auto Resolve(const FMonaSurfaceSubmission& Submission, FUpload Upload) -> FMonaResourceBindings
		{
			FMonaResourceBindings Bindings;
			auto& Textures = Bindings.Textures;
			Textures.reserve(Submission.Resources.size());
			for (const auto& Resource : Submission.Resources)
			{
				auto& Texture = Textures.emplace_back(Resource.Texture);
				if (!Resource.Artwork) continue;
				auto& Entry = Images[Resource.Artwork];
				if (!Entry.Texture) Entry.Texture = Upload(*Resource.Artwork);
				Entry.Visible = true;
				Texture = Entry.Texture;
			}
			std::erase_if(Images, [](const auto& Pair) { return !Pair.second.Visible; });
			for (auto& Pair : Images) Pair.second.Visible = false;
			return Bindings;
		}

	private:
		struct FEntry
		{
			FTextureRHIRef Texture;
			bool Visible = false;
		};
		std::unordered_map<std::shared_ptr<const FMonaImageData>, FEntry> Images;
	};
}
