#include "Asset/PackageSerialization.h"
#include "CookOutputInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/RegistryOperations.h"
#include "AssetRegistryOperationsInternal.h"
#include "DObject/PackageLinker.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"

namespace Durin
{
	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)}); }
	}

	static auto RemapCookPackages(ObjectPackage::FLinkerTables& Linker,
		const std::unordered_map<FPackagePath, FPackagePath>& Mappings) -> std::expected<void, UnifiedError::FError>
	{
		auto FindDestination = [&](const FPackagePath& Source) -> const FPackagePath* {
			const auto It = Mappings.find(Source);
			return It == Mappings.end() ? nullptr : &It->second;
		};
		auto RemapObjectPath = [&](const FSoftObjectPath& Source,
			std::string_view DestinationAssetName, FSoftObjectPath& Out) -> bool {
			const FPackagePath* Destination = FindDestination(
				Source.GetPackagePath());
			if (!Destination) return false;
			FTopLevelAssetPath AssetPath;
			if (!FTopLevelAssetPath::TryCreate(*Destination,
				DestinationAssetName, AssetPath)) return false;
			return FSoftObjectPath::TryCreate(
				AssetPath, Source.GetSubobjectNames(), Out);
		};
		std::function<bool(ObjectPackage::FPropertyTypeName,
			ObjectPackage::FSerializedValue&)> RewriteValue;
		RewriteValue = [&](ObjectPackage::FPropertyTypeName Type,
			ObjectPackage::FSerializedValue& Value) -> bool {
			using K = ObjectPackage::EValueKind;
			if (Type.GetKind() == K::HardReference && Value.Reference.IsImport())
			{
				if (Value.Reference.GetTableIndex() >= Linker.Imports.size()) return false;
				return true;
			}
			if (Type.GetKind() == K::SoftReference && !Value.Text.empty())
			{
				FSoftObjectPath Source;
				FSoftObjectPath Destination;
				if (!FSoftObjectPath::TryCreate(Value.Text, Source)) return false;
				if (const FPackagePath* Remapped = FindDestination(
					Source.GetPackagePath());
					Remapped && RemapObjectPath(
						Source, Remapped->GetPackageName(), Destination))
				{
					Value.Text = Destination.ToString();
				}
				return true;
			}
			if (Type.GetKind() == K::Struct)
			{
				for (auto& Tag : Value.Properties)
					if (!RewriteValue(Tag.Type, Tag.Value)) return false;
			}
			else if (Type.GetKind() == K::Array || Type.GetKind() == K::FixedArray)
			{
				for (auto& Element : Value.Elements)
					if (!RewriteValue(Type.GetParameter(0), Element)) return false;
			}
			else if (Type.GetKind() == K::Map)
			{
				if (Value.Elements.size() % 2 != 0) return false;
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					if (!RewriteValue(Type.GetParameters()[Index % 2], Value.Elements[Index])) return false;
			}
			return true;
		};
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties)
				if (!RewriteValue(Property.Type, Property.Value))
					return Error(PackageReadErrors::CorruptFile, "DAST reference value has an invalid shape.");
		std::vector<ObjectPackage::FPackageImport> Imports;
		std::vector<uint32> ImportRemap(Linker.Imports.size());
		for (size_t Index = 0; Index < Linker.Imports.size(); ++Index)
		{
			auto Import = Linker.Imports[Index];
			FSoftObjectPath DestinationObject;
			if (RemapObjectPath(Import.ObjectPath,
				Import.ObjectPath.GetAssetPath().GetAssetName(), DestinationObject))
				Import.ObjectPath = std::move(DestinationObject);
			const auto Existing = std::ranges::find(Imports, Import);
			if (Existing == Imports.end())
			{
				ImportRemap[Index] = Imports.size();
				Imports.push_back(std::move(Import));
			}
			else ImportRemap[Index] = std::distance(Imports.begin(), Existing);
		}
		auto RemapValue = [&](this auto&& Self, ObjectPackage::FSerializedValue& Value) -> void {
			if (Value.Reference.IsImport())
			{
				ObjectPackage::FPackageIndex Remapped;
				ObjectPackage::FPackageIndex::TryImport(
					ImportRemap[Value.Reference.GetTableIndex()], Remapped);
				Value.Reference = Remapped;
			}
			for (auto& Tag : Value.Properties) Self(Tag.Value);
			for (auto& Element : Value.Elements) Self(Element);
		};
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties) RemapValue(Property.Value);
		Linker.Imports = std::move(Imports);
		for (FPackagePath& Reference : Linker.Metadata.HardPackageDependencies)
			if (const FPackagePath* Destination = FindDestination(Reference))
				Reference = *Destination;
		for (FPackagePath& Reference : Linker.Metadata.SoftPackageDependencies)
			if (const FPackagePath* Destination = FindDestination(Reference))
				Reference = *Destination;
		for (auto* References : {&Linker.Metadata.HardPackageDependencies,
			&Linker.Metadata.SoftPackageDependencies})
		{
			std::ranges::sort(*References);
			References->erase(std::ranges::unique(*References).begin(), References->end());
		}
		for (auto& Asset : Linker.Metadata.TopLevelAssets)
			if (Asset.RedirectDestination.IsValid())
			{
				FSoftObjectPath Destination;
				if (const FPackagePath* Remapped = FindDestination(
					Asset.RedirectDestination.GetPackagePath());
					Remapped && RemapObjectPath(Asset.RedirectDestination,
						Remapped->GetPackageName(), Destination))
					Asset.RedirectDestination = std::move(Destination);
			}
		return {};
	}

	auto CanonicalizeAssetPackageForCook(
		FByteView Bytes,
		FByteView BulkBytes,
		const FPackagePath& PackagePath,
		FByteBuffer& OutBytes,
		FByteBuffer& OutBulkBytes) -> std::expected<void, UnifiedError::FError>
	{
		return CanonicalizeAssetPackageForCook(
			Bytes, BulkBytes, PackagePath, PackagePath, OutBytes, OutBulkBytes);
	}

	auto CanonicalizeAssetPackageForCook(
		FByteView Bytes,
		FByteView BulkBytes,
		const FPackagePath& SourcePackagePath,
		const FPackagePath& OutputPackagePath,
		FByteBuffer& OutBytes,
		FByteBuffer& OutBulkBytes) -> std::expected<void, UnifiedError::FError>
	{
		return AssetPrivate::CanonicalizeCookOutput(Bytes, BulkBytes, SourcePackagePath, OutputPackagePath, OutBytes, OutBulkBytes, {});
	}

	auto AssetPrivate::CanonicalizeCookOutput(FByteView Bytes, FByteView BulkBytes, const FPackagePath& SourcePackagePath,
		const FPackagePath& OutputPackagePath, FByteBuffer& OutBytes, FByteBuffer& OutBulkBytes,
		const std::map<FPackagePath, std::pair<FSoftObjectPath, const DClass*>>& GeneratedExports)
		-> std::expected<void, UnifiedError::FError>
	{
		OutBytes.clear();
		OutBulkBytes.clear();
		ObjectPackage::FLinkerTables Linker;
		if (auto Read = TaggedPackage::ReadLinker({Bytes, BulkBytes, SourcePackagePath}, Linker); !Read)
			return Read;
		const bool bRelocate = SourcePackagePath != OutputPackagePath;
		auto& Assets = Linker.Metadata.TopLevelAssets;
		const bool bHasTags = std::ranges::any_of(Assets, [](const auto& Asset) {
			return !Asset.TagsAndValues.empty();
		});
		auto IsRedirector = [](const auto& Asset) { return Asset.RedirectDestination.IsValid(); };
		if (!Assets.empty() && std::ranges::all_of(Assets, IsRedirector))
			return Error(PackageReadErrors::CorruptFile,
				"CookCanonicalizationRedirectorPackage: redirector packages are uncooked-only.");
		if (bRelocate)
		{
			if (Assets.empty() || std::ranges::any_of(Assets, IsRedirector))
				return Error(AssetLoadErrors::InvalidPackageType, "Only a real DAST asset package can be relocated.");
			Linker.Metadata.PackagePath = OutputPackagePath;
			for (auto& Asset : Assets)
			{
				FTopLevelAssetPath Relocated;
				if (!FTopLevelAssetPath::TryCreate(OutputPackagePath, Asset.AssetPath.GetAssetName(), Relocated))
					return Error(AssetLoadErrors::InvalidPath, "Relocated top-level asset identity is invalid.");
				Asset.AssetPath = std::move(Relocated);
			}
		}

		std::unordered_map<FPackagePath, FPackagePath> Mappings;
		auto ResolveReference = [&](const FPackagePath& Path,
			std::string_view ExpectedClassName, std::string_view Route, const FSoftObjectPath* ObjectPath = nullptr) -> std::expected<void, Durin::UnifiedError::FError> {
			DClass* ExpectedClass = nullptr;
			if (!ExpectedClassName.empty())
			{
				ExpectedClass = FindClassByQualifiedName(FName(ExpectedClassName));
				if (!ExpectedClass)
					return Error(Durin::AssetLoadErrors::UnknownClass, std::format(
						"CookCanonicalizationUnknownExpectedClass: {} expects unavailable class {}.",
						Route, ExpectedClassName));
			}
			if (const auto Export = GeneratedExports.find(Path); Export != GeneratedExports.end())
			{
				const auto& [Target, Class] = Export->second;
				if ((ObjectPath && *ObjectPath != Target) || (ExpectedClass && !Class->IsChildOf(ExpectedClass)))
					return Error(AssetLoadErrors::TypeMismatch, "Invalid generated export at " + std::string(Route));
				return {};
			}
			const FPackagePathResolveResult Resolution = Durin::ResolvePackagePathForOperation(
				Path, {.ExpectedClass = ExpectedClass});
			if (!Resolution)
			{
				auto ResolutionError = AssetPathResolutionError(Resolution);
				ResolutionError.PushContext("operation", std::format("CookCanonicalizationUnresolvedReference: {} at {}", Path.ToString(), Route));
				return std::unexpected(std::move(ResolutionError));
			}
			if (!Resolution.FinalPackageData
				|| (!Resolution.FinalPackageData->TopLevelAssets.empty() && std::ranges::all_of(Resolution.FinalPackageData->TopLevelAssets, &FAssetData::IsRedirector)))
				return Error(Durin::AssetLoadErrors::InvalidPackageType, "Cook canonicalization resolved a reference to a non-asset package.");
			if (Resolution.FinalPath == Path) return {};
			const auto [It, Inserted] = Mappings.emplace(Path, Resolution.FinalPath);
			if (!Inserted && It->second != Resolution.FinalPath)
				return Error(Durin::AssetLoadErrors::StaleData, "Cook canonicalization observed inconsistent redirect resolution.");
			return {};
		};
		for (const FPackagePath& Dependency : Linker.Metadata.HardPackageDependencies)
			if (auto Result = ResolveReference(Dependency, {}, "package dependency table"); !Result) return Result;

		// Cook needs the target and expected class, not an index of reference occurrences.
		auto ResolveValue = [&](auto&& Self, ObjectPackage::FPropertyTypeName Type,
			const ObjectPackage::FSerializedValue& Value, const std::string& Route)
			-> std::expected<void, UnifiedError::FError>
		{
			using K = ObjectPackage::EValueKind;
			if (Type.GetKind() == K::HardReference && Value.Reference.IsImport())
			{
				const auto& Target = Linker.Imports[Value.Reference.GetTableIndex()].ObjectPath;
				return ResolveReference(Target.GetPackagePath(), Type.GetQualifiedName(), Route, &Target);
			}
			if (Type.GetKind() == K::SoftReference && !Value.Text.empty())
			{
				FSoftObjectPath Target;
				if (!FSoftObjectPath::TryCreate(Value.Text, Target))
					return Error(PackageReadErrors::CorruptFile, "Invalid soft reference at " + Route);
				return ResolveReference(Target.GetPackagePath(), Type.GetQualifiedName(), Route, &Target);
			}
			for (const auto& Field : Value.Properties)
				if (auto Result = Self(Self, Field.Type, Field.Value, Route + "." + Field.FieldName); !Result)
					return Result;
			const bool bMap = Type.GetKind() == K::Map;
			for (size_t Index = bMap ? 1 : 0; Index < Value.Elements.size(); Index += bMap ? 2 : 1)
				if (auto Result = Self(Self, Type.GetParameter(bMap ? 1 : 0), Value.Elements[Index],
					bMap ? Route + "{value}" : std::format("{}[{}]", Route, Index)); !Result)
					return Result;
			return {};
		};
		for (const auto& Export : Linker.Exports)
			for (const auto& Tag : Export.Properties)
				if (auto Result = ResolveValue(ResolveValue, Tag.Type, Tag.Value,
					Tag.DeclaringType + "::" + Tag.FieldName); !Result) return Result;

		if (!bRelocate && Mappings.empty() && !bHasTags)
		{
			OutBytes.assign(Bytes.begin(), Bytes.end());
			OutBulkBytes.assign(BulkBytes.begin(), BulkBytes.end());
			return {};
		}
		if (!Mappings.empty())
		{
			if (auto Result = RemapCookPackages(Linker, Mappings); !Result) return Result;
		}
		for (auto& Asset : Assets) Asset.TagsAndValues.clear();
		if (auto Result = ObjectPackage::WritePackage(Linker, OutBytes, OutBulkBytes); !Result)
			return std::unexpected(ObjectPackage::ToError(Result));
		if (!Mappings.empty() && !std::ranges::equal(OutBulkBytes, BulkBytes))
			return Error(PackageReadErrors::CorruptFile, "Reference rewrite unexpectedly changed the package bulk closure.");
		return {};
	}
}
