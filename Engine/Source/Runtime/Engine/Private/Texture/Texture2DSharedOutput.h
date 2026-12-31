#pragma once

#include "CoreMinimal.h"
#include "Asset/CookedAsset.h"
#include "Texture/Texture2DData.h"

#if DURIN_WITH_EDITOR
#include "DerivedDataBuildOutput.h"
#include "TexturePlatformFormat.h"
#include "TextureOutputLayout.h"

namespace Durin::TexturePrivate
{
	// Reads bounded descriptors only. No source resolution, archive payload or
	// disposable platform product is required for semantic validation.
	inline auto ReadTexture2DOutputLayout(const DerivedData::FBuildOutput& Output,
		ECookTargetPlatform Platform, ECookTargetProfile Profile, FTextureLayout& Layout) -> std::string
	{
		if ((Platform != ECookTargetPlatform::Win64
				&& Platform != ECookTargetPlatform::MacOS)
			|| (Profile != ECookTargetProfile::Game && Profile != ECookTargetProfile::EditorValidation)
			|| Output.GetSchema() != "Texture2D.Output" || Output.GetSchemaVersion() != 3)
			return "Texture output schema or target is unsupported.";
		const auto* Meta = Output.FindMeta(DerivedData::FValueId::FromName("Metadata"));
		if (!Meta) return "Texture output metadata is missing.";
		const auto Metadata = Meta->GetView();
		const auto Format = Metadata.Find("Format").AsUInt64(UINT64_MAX);
		const auto Mips = Metadata.Find("Mips").AsArrayView();
		const uint32 MipCount = Mips.Num();
		if (Metadata.Num() != 4 || Format > UINT32_MAX
			|| Metadata.Find("Platform").AsUInt64(UINT64_MAX) != static_cast<uint32>(Platform)
			|| Metadata.Find("Profile").AsUInt64(UINT64_MAX) != static_cast<uint32>(Profile)
			|| !FromTexture2DStableFormat(uint32(Format), Layout.Format) || MipCount == 0
			|| MipCount > FTextureLayout::MaxMips || Output.GetValues().size() != MipCount)
			return "Texture output header is invalid.";
		Layout.MipCount = MipCount;
		Layout.Values = Output.GetValues();
		const auto MipId = DerivedData::FValueId::FromName("Durin.Texture2D.Mip");
		uint64 Total = 0;
		for (const auto& Item : Output.GetMetadata()) Total += Item.Object.GetBytes().GetSize();
		for (uint32 Index = 0; auto Field : Mips)
		{
			const auto Descriptor = Field.AsObjectView();
			const auto Width = Descriptor.Find("Width").AsUInt32();
			const auto Height = Descriptor.Find("Height").AsUInt32();
			const auto Pitch = Descriptor.Find("RowPitch").AsUInt64(UINT64_MAX);
			const auto Size = Descriptor.Find("Size").AsUInt64(UINT64_MAX);
			if (Descriptor.Num() != 4 || Width == 0 || Height == 0
				|| Width > MaximumTexture2DDimension || Height > MaximumTexture2DDimension || Pitch > UINT32_MAX
				|| Total > MaximumTexturePayloadBytes || Size > MaximumTexturePayloadBytes - Total)
				return "Texture output mip extent is invalid.";
			Total += Size;
			const FTextureLayout::FMip Mip{.Width = Width, .Height = Height, .RowPitch = uint32(Pitch)};
			if (auto Error = Layout.AddMip(Index, 0, Mip, MipId.MakeIndexed(Index), Size); !Error.empty()) return Error;
			++Index;
		}
		return {};
	}

	inline auto WriteTexture2DSharedOutput(DerivedData::FBuildOutputWriter Output, const FTexturePlatformData& Product,
		ECookTargetPlatform Platform, ECookTargetProfile Profile)
		-> std::string
	{
		ETextureStablePixelFormat Format;
		if (!Product.IsValid() || Product.Mips.size() > MaximumTextureMipCount
			|| !ToTexture2DStableFormat(Product.PixelFormat, Format))
			return "Texture product cannot form a complete output.";
		FCbWriter Metadata;
		Metadata.AddUInt64(static_cast<uint32>(Format), "Format");
		Metadata.BeginArray("Mips");
		for (size_t Index = 0; Index < Product.Mips.size(); ++Index)
		{
			const auto& Mip = Product.Mips[Index];
			Metadata.BeginObject();
			Metadata.AddUInt64(Mip.Height, "Height");
			Metadata.AddUInt64(Mip.RowPitch, "RowPitch");
			Metadata.AddUInt64(Mip.Pixels.GetSize(), "Size");
			Metadata.AddUInt64(Mip.Width, "Width");
			Metadata.EndObject();
			Output.AddValue(DerivedData::FValueId::FromName("Durin.Texture2D.Mip").MakeIndexed(Index), Mip.Pixels);
		}
		Metadata.EndArray();
		Metadata.AddUInt64(static_cast<uint32>(Platform), "Platform");
		Metadata.AddUInt64(static_cast<uint32>(Profile), "Profile");
		if (!Output.AddMeta(DerivedData::FValueId::FromName("Metadata"), Metadata.SaveObject())) return "Texture output metadata is invalid.";
		return {};
	}

}
#endif
