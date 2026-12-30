#pragma once

#include "CoreMinimal.h"
#include "Asset/CookedAsset.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildOutput.h"
#include "Serialization/MemoryArchive.h"
#include "TexturePlatformFormat.h"
#include "TextureOutputLayout.h"
#include "Texture/TextureCubeData.h"
#include "Texture/VolumeTextureData.h"

namespace Durin::TexturePrivate
{
	inline auto TexturePlatformValueId(bool Cube, uint32 Face, uint32 Mip) -> DerivedData::FValueId
	{ return DerivedData::FValueId::FromName(Cube ? "Durin.TextureCube.Block" : "Durin.VolumeTexture.Mip").MakeIndexed(Cube ? Face * MaximumTextureMipCount + Mip : Mip); }

	// Reads descriptors only, with no temporary family product or source acquisition.
	inline auto ReadTexturePlatformOutputLayout(const DerivedData::FBuildOutput& Output,
		ECookTargetPlatform Platform, ECookTargetProfile Profile, FTextureLayout& Result) -> std::string
	{
		const bool Cube = Output.GetSchema() == "TextureCube.Output";
		if ((Platform != ECookTargetPlatform::Win64
				&& Platform != ECookTargetPlatform::MacOS)
			|| (Profile != ECookTargetProfile::Game && Profile != ECookTargetProfile::EditorValidation)
			|| (!Cube && Output.GetSchema() != "VolumeTexture.Output") || Output.GetSchemaVersion() != 2)
			return "Texture output schema or target is unsupported.";
		const uint32 Faces = Cube ? TextureCubeFaceCount : 1;
		const auto Metadata = DerivedData::GetBuildMetadataPayload(Output);
		FMemoryReader Reader(Metadata.GetBytes(), {.MaximumTotalBytes = 16 + Faces * MaximumTextureMipCount * (Cube ? 20u : 28u)});
		uint32 StoredPlatform = 0, StoredProfile = 0, Format = 0;
		if (!Reader.ReadInteger<uint32>(StoredPlatform) || !Reader.ReadInteger<uint32>(StoredProfile)
			|| !Reader.ReadInteger<uint32>(Format) || !Reader.ReadInteger<uint32>(Result.MipCount)
			|| StoredPlatform != static_cast<uint32>(Platform) || StoredProfile != static_cast<uint32>(Profile)
			|| !(Cube ? FromStablePixelFormat(Format, Result.Format) : FromVolumeStableFormat(Format, Result.Format))
			|| !Result.MipCount || Result.MipCount > FTextureLayout::MaxMips
			|| Output.GetValues().size() != Faces * Result.MipCount)
			return "Texture output header is invalid.";
		Result.Values = Output.GetValues();
		uint64 Total = Metadata.GetSize();
		for (uint32 Face = 0; Face < Faces; ++Face)
			for (uint32 Mip = 0; Mip < Result.MipCount; ++Mip)
			{
				FTextureLayout::FMip Block;
				uint64 Size = 0;
				if (!Reader.ReadInteger<uint32>(Block.Width) || !Reader.ReadInteger<uint32>(Block.Height)
					|| (!Cube && !Reader.ReadInteger<uint32>(Block.Depth)) || !Reader.ReadInteger<uint32>(Block.RowPitch)
					|| (!Cube && !Reader.ReadInteger<uint32>(Block.DepthPitch)) || !Reader.ReadInteger<uint64>(Size))
					return "Texture output block descriptor is truncated.";
				const uint32 Limit = Cube ? MaximumTextureCubeDimension : MaximumVolumeTextureDimension;
				if (!Block.Width || !Block.Height || !Block.Depth || (!Cube && !Block.DepthPitch)
					|| Block.Width > Limit || Block.Height > Limit
					|| Block.Depth > Limit || (Cube && Block.Width != Block.Height)
					|| Total > MaximumTexturePayloadBytes || Size > MaximumTexturePayloadBytes - Total)
					return "Texture output block extent exceeds its bound.";
				Total += Size;
				if (auto Error = Result.AddMip(Mip, Face, Block, TexturePlatformValueId(Cube, Face, Mip), Size); !Error.empty())
					return Error;
			}
		if (!Reader.IsAtEnd()) return "Texture output has trailing metadata.";
		return {};
	}

	inline auto WriteTextureCubeSharedOutput(DerivedData::FBuildOutputWriter Output, const FTextureCubePlatformData& Product,
		ECookTargetPlatform Platform, ECookTargetProfile Profile) -> std::string
	{
		ETextureStablePixelFormat Format;
		if (!Product.IsValid() || Product.Faces[0].Mips.size() > MaximumTextureMipCount || !ToStablePixelFormat(Product.PixelFormat, Format))
			return "Cube product cannot form a complete output.";
		FByteBuffer MetadataBuffer;
		FMemoryWriter Metadata(MetadataBuffer, {.MaximumTotalBytes = 16 + TextureCubeFaceCount * MaximumTextureMipCount * 20});
		Metadata.WriteInteger(static_cast<uint32>(Platform)); Metadata.WriteInteger(static_cast<uint32>(Profile));
		Metadata.WriteInteger(static_cast<uint32>(Format)); Metadata.WriteInteger<uint32>(static_cast<uint32>(Product.Faces[0].Mips.size()));
		for (uint32 Face = 0; Face < TextureCubeFaceCount; ++Face)
			for (uint32 Index = 0; Index < Product.Faces[Face].Mips.size(); ++Index)
			{
				const auto& Mip = Product.Faces[Face].Mips[Index];
				Metadata.WriteInteger<uint32>(Mip.Width); Metadata.WriteInteger<uint32>(Mip.Height); Metadata.WriteInteger<uint32>(Mip.RowPitch); Metadata.WriteInteger<uint64>(Mip.Pixels.GetSize());
				Output.AddValue(TexturePlatformValueId(true, Face, Index), Mip.Pixels);
			}
		if (Metadata.IsError()) return "Cube output metadata exceeds its bound.";
		auto Meta = DerivedData::MakeBuildMetadata(FSharedByteBuffer::Take(std::move(MetadataBuffer)));
		if (!Meta || !Output.AddMeta(DerivedData::FValueId::FromName("Metadata"), std::move(*Meta))) return "Cube output metadata is invalid.";
		return {};
	}

	inline auto WriteVolumeTextureSharedOutput(DerivedData::FBuildOutputWriter Output, const FVolumeTexturePlatformData& Product,
		ECookTargetPlatform Platform, ECookTargetProfile Profile) -> std::string
	{
		ETextureStablePixelFormat Format;
		if (!Product.IsValid() || Product.Mips.size() > MaximumTextureMipCount || !ToVolumeStableFormat(Product.PixelFormat, Format))
			return "Volume product cannot form a complete output.";
		FByteBuffer MetadataStorage;
		FMemoryWriter Metadata(MetadataStorage, {.MaximumTotalBytes = 16 + MaximumTextureMipCount * 28});
		Metadata.WriteInteger(static_cast<uint32>(Platform)); Metadata.WriteInteger(static_cast<uint32>(Profile));
		Metadata.WriteInteger(static_cast<uint32>(Format)); Metadata.WriteInteger<uint32>(static_cast<uint32>(Product.Mips.size()));
		for (uint32 Index = 0; Index < Product.Mips.size(); ++Index)
		{
			const auto& Mip = Product.Mips[Index];
			Metadata.WriteInteger<uint32>(Mip.Width); Metadata.WriteInteger<uint32>(Mip.Height); Metadata.WriteInteger<uint32>(Mip.Depth);
			Metadata.WriteInteger<uint32>(Mip.RowPitch); Metadata.WriteInteger<uint32>(Mip.DepthPitch); Metadata.WriteInteger<uint64>(Mip.Voxels.GetSize());
			Output.AddValue(TexturePlatformValueId(false, 0, Index), Mip.Voxels);
		}
		if (Metadata.IsError()) return "Volume output metadata exceeds its bound.";
		auto Meta = DerivedData::MakeBuildMetadata(FSharedByteBuffer::Take(std::move(MetadataStorage)));
		if (!Meta || !Output.AddMeta(DerivedData::FValueId::FromName("Metadata"), std::move(*Meta))) return "Volume output metadata is invalid.";
		return {};
	}

	inline auto AssembleTextureCubeSharedOutput(const FTextureLayout& Layout) -> std::unique_ptr<FTextureCubePlatformData>
	{
		auto Product = std::make_unique<FTextureCubePlatformData>(); Product->PixelFormat = Layout.Format;
		for (uint32 Face = 0; Face < TextureCubeFaceCount; ++Face)
			Product->Faces[Face] = Layout.MakeFace(Face);
		return Product;
	}
	inline auto AssembleVolumeTextureSharedOutput(const FTextureLayout& Layout) -> std::unique_ptr<FVolumeTexturePlatformData>
	{
		auto Product = std::make_unique<FVolumeTexturePlatformData>();
		Product->PixelFormat = Layout.Format;
		Product->Mips.reserve(Layout.MipCount);
		for (uint32 Index = 0; Index < Layout.MipCount; ++Index)
		{
			const auto& Block = Layout.Mips[Index];
			Product->Mips.push_back({.Voxels = Layout.GetValue(Index).GetData(), .Width = Block.Width, .Height = Block.Height,
				.Depth = Block.Depth, .RowPitch = Block.RowPitch, .DepthPitch = Block.DepthPitch});
		}
		return Product;
	}
}
#endif
