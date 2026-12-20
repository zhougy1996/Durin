#pragma once

#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"

namespace Durin
{
	enum class EPackageExtension : uint8
	{
		Unspecified,
		Asset,
		Map,
	};

	namespace PackageFiles
	{
		inline constexpr char AssetExtension[] = ".dasset";
		inline constexpr char MapExtension[] = ".dmap";
		inline constexpr char BulkExtension[] = ".dbulk";

		inline auto ParseExtension(std::string_view Extension) -> EPackageExtension
		{
			if (Extension == MapExtension) return EPackageExtension::Map;
			return Extension == AssetExtension ? EPackageExtension::Asset : EPackageExtension::Unspecified;
		}

		inline auto IsPackage(const std::filesystem::path& File) -> bool
		{
			return ParseExtension(File.extension().generic_string()) != EPackageExtension::Unspecified;
		}

		// The mount result is a stem. Dots in a parent directory have no bearing on it.
		inline auto Destination(std::filesystem::path Stem, EPackageExtension Extension = EPackageExtension::Asset)
			-> std::filesystem::path
		{
			if (Stem.empty() || Extension == EPackageExtension::Unspecified) return {};
			Stem += Extension == EPackageExtension::Map ? MapExtension : AssetExtension;
			return Stem;
		}

		inline auto Alternate(std::filesystem::path Main) -> std::filesystem::path
		{
			return Main.replace_extension(Main.extension() == MapExtension ? AssetExtension : MapExtension);
		}

		// Never choose between two owners of the same logical name and bulk file.
		inline auto FindExisting(const std::filesystem::path& Stem)
			-> std::expected<std::filesystem::path, std::error_code>
		{
			if (Stem.empty()) return std::unexpected(std::make_error_code(std::errc::invalid_argument));
			const auto Map = Destination(Stem, EPackageExtension::Map);
			const auto Asset = Destination(Stem);
			std::error_code Error;
			const bool HasMap = std::filesystem::exists(Map, Error);
			if (Error) return std::unexpected(Error);
			const bool HasAsset = std::filesystem::exists(Asset, Error);
			if (Error) return std::unexpected(Error);
			if (HasMap && HasAsset) return std::unexpected(std::make_error_code(std::errc::file_exists));
			if (HasMap) return Map;
			if (HasAsset) return Asset;
			return std::unexpected(std::make_error_code(std::errc::no_such_file_or_directory));
		}

		// UI previews and creation preflight must explicitly specify the prospective extension.
		inline auto ExistingOrDestination(const std::filesystem::path& Stem, EPackageExtension Extension)
			-> std::expected<std::filesystem::path, std::error_code>
		{
			if (Extension == EPackageExtension::Unspecified) return std::unexpected(std::make_error_code(std::errc::invalid_argument));
			auto File = FindExisting(Stem);
			if (!File && File.error() == std::errc::no_such_file_or_directory) return Destination(Stem, Extension);
			return File;
		}

		inline auto CheckAlternate(const std::filesystem::path& Main) -> std::error_code
		{
			std::error_code Error;
			if (std::filesystem::exists(Alternate(Main), Error)) return std::make_error_code(std::errc::file_exists);
			return Error;
		}

		inline auto Bulk(std::filesystem::path Main) -> std::filesystem::path
		{
			return Main.replace_extension(BulkExtension);
		}
	}
}
