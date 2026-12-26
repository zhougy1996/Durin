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
	template <typename TOutput>
	inline auto ReadTexture2DOutputLayout(const TOutput& Output,
		ECookTargetPlatform Platform, ECookTargetProfile Profile, FTextureLayout& Layout) -> std::string
	{
		if ((Platform != ECookTargetPlatform::Win64
				&& Platform != ECookTargetPlatform::MacOS)
			|| (Profile != ECookTargetProfile::Game && Profile != ECookTargetProfile::EditorValidation)
			|| Output.GetSchema() != "Texture2D.Output" || Output.GetSchemaVersion() != 3)
			return "Texture output schema or target is unsupported.";
		const auto Metadata = Output.FindMeta(DerivedData::FValueId::FromName("Metadata"));
		const auto Format = Metadata.Find("Format").AsUInt64(); const auto Mips = Metadata.Find("Mips").AsArray();
		if (!Metadata.IsValid() || Metadata.Num() != 4 || !Format || *Format > UINT32_MAX
			|| Metadata.Find("Platform").AsUInt64() != static_cast<uint32>(Platform)
			|| Metadata.Find("Profile").AsUInt64() != static_cast<uint32>(Profile)
			|| !FromTexture2DStableFormat(uint32(*Format), Layout.Format) || !Mips.IsValid() || Mips.Num() == 0
			|| Mips.Num() > FTextureLayout::MaxMips || Output.GetValues().size() != Mips.Num())
			return "Texture output header is invalid.";
		Layout.MipCount = Mips.Num();
		Layout.Values = Output.GetValues();
		const auto MipId = DerivedData::FValueId::FromName("Durin.Texture2D.Mip");
		const auto Fields = Mips.GetFields();
		uint64 Total = 0;
		for (const auto& Item : Output.GetMetadata()) Total += Item.Object.GetBytes().GetSize();
		for (uint32 Index = 0; Index < Layout.MipCount; ++Index)
		{
			const auto Descriptor = Fields[Index].AsObject(); const auto Width = Descriptor.Find("Width").AsUInt64();
			const auto Height = Descriptor.Find("Height").AsUInt64(); const auto Pitch = Descriptor.Find("RowPitch").AsUInt64();
			const auto Size = Descriptor.Find("Size").AsUInt64();
			if (Descriptor.Num() != 4 || !Width || !Height || !Pitch || !Size || *Width == 0 || *Height == 0
				|| *Width > MaximumTexture2DDimension || *Height > MaximumTexture2DDimension || *Pitch > UINT32_MAX
				|| Total > MaximumTexturePayloadBytes || *Size > MaximumTexturePayloadBytes - Total)
				return "Texture output mip extent is invalid.";
			Total += *Size;
			const FTextureLayout::FMip Mip{.Width = uint32(*Width), .Height = uint32(*Height), .RowPitch = uint32(*Pitch)};
			if (auto Error = Layout.AddMip(Index, 0, Mip, MipId.MakeIndexed(Index), *Size); !Error.empty()) return Error;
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
		FCbWriter Metadata, Mips;
		Metadata.AddUInt64(static_cast<uint32>(Platform), "Platform"); Metadata.AddUInt64(static_cast<uint32>(Profile), "Profile");
		Metadata.AddUInt64(static_cast<uint32>(Format), "Format");
		for (size_t Index = 0; Index < Product.Mips.size(); ++Index)
		{
			const auto& Mip = Product.Mips[Index];
			FCbWriter Descriptor; Descriptor.AddUInt64(Mip.Width, "Width"); Descriptor.AddUInt64(Mip.Height, "Height");
			Descriptor.AddUInt64(Mip.RowPitch, "RowPitch"); Descriptor.AddUInt64(Mip.Pixels.GetSize(), "Size");
			auto Object = Descriptor.SaveObject(); if (!Object || !Mips.AddObject(std::move(*Object))) return "Texture mip metadata is invalid.";
			Output.AddValue(DerivedData::FValueId::FromName("Durin.Texture2D.Mip").MakeIndexed(Index), Mip.Pixels);
		}
		auto Array = Mips.SaveArray(); if (!Array || !Metadata.AddArray(std::move(*Array), "Mips")) return "Texture mip table is invalid.";
		auto Meta = Metadata.SaveObject();
		if (!Meta || !Output.AddMeta(DerivedData::FValueId::FromName("Metadata"), std::move(*Meta))) return "Texture output metadata is invalid.";
		return {};
	}

}
#endif
