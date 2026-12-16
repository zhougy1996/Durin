#pragma once

#include "DObject/PackageFormat.h"
#include "DObject/PackageLinker.h"
#include "Misc/FileHelper.h"

namespace Durin::Testing
{
	// Read the actual wire tags of a stable test fixture, without loading objects.
	inline auto ReadTestLinker(const std::filesystem::path& File, const FPackagePath& Path,
		ObjectPackage::FLinkerTables& Out) -> bool
	{
		const auto Main = FFileHelper::LoadFileToArray(File);
		if (!Main) return false;
		auto Companion = File;
		Companion.replace_extension(".dbulk");
		FByteBuffer Bulk;
		if (std::filesystem::exists(Companion))
		{
			auto Bytes = FFileHelper::LoadFileToArray(Companion);
			if (!Bytes) return false;
			Bulk = std::move(*Bytes);
		}
		return bool(ObjectPackage::ReadPackage(*Main, Bulk, Path, Out));
	}

	inline auto FindTestTag(std::span<const ObjectPackage::FPropertyTag> Tags, std::string_view Name)
		-> const ObjectPackage::FPropertyTag*
	{
		const auto It = std::ranges::find(Tags, Name, &ObjectPackage::FPropertyTag::FieldName);
		return It == Tags.end() ? nullptr : &*It;
	}

	inline auto FindTestTag(const ObjectPackage::FLinkerTables& Linker, std::string_view Name)
		-> const ObjectPackage::FPropertyTag*
	{
		return Linker.Exports.empty() ? nullptr : FindTestTag(Linker.Exports.front().Properties, Name);
	}
}
