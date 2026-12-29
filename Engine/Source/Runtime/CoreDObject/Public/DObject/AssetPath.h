#pragma once

#include "CoreMinimal.h"

#include "CoreDObjectAPI.h"
#include "IO/PackageId.h"
#include "Misc/Name.h"
#include "Misc/MountPaths.h"

namespace Durin
{
	enum class EObjectPathError : uint8
	{
		EmptyComponent, ComponentTooLong, InvalidUtf8, ReservedSeparator,
		NotAbsolute, InternedNameTooLong, PathTooLong, MissingPackageName,
		PackageSuffix, MountLookupFailed, SubobjectSuffix,
		AssetSeparator, MissingPackagePath, MultipleSubobjectSeparators,
		EmptySubobject,
	};

	enum class EObjectPathPart : uint8 { Package, PackageSegment, Asset, AssetName, Object, Subobject };

	// Owned identities allow a path failure to outlive its input views.
	struct FObjectPathError
	{
		EObjectPathError Code = EObjectPathError::NotAbsolute;
		EObjectPathPart Part = EObjectPathPart::Object;
		std::string Subject;
		size_t ActualBytes = 0;
		size_t MaximumBytes = 0;
		size_t ComponentIndex = 0;
		EMountPathError MountError = EMountPathError::None;
	};
	COREDOBJECT_API auto ToString(const FObjectPathError& Error) -> std::string;

	inline constexpr size_t MaximumObjectPathComponentBytes = 1024;
	inline constexpr size_t MaximumObjectPathBytes = 1024 * 1024;

	// TryCreate factories return success only and preserve outputs on failure.
	// Use WithDiagnostic factories at boundaries that need to report invalid input.
	// Identifies a package, including its leaf name (for example /Game/Props/Furniture).
	class FPackagePath
	{
	public:
		FPackagePath() = default;
		static auto TryCreate(std::string_view InPath, FPackagePath& OutPath) -> bool { return TryCreateWithDiagnostic(InPath, OutPath).has_value(); }
		COREDOBJECT_API static auto TryCreateWithDiagnostic(std::string_view InPath, FPackagePath& OutPath) -> std::expected<void, FObjectPathError>;
		COREDOBJECT_API static auto TryCreateProjectContent(std::string_view InPath, FPackagePath& OutPath) -> bool;
		// Stored references may name a plugin package before its mount is available.
		COREDOBJECT_API static auto TryCreateSerializedReference(std::string_view InPath, FPackagePath& OutPath) -> bool;
		static auto IsValid(std::string_view InPath) -> bool { return Validate(InPath).has_value(); }
		COREDOBJECT_API static auto IsValidPackageName(std::string_view Name) -> bool;
		auto IsValid() const -> bool { return !Path.IsNone(); }
		COREDOBJECT_API auto ToString() const -> std::string;
		COREDOBJECT_API auto GetView() const -> std::string_view;
		auto GetPackageId() const -> FPackageId { return FPackageId::FromName(Path); }
		auto GetPackageName() const -> std::string_view { const auto View = GetView(); const size_t Slash = View.find_last_of('/'); return Slash == std::string_view::npos ? View : View.substr(Slash + 1); }
		auto operator==(const FPackagePath&) const -> bool = default;
		COREDOBJECT_API auto operator<=>(const FPackagePath& Other) const -> std::strong_ordering;
	private:
		static auto Parse(std::string_view InPath, FPackagePath& OutPath, bool bSerializedReference) -> std::expected<void, FObjectPathError>;
		friend class FTopLevelAssetPath;
		friend class FSoftObjectPath;
		COREDOBJECT_API static auto Validate(std::string_view InPath) -> std::expected<void, FObjectPathError>;
		explicit FPackagePath(FName InPath) : Path(std::move(InPath)) {}
		FName Path;
		friend struct std::hash<FPackagePath>;
	};

	// Identifies one asset within a package (for example /Game/Props/Furniture.Chair).
	class FTopLevelAssetPath
	{
	public:
		FTopLevelAssetPath() = default;
		static auto TryCreate(std::string_view InPath, FTopLevelAssetPath& OutPath) -> bool { return TryCreateWithDiagnostic(InPath, OutPath).has_value(); }
		COREDOBJECT_API static auto TryCreateWithDiagnostic(std::string_view InPath, FTopLevelAssetPath& OutPath) -> std::expected<void, FObjectPathError>;
		COREDOBJECT_API static auto TryCreateSerializedReference(std::string_view InPath, FTopLevelAssetPath& OutPath) -> bool;
		static auto TryCreate(const FPackagePath& InPackagePath, std::string_view InAssetName, FTopLevelAssetPath& OutPath) -> bool { return TryCreateWithDiagnostic(InPackagePath, InAssetName, OutPath).has_value(); }
		COREDOBJECT_API static auto TryCreateWithDiagnostic(const FPackagePath& InPackagePath, std::string_view InAssetName, FTopLevelAssetPath& OutPath) -> std::expected<void, FObjectPathError>;
		auto IsValid() const -> bool { return PackagePath.IsValid() && !AssetName.IsNone(); }
		auto GetPackagePath() const -> const FPackagePath& { return PackagePath; }
		COREDOBJECT_API auto GetAssetName() const -> std::string_view;
		COREDOBJECT_API auto AppendTo(std::string& Out) const -> void;
		COREDOBJECT_API auto ToString() const -> std::string;
		auto operator==(const FTopLevelAssetPath&) const -> bool = default;
		COREDOBJECT_API auto operator<=>(const FTopLevelAssetPath& Other) const -> std::strong_ordering;
	private:
		static auto Parse(std::string_view InPath, FTopLevelAssetPath& OutPath, bool bSerializedReference) -> std::expected<void, FObjectPathError>;
		friend class FSoftObjectPath;
		FPackagePath PackagePath;
		FName AssetName;
		friend struct std::hash<FTopLevelAssetPath>;
	};

	class FSubobjectPathView
	{
	public:
		class FIterator
		{
		public:
			using value_type = std::string_view; using difference_type = std::ptrdiff_t; using iterator_category = std::forward_iterator_tag;
			COREDOBJECT_API auto operator*() const -> std::string_view;
			COREDOBJECT_API auto operator++() -> FIterator&;
			auto operator++(int) -> FIterator { FIterator Copy = *this; ++*this; return Copy; }
			auto operator==(const FIterator&) const -> bool = default;
		private:
			FIterator(std::string_view InPath, size_t InOffset) : Path(InPath), Offset(InOffset) {}
			std::string_view Path; size_t Offset = 0; friend class FSubobjectPathView;
		};
		auto begin() const -> FIterator { return FIterator(Path, 0); }
		auto end() const -> FIterator { return FIterator(Path, Path.size()); }
		COREDOBJECT_API auto size() const -> size_t;
		COREDOBJECT_API auto operator[](size_t Index) const -> std::string_view;
		auto empty() const -> bool { return Path.empty(); }
	private:
		explicit FSubobjectPathView(std::string_view InPath) : Path(InPath) {}
		std::string_view Path; friend class FSoftObjectPath;
	};

	// Identifies a package, a top-level asset, or a subobject.
	class FSoftObjectPath
	{
	public:
		FSoftObjectPath() = default;
		explicit FSoftObjectPath(const FPackagePath& InPath) { AssetPath.PackagePath = InPath; }
		explicit FSoftObjectPath(const FTopLevelAssetPath& InPath) : AssetPath(InPath) {}
		static auto TryCreate(std::string_view InPath, FSoftObjectPath& OutPath) -> bool { return TryCreateWithDiagnostic(InPath, OutPath).has_value(); }
		COREDOBJECT_API static auto TryCreateWithDiagnostic(std::string_view InPath, FSoftObjectPath& OutPath) -> std::expected<void, FObjectPathError>;
		COREDOBJECT_API static auto TryCreateSerializedReference(std::string_view InPath, FSoftObjectPath& OutPath) -> bool;
		COREDOBJECT_API static auto TryCreate(const FTopLevelAssetPath& InAssetPath, std::span<const std::string> InSubobjectNames, FSoftObjectPath& OutPath) -> bool;
		COREDOBJECT_API static auto TryCreate(const FTopLevelAssetPath& InAssetPath, FSubobjectPathView InSubobjectNames, FSoftObjectPath& OutPath) -> bool;
		auto IsValid() const -> bool { return GetPackagePath().IsValid(); }
		auto IsPackage() const -> bool { return IsValid() && AssetPath.AssetName.IsNone(); }
		auto GetAssetPath() const -> const FTopLevelAssetPath& { return AssetPath; }
		auto GetPackagePath() const -> const FPackagePath& { return AssetPath.GetPackagePath(); }
		auto GetSubobjectNames() const -> FSubobjectPathView { return FSubobjectPathView(SubobjectPath); }
		auto IsTopLevelAsset() const -> bool { return AssetPath.IsValid() && SubobjectPath.empty(); }
		COREDOBJECT_API auto AppendTo(std::string& Out) const -> void;
		COREDOBJECT_API auto ToString() const -> std::string;
		COREDOBJECT_API auto operator==(const FSoftObjectPath& Other) const -> bool;
		COREDOBJECT_API auto operator<=>(const FSoftObjectPath& Other) const -> std::strong_ordering;
	private:
		static auto Parse(std::string_view InPath, FSoftObjectPath& OutPath, bool bSerializedReference) -> std::expected<void, FObjectPathError>;
		FTopLevelAssetPath AssetPath;
		std::string SubobjectPath;
		friend struct std::hash<FSoftObjectPath>;
	};
}

template<> struct std::hash<Durin::FPackagePath> { auto operator()(const Durin::FPackagePath& Value) const noexcept -> size_t { return std::hash<Durin::FName>{}(Value.Path); } };
template<> struct std::hash<Durin::FTopLevelAssetPath> { auto operator()(const Durin::FTopLevelAssetPath& Value) const noexcept -> size_t { size_t Hash = std::hash<Durin::FPackagePath>{}(Value.PackagePath); Hash ^= std::hash<Durin::FName>{}(Value.AssetName) + 0x9e3779b9 + (Hash << 6) + (Hash >> 2); return Hash; } };
template<> struct std::hash<Durin::FSoftObjectPath> { auto operator()(const Durin::FSoftObjectPath& Value) const noexcept -> size_t { size_t SubobjectHash = 1469598103934665603ull; for (const char Character : Value.SubobjectPath) { const char Folded = Character >= 'A' && Character <= 'Z' ? Character + ('a' - 'A') : Character; SubobjectHash = (SubobjectHash ^ static_cast<uint8_t>(Folded)) * 1099511628211ull; } size_t Hash = std::hash<Durin::FTopLevelAssetPath>{}(Value.AssetPath); Hash ^= SubobjectHash + 0x9e3779b9 + (Hash << 6) + (Hash >> 2); return Hash; } };
