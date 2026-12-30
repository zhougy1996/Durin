#include "TextureDerivedDataBuild.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildFunction.h"
#include "DerivedDataRequestOwner.h"
#include "Serialization/MemoryArchive.h"

namespace Durin::TexturePrivate
{
	using namespace DerivedData;
	namespace
	{
		auto LevelName(uint32 Index) -> std::string { return std::format("Mip/{:02}", Index); }

		class FSlicedResolver final : public IBuildInputResolver
		{
		public:
			explicit FSlicedResolver(const FTextureSource& Input)
				: Source(Input.CopyTornOff()), Reference(MakeTextureSourceInputReference(
					Source.GetIdentity(), Source.GetKind(), Source.GetFormat())) {}

			auto ResolveInputMeta(const FBuildDefinition& Definition, IRequestOwner& Owner,
				FOnBuildInputMetaResolved&& OnResolved) const -> void override
			{
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
				const auto& Sources = Definition.GetSources();
				if (Sources.size() != 1 || Sources[0].Name != "Source" || Sources[0].Source != "CapturedSource"
					|| !Source.IsValid() || Source.GetBlocks().size() != 1 || Source.GetLayers().size() != 1)
					return OnResolved({{}, EStatus::Error});
				OnResolved({std::vector{Reference}, EStatus::Ok});
			}

			auto ResolveInputData(const FBuildAction& Action, IRequestOwner& Owner,
				FOnBuildInputDataResolved&& OnResolved) const -> void override
			{
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
				const auto& Inputs = Action.GetInputs();
				if (Inputs.size() != 1 || Inputs[0] != Reference) return OnResolved({{}, EStatus::Error});
				const auto Mips = Source.GetMipData(); // Checks the entire authored payload hash.
				if (!Mips.IsValid()) return OnResolved({{}, EStatus::Error});
				FByteBuffer MetadataStorage;
				FMemoryWriter Metadata(MetadataStorage, {.MaximumTotalBytes = 16});
				Metadata.WriteInteger<uint32>(Source.GetWidth());
				Metadata.WriteInteger<uint32>(Source.GetHeight());
				if (Source.GetKind() == ETextureSourceKind::Volume)
				{
					Metadata.WriteInteger<uint32>(Source.GetDepth());
					Metadata.WriteInteger<uint32>(uint32(Source.GetFormat()));
				}
				else
				{
					Metadata.WriteInteger<uint32>(Source.GetSourceChannelCount());
					Metadata.WriteInteger<uint32>(Source.GetTransparencyMask());
				}
				FBuildInput Result{.Identity = Reference, .Metadata = FSharedByteBuffer::Take(std::move(MetadataStorage))};
				for (uint32 Index = 0; Index < Source.GetLayers().front().NumMips; ++Index)
				{
					if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
					Result.Values.push_back({LevelName(Index), Mips.GetMipData(0, 0, Index)});
				}
				OnResolved({std::vector<FBuildInput>{std::move(Result)}, EStatus::Ok});
			}
		private:
			FTextureSource Source;
			FBuildInputReference Reference;
		};
	}

	auto MakeSlicedTextureResolver(const FTextureSource& Source) -> std::shared_ptr<const IBuildInputResolver>
	{
		return std::make_shared<FSlicedResolver>(Source);
	}

	auto ReadSlicedTextureMips(const FBuildInput& Input, uint32 MaxAxis) -> std::vector<FSharedByteBuffer>
	{
		const auto Count = Input.Values.size();
		if (!MaxAxis || (Count != 1 && Count != std::bit_width(MaxAxis))) return {};
		std::vector<FSharedByteBuffer> Result;
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			if (Input.Values[Index].Name != LevelName(Index)) return {};
			Result.push_back(Input.Values[Index].Data);
		}
		return Result;
	}
}
#endif
