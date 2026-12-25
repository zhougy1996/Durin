#include "Asset/PackageSchema.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetPackageTaggedCodec.h"
#include "AssetPackageByteSource.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/PackageTypeSignature.h"
#include "Misc/FileHelper.h"

namespace Durin
{
	auto FReflectionSchemaCatalog::Capture() -> FReflectionSchemaCatalog
	{
		FReflectionSchemaCatalog Result;
		std::unordered_set<const FProperty*> CapturedRouteProperties;
		auto CaptureRoutes = [&](this auto&& Self, FProperty* Property, std::string DeclaringType) -> void {
			if (!Property || DeclaringType.empty() || !CapturedRouteProperties.insert(Property).second) return;
			if (const FPropertyDeprecation* Deprecation = Property->GetDeprecation())
			{
				FReflectionDeprecatedPropertyRoute Route{
					.DeclaringType = DeclaringType,
					.DeprecatedPropertyName = Property->NamePrivate.ToString(),
					.StoredName = Deprecation->HistoricalName.ToString(),
					.Kind = PackagePrivate::GetSerializedKind(*Property),
					.TypeSignature = PackagePrivate::GetSerializedTypeSignature(Property)};
				Result.DeprecatedPropertyRoutes.push_back(std::move(Route));
			}
			if (Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Struct)
			{
				auto* StructProperty = static_cast<FStructProperty*>(Property);
				if (DStruct* Struct = StructProperty->GetStruct())
					Struct->ForEachProperty([&](FProperty* Nested) {
						Self(Nested, Struct->GetQualifiedName().ToString());
					}, EPropertyScope::DeclaredOnly);
			}
			else if (Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Array)
				Self(static_cast<FArrayProperty*>(Property)->GetInner(), DeclaringType);
			else if (Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Map)
			{
				auto* MapProperty = static_cast<FMapProperty*>(Property);
				Self(MapProperty->GetKeyProp(), DeclaringType);
				Self(MapProperty->GetValueProp(), DeclaringType);
			}
		};
		for (const FSerializedReflectionAlias& Alias : CaptureSerializedReflectionAliases())
		{
			EAssetReflectedIdentityKind Kind = EAssetReflectedIdentityKind::Class;
			if (Alias.Kind == ESerializedReflectedKind::Struct) Kind = EAssetReflectedIdentityKind::Struct;
			else if (Alias.Kind == ESerializedReflectedKind::Enum) Kind = EAssetReflectedIdentityKind::Enum;
			Result.SerializedAliases.push_back({Alias.StoredName, Alias.CurrentName, Kind});
		}
		std::ranges::sort(Result.SerializedAliases, {}, &FReflectionSerializedAlias::StoredIdentity);
		for (const FSerializedPropertyAlias& Alias : CaptureSerializedPropertyAliases())
			Result.SerializedPropertyAliases.push_back({
				Alias.DeclaringType, Alias.StoredName, Alias.CurrentName});
		std::ranges::sort(Result.SerializedPropertyAliases, [](const auto& Left, const auto& Right) {
			return std::tie(Left.DeclaringType, Left.StoredName)
				< std::tie(Right.DeclaringType, Right.StoredName);
		});
		for (DClass* Class : GetDerivedClasses(DObject::StaticClass(), true))
		{
			if (!Class || Class->GetQualifiedName().IsNone()) continue;
			FReflectionSchemaClass Entry;
			Entry.QualifiedName = Class->GetQualifiedName().ToString();
			Entry.bConstructible = Class->ClassConstructor != nullptr;
			for (DClass* Ancestor = Class; Ancestor; Ancestor = Ancestor->GetSuperClass())
				Entry.Ancestry.push_back(Ancestor->GetQualifiedName().ToString());
			for (DClass* Declaring = Class; Declaring; Declaring = Declaring->GetSuperClass())
			{
				Declaring->ForEachProperty([&](FProperty* Property) {
					CaptureRoutes(Property, Declaring->GetQualifiedName().ToString());
					if (Property->GetDeprecation()) return;
					Entry.Fields.push_back({
						.DeclaringType = Declaring->GetQualifiedName().ToString(),
						.Name = Property->NamePrivate.ToString(),
						.Kind = PackagePrivate::GetSerializedKind(*Property),
						.TypeSignature = PackagePrivate::GetSerializedTypeSignature(Property)});
				}, EPropertyScope::DeclaredOnly);
			}
			std::ranges::sort(Entry.Ancestry);
			std::ranges::sort(Entry.Fields, [](const auto& Left, const auto& Right) {
				return std::tie(Left.DeclaringType, Left.Name) < std::tie(Right.DeclaringType, Right.Name);
			});
			Result.Classes.push_back(std::move(Entry));
		}
		std::ranges::sort(Result.Classes, {}, &FReflectionSchemaClass::QualifiedName);
		std::ranges::sort(Result.DeprecatedPropertyRoutes, [](const auto& Left, const auto& Right) {
			return std::tie(Left.DeclaringType, Left.StoredName, Left.TypeSignature)
				< std::tie(Right.DeclaringType, Right.StoredName, Right.TypeSignature);
		});
		return Result;
	}

	auto FReflectionSchemaCatalog::FindDeprecatedPropertyRoute(
		std::string_view DeclaringType, std::string_view StoredName,
		DurinCodeGen::EPropertyGenFlags Kind, std::string_view TypeSignature) const
		-> const FReflectionDeprecatedPropertyRoute*
	{
		if (const FReflectionSchemaClass* Class = FindClass(DeclaringType))
			if (const FReflectionSchemaField* Field = FindField(*Class, DeclaringType, StoredName);
				Field && Field->Kind == Kind && Field->TypeSignature == TypeSignature) return nullptr;
		const FReflectionDeprecatedPropertyRoute* Match = nullptr;
		for (const FReflectionDeprecatedPropertyRoute& Route : DeprecatedPropertyRoutes)
		{
			if (Route.DeclaringType != DeclaringType || Route.StoredName != StoredName
				|| Route.Kind != Kind || Route.TypeSignature != TypeSignature) continue;
			if (Match) return nullptr;
			Match = &Route;
		}
		return Match;
	}

	auto FReflectionSchemaCatalog::FindSerializedAlias(std::string_view StoredIdentity) const
		-> const FReflectionSerializedAlias*
	{
		const auto It = std::ranges::lower_bound(
			SerializedAliases, StoredIdentity, {}, &FReflectionSerializedAlias::StoredIdentity);
		return It != SerializedAliases.end() && It->StoredIdentity == StoredIdentity ? &*It : nullptr;
	}

	auto FReflectionSchemaCatalog::FindSerializedPropertyAlias(
		std::string_view DeclaringType,
		std::string_view StoredName) const -> const FReflectionSerializedPropertyAlias*
	{
		const auto Key = std::pair(DeclaringType, StoredName);
		const auto It = std::ranges::lower_bound(
			SerializedPropertyAliases, Key, {}, [](const auto& Alias) {
				return std::pair(std::string_view(Alias.DeclaringType), std::string_view(Alias.StoredName));
			});
		return It != SerializedPropertyAliases.end()
			&& It->DeclaringType == DeclaringType && It->StoredName == StoredName ? &*It : nullptr;
	}

	auto FReflectionSchemaCatalog::FindClass(std::string_view QualifiedName) const -> const FReflectionSchemaClass*
	{
		const auto It = std::ranges::lower_bound(Classes, QualifiedName, {}, &FReflectionSchemaClass::QualifiedName);
		return It != Classes.end() && It->QualifiedName == QualifiedName ? &*It : nullptr;
	}

	auto FReflectionSchemaCatalog::FindField(
		const FReflectionSchemaClass& ObjectClass,
		std::string_view DeclaringType,
		std::string_view Name) const -> const FReflectionSchemaField*
	{
		if (!std::ranges::binary_search(ObjectClass.Ancestry, DeclaringType)) return nullptr;
		const auto It = std::ranges::lower_bound(ObjectClass.Fields, std::pair(DeclaringType, Name), {}, [](const auto& Field) {
			return std::pair(std::string_view(Field.DeclaringType), std::string_view(Field.Name));
		});
		return It != ObjectClass.Fields.end() && It->DeclaringType == DeclaringType && It->Name == Name ? &*It : nullptr;
	}

	auto InspectAssetPackageSchema(IFileHandle& Handle,
		const FPackagePath& PackagePath, const FReflectionSchemaCatalog& Catalog,
		FPackageSchemaInspection& OutInspection, FPackageSchemaReadStats* OutStats,
		bool bIncludeNestedMigrationEvidence,
		const FPackageReadCancellationCheck& IsCancellationRequested) -> std::expected<void, Durin::UnifiedError::FError>
	{
		FPackageSchemaReadStats LocalStats;
		FPackageSchemaReadStats& Stats = OutStats ? *OutStats : LocalStats;
		AssetPrivate::FBorrowedFileAssetPackageByteSource FileSource(Handle);
		AssetPrivate::FCountingAssetPackageByteSource Source(FileSource, Stats);
		OutInspection = {};
		return AssetPrivate::TaggedPackage::InspectSchema(Source, PackagePath, Catalog, OutInspection,
			&Stats, bIncludeNestedMigrationEvidence, IsCancellationRequested);
	}
}
