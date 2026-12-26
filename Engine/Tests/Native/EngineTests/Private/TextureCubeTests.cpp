#include "NativeCookFixture.h"
#include "NativePackageTestSupport.h"
#include "NativeAssetRenameTestSupport.h"
#include "Tasks/TaskScheduler.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Load.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "Import/EditorReimportHandler.h"
#include "Asset/SourceHint.h"
#include "Asset/AssetImportData.h"
#include "AssetForge/Builtins/TextureCubeImport.h"
#include "AssetForge/Builtins/TextureCubeFactory.h"
#include "Texture/TextureCubeFactoryTestSupport.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "Asset/Cook.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Scan.h"
#include "DObject/DObjectGlobals.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "RenderingThread.h"
#include "Serialization/Archive.h"
#include "Texture/TextureCube.h"
#include "Texture/TextureSource.h"
#include "Texture/TextureCubeBuild.h"
#include "Texture/TextureDerivedData.h"
#include "Asset/AssetCompilingManager.h"

#include <gtest/gtest.h>

#include "NativeDObjectTestSupport.h"

TEST(FTextureCubeFactoryTests, ClassLookupDisambiguatesOverlappingExtensions)
{
	const std::vector<const Durin::DFactory*> CubeCandidates =
		Durin::DFactory::FindFactories(Durin::DTextureCube::StaticClass(), ".PNG");
	ASSERT_EQ(CubeCandidates.size(), 1u);
	EXPECT_TRUE(CubeCandidates.front()->IsA(
		Durin::AssetForge::Builtins::DTextureCubeFactory::StaticClass()));
	EXPECT_GT(Durin::DFactory::FindFactoriesByExtension("png").size(), 1u);
	EXPECT_EQ(Durin::DFactory::FindFactoryByExtension(".png"), nullptr);
}

namespace
{
	auto RenameAssetForTest(const Durin::FPackagePath& Source, const Durin::FPackagePath& Destination) -> bool
	{ return Durin::Testing::RenamePackageLeafAssetForTesting(Source, Destination); }

	constexpr std::array<std::string_view, Durin::TextureCubeFaceCount> FaceNames = {
		"PositiveX", "NegativeX", "PositiveY", "NegativeY", "PositiveZ", "NegativeZ"};
	constexpr std::array<std::string_view, Durin::TextureCubeFaceCount> FaceRoles = {
		"positive-x", "negative-x", "positive-y", "negative-y", "positive-z", "negative-z"};

	auto GetSourceHint(const Durin::DTextureCube& Texture, std::string_view Role)
		-> std::string_view
	{
		const Durin::DAssetImportData* ImportData =
			Texture.GetAssetImportData();
		const Durin::FSourceFile* Source = ImportData
			? ImportData->GetSourceData().FindByRole(Role) : nullptr;
		return Source ? std::string_view(Source->Hint) : std::string_view{};
	}

	auto GetConventionFaces() -> std::array<std::string, Durin::TextureCubeFaceCount>
	{
		std::array<std::string, Durin::TextureCubeFaceCount> Result;
		for (size_t FaceIndex = 0; FaceIndex < Result.size(); ++FaceIndex)
		{
			Result[FaceIndex] = (std::filesystem::path(DURIN_TEST_DATA_DIR) / "SkyBoxConvention" /
				std::format("{}.png", FaceNames[FaceIndex])).generic_string();
		}
		return Result;
	}

	auto GetPanoramaFixture(std::string_view FileName) -> std::filesystem::path
	{
		return std::filesystem::path(DURIN_TEST_DATA_DIR) /
			"EquirectangularPanorama" / FileName;
	}

	auto ResolveCubeSourceHint(const Durin::DTextureCube& Texture,
		std::string_view Filename, std::filesystem::path& OutPath,
		std::string& OutError) -> bool
	{
		if (!Texture.GetPackage())
		{
			OutError = "TextureCube has no owning package.";
			return false;
		}
		const auto Resolved = Durin::FMountPaths::ResolveAssetPath(
			Texture.GetPackage()->GetPackagePath(),
			Durin::EMountPathExistence::AllowMissing);
		if (!Resolved) { OutError = (Resolved ? std::string{} : Durin::ToString(Resolved.error())); return false; }
		std::filesystem::path PackagePath = Resolved->PhysicalPath;
		PackagePath += ".dasset";
		const Durin::FSourceFile* Source = nullptr;
		if (const auto* ImportData = Texture.GetAssetImportData())
		{
			const auto It = std::ranges::find(
				ImportData->GetSourceData().Sources, Filename,
				&Durin::FSourceFile::Hint);
			if (It != ImportData->GetSourceData().Sources.end()) Source = &*It;
		}
		if (!Source)
		{
			OutError = "TextureCube source hint is not present in import data.";
			return false;
		}
		std::string PhysicalPath;
		if (auto Resolved = Durin::ResolveSourceHint(Source->HintBase, Filename, PackagePath.generic_string()); !Resolved)
		{ OutError = Durin::FormatSourceHintError(Resolved.error()); return false; }
		else { PhysicalPath = Resolved->generic_string(); }
		OutPath = std::filesystem::absolute(PhysicalPath).lexically_normal();
		return true;
	}

	void ExpectCubeSourcePath(const Durin::DTextureCube& Texture,
		std::string_view Filename, const std::filesystem::path& Expected)
	{
		std::filesystem::path Actual;
		std::string Error;
		ASSERT_TRUE(ResolveCubeSourceHint(Texture, Filename, Actual, Error)) << Error;
		EXPECT_EQ(Actual, std::filesystem::absolute(Expected).lexically_normal());
	}

	auto CopyConventionFaces(std::string_view Name)
		-> std::array<std::string, Durin::TextureCubeFaceCount>
	{
		const auto Fixtures = GetConventionFaces();
		std::array<std::string, Durin::TextureCubeFaceCount> Result;
		const std::filesystem::path Directory =
			Durin::Testing::GetTestWorkDirectory() / std::string(Name);
		std::filesystem::create_directories(Directory);
		for (size_t Index = 0; Index < Result.size(); ++Index)
		{
			const std::filesystem::path Destination = Directory /
				std::format("{}.png", FaceNames[Index]);
			std::filesystem::copy_file(Fixtures[Index], Destination,
				std::filesystem::copy_options::overwrite_existing);
			Result[Index] = Destination.generic_string();
		}
		return Result;
	}

	auto CopyPanorama(std::string_view Fixture, std::string_view Name)
		-> std::filesystem::path
	{
		const std::filesystem::path Destination =
			Durin::Testing::GetTestWorkDirectory() / std::string(Name);
		std::filesystem::copy_file(GetPanoramaFixture(Fixture), Destination,
			std::filesystem::copy_options::overwrite_existing);
		return Destination;
	}

	auto WriteSolidTga(const std::filesystem::path& Path, uint16 Width, uint16 Height,
		uint8 Alpha = 255, uint8 Channels = 4) -> void
	{
		std::array<uint8, 18> Header{};
		Header[2] = 2;
		Header[12] = static_cast<uint8>(Width & 0xff);
		Header[13] = static_cast<uint8>(Width >> 8);
		Header[14] = static_cast<uint8>(Height & 0xff);
		Header[15] = static_cast<uint8>(Height >> 8);
		Header[16] = Channels * 8;
		Header[17] = Channels == 4 ? 0x28 : 0x20;
		std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
		Stream.write(reinterpret_cast<const char*>(Header.data()), Header.size());
		const std::array<uint8, 4> Pixel = {32, 64, 128, Alpha};
		for (uint32 PixelIndex = 0; PixelIndex < static_cast<uint32>(Width) * Height; ++PixelIndex)
			Stream.write(reinterpret_cast<const char*>(Pixel.data()), Channels);
	}

	auto InitializeCubeMount() -> std::filesystem::path
	{
		const std::filesystem::path Root =
			Durin::Testing::GetTestWorkDirectory() / "TextureCubeImports";
		static std::unordered_set<std::filesystem::path> InitializedRoots;
		if (InitializedRoots.insert(Root).second)
		{
			Durin::Testing::RemoveTestWorkDirectory(Root);
			Durin::Testing::RegisterMountPointForTests("/TextureCubeTests/", Root.generic_string() + "/");
		}
		return Root;
	}

}

TEST(FTextureCubeTests, ImportsReloadsMovesAndDeletesSixFaceAsset)
{
	const std::filesystem::path Root = InitializeCubeMount();
	const auto Faces = GetConventionFaces();
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Result = Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
		Faces, "/TextureCubeTests/Convention");
	ASSERT_TRUE(Result) << Result.Message;
	ASSERT_NE(Result.Asset, nullptr);
	ASSERT_TRUE(Result.Asset->GetSource().IsValid());
	ASSERT_NE(Result.Asset->GetPlatformData(), nullptr);
	EXPECT_TRUE(Result.Asset->GetPlatformData()->IsValid());
	EXPECT_TRUE(Result.Asset->HasPlatformData());
	EXPECT_EQ(Result.Asset->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC1_UNORM_SRGB);
	EXPECT_TRUE(Result.Asset->HasPlatformData());
	auto* SourceOnly = Durin::NewObject<Durin::DTextureCube>();
	const auto& Source = Result.Asset->GetSource();
	SourceOnly->SetSource(Source);
	ASSERT_TRUE(SourceOnly->GetSource().IsValid());
	EXPECT_EQ(SourceOnly->GetPlatformData(), nullptr);
	EXPECT_EQ(SourceOnly->GetSizeX(), 0u);
	for (size_t FaceIndex = 0; FaceIndex < Durin::TextureCubeFaceCount; ++FaceIndex)
	{
		ExpectCubeSourcePath(*Result.Asset, GetSourceHint(*Result.Asset, FaceRoles[FaceIndex]),
			Faces[FaceIndex]);
	}

	const Durin::FTextureCubePlatformData* PlatformData = Result.Asset->GetPlatformData();
	ASSERT_EQ(PlatformData->Faces[0].Mips.size(), 8u);
	for (const Durin::FTexturePlatformData& Face : PlatformData->Faces)
	{
		ASSERT_EQ(Face.Mips.size(), PlatformData->Faces[0].Mips.size());
		EXPECT_EQ(Face.Mips.front().Width, 128u);
		EXPECT_EQ(Face.Mips.front().Height, 128u);
		EXPECT_EQ(Face.Mips.back().Width, 1u);
		EXPECT_EQ(Face.Mips.back().Height, 1u);
	}

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/Convention", AssetPath));
	const auto StoredId = Result.Asset->GetSource().GetBulkData().GetPayloadId();
	const auto StoredCodec = Result.Asset->GetSource().GetCompression();
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	Durin::DTextureCube* Loaded = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<Durin::DTextureCube>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Loaded, nullptr);
	EXPECT_TRUE(Loaded->GetSource().IsValid());
	EXPECT_EQ(Loaded->GetSource().GetBulkData().GetPayloadId(), StoredId);
	EXPECT_EQ(Loaded->GetSource().GetCompression(), StoredCodec);
	const auto LoadedInstance = Loaded->GetSource().GetBulkData().GetInstanceId();
	Loaded->PostEditChange();
	ASSERT_TRUE(Loaded->FinishCachePlatformData());
	EXPECT_EQ(Loaded->GetSource().GetBulkData().GetInstanceId(), LoadedInstance);
	ASSERT_TRUE(Durin::SavePackage(Loaded->GetPackage()));
	EXPECT_TRUE(Loaded->GetPlatformData()->IsValid());
	ExpectCubeSourcePath(*Loaded,
		GetSourceHint(*Loaded, FaceRoles[0]), Faces[0]);
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));

	Durin::FPackagePath RenamedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/RenamedCube", RenamedPath));
	ASSERT_TRUE(RenameAssetForTest(AssetPath, RenamedPath));
	{
		auto LoadedValue = Durin::LoadObject<Durin::DTextureCube>(Durin::Testing::MakeTopLevelAssetObjectPathForTests(
			RenamedPath, RenamedPath.GetPackageName()), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ExpectCubeSourcePath(*Loaded,
		GetSourceHint(*Loaded, FaceRoles[5]), Faces[5]);
	// Object rename keeps a live redirector; release its destination reference before unloading.
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(AssetPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(RenamedPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{AssetPath, RenamedPath}));
	for (const std::string& Face : Faces)
		EXPECT_TRUE(std::filesystem::is_regular_file(Face));
}

TEST(FTextureCubeTests, RejectsMissingNonsquareAndMismatchedFacesWithoutArtifacts)
{
	const std::filesystem::path Root = InitializeCubeMount();
	auto Faces = GetConventionFaces();
	Faces[static_cast<size_t>(Durin::ETextureCubeFace::PositiveY)].clear();
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Missing = Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
		Faces, "/TextureCubeTests/MissingFace");
	EXPECT_FALSE(Missing);
	EXPECT_NE(Missing.Message.find("PositiveY"), std::string::npos);

	const std::filesystem::path Nonsquare = Durin::Testing::GetTestWorkDirectory() / "CubeNonsquare.tga";
	WriteSolidTga(Nonsquare, 4, 2);
	Faces = GetConventionFaces();
	Faces[0] = Nonsquare.generic_string();
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> InvalidShape = Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
		Faces, "/TextureCubeTests/Nonsquare");
	EXPECT_FALSE(InvalidShape);
	EXPECT_NE(InvalidShape.Message.find("invalid"), std::string::npos)
		<< InvalidShape.Message;

	const std::filesystem::path DifferentSize = Durin::Testing::GetTestWorkDirectory() / "CubeDifferentSize.tga";
	WriteSolidTga(DifferentSize, 4, 4);
	Faces = GetConventionFaces();
	Faces[0] = DifferentSize.generic_string();
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Mismatch = Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
		Faces, "/TextureCubeTests/Mismatch");
	EXPECT_FALSE(Mismatch);
	EXPECT_NE(Mismatch.Message.find("invalid"), std::string::npos)
		<< Mismatch.Message;

	const std::filesystem::path Corrupt = Durin::Testing::GetTestWorkDirectory() / "CubeCorrupt.png";
	{
		std::ofstream Stream(Corrupt, std::ios::binary | std::ios::trunc);
		Stream << "not an image";
	}
	Faces = GetConventionFaces();
	Faces[static_cast<size_t>(Durin::ETextureCubeFace::NegativeZ)] = Corrupt.generic_string();
	const Durin::AssetForge::Builtins::FTextureCubeImportValidation CorruptValidation =
		Durin::AssetForge::Builtins::ValidateTextureCubeFaces(Faces);
	EXPECT_FALSE(CorruptValidation);
	EXPECT_NE(CorruptValidation.Message.find("NegativeZ"), std::string::npos);
	EXPECT_NE(CorruptValidation.Message.find("decode failed"), std::string::npos);

	for (std::string_view AssetName : {"MissingFace", "Nonsquare", "Mismatch"})
	{
		Durin::FPackagePath AssetPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(std::format("/TextureCubeTests/{}", AssetName), AssetPath));
		EXPECT_EQ(Durin::FindPackageExact(AssetPath), nullptr);
		EXPECT_EQ(Durin::FindResidentPackage(AssetPath), nullptr);
	}
	EXPECT_FALSE(std::filesystem::exists(Root / "MissingFace_px.png"));
	EXPECT_FALSE(std::filesystem::exists(Root / "Nonsquare_px.tga"));
	EXPECT_FALSE(std::filesystem::exists(Root / "Mismatch_px.tga"));
}

TEST(FTextureCubeTests, RejectsMismatchedSourceChannelsDuringTranslation)
{
	const std::filesystem::path Root = InitializeCubeMount();
	std::array<std::string, Durin::TextureCubeFaceCount> Faces;
	for (size_t Index = 0; Index < Faces.size(); ++Index)
	{
		const auto Path = Durin::Testing::GetTestWorkDirectory() /
			std::format("CubeChannels_{}.tga", FaceNames[Index]);
		WriteSolidTga(Path, 2, 2);
		Faces[Index] = Path.generic_string();
	}
	ASSERT_TRUE(Durin::AssetForge::Builtins::ValidateTextureCubeFaces(Faces));
	WriteSolidTga(Faces.back(), 2, 2, 255, 3);
	const auto Validation = Durin::AssetForge::Builtins::ValidateTextureCubeFaces(Faces);
	EXPECT_FALSE(Validation);
	EXPECT_NE(Validation.Message.find("NegativeZ face source channel count 3 does not match PositiveX 4"),
		std::string::npos) << Validation.Message;
	const auto Import = Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
		Faces, "/TextureCubeTests/ChannelMismatch");
	EXPECT_FALSE(Import);
	EXPECT_NE(Import.Message.find("NegativeZ face source channel count 3 does not match PositiveX 4"),
		std::string::npos) << Import.Message;
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/ChannelMismatch", AssetPath));
	EXPECT_EQ(Durin::FindPackageExact(AssetPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(AssetPath), nullptr);
	EXPECT_FALSE(std::filesystem::exists(Root / "ChannelMismatch.dasset"));
	for (const auto& Face : Faces)
		WriteSolidTga(Face, 2, 2, 255, 3);
	EXPECT_TRUE(Durin::AssetForge::Builtins::ValidateTextureCubeFaces(Faces));
}

TEST(FTextureCubeTests, UsesOneCompressedFormatWhenOnlyOneFaceHasTransparency)
{
	const std::filesystem::path Root = InitializeCubeMount();
	const std::filesystem::path TransparentFace = Durin::Testing::GetTestWorkDirectory() / "CubeTransparent.tga";
	WriteSolidTga(TransparentFace, 128, 128, 128);
	auto Faces = GetConventionFaces();
	Faces[static_cast<size_t>(Durin::ETextureCubeFace::NegativeZ)] = TransparentFace.generic_string();

	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Result = Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
		Faces, "/TextureCubeTests/Transparent");
	ASSERT_TRUE(Result) << Result.Message;
	ASSERT_NE(Result.Asset->GetPlatformData(), nullptr);
	EXPECT_EQ(Result.Asset->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC3_UNORM_SRGB);
	for (const Durin::FTexturePlatformData& Face : Result.Asset->GetPlatformData()->Faces)
		EXPECT_EQ(Face.PixelFormat, Durin::EPixelFormat::BC3_UNORM_SRGB);

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/Transparent", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
	EXPECT_FALSE(std::filesystem::exists(Root / "Transparent_nz.tga"));
}

TEST(FTextureCubeTests, ReimportsSixFacesTransactionally)
{
	const std::filesystem::path Root = InitializeCubeMount();
	auto Faces = GetConventionFaces();
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Result = Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
		Faces, "/TextureCubeTests/ReimportFaces");
	ASSERT_TRUE(Result) << Result.Message;
	Durin::DTextureCube* Texture = Result.Asset;
	std::string DialogError;
	const auto Dialogs = Durin::FReimportManager::GetSourceFileDialogs(*Texture, DialogError);
	ASSERT_EQ(Dialogs.size(), 6u) << DialogError;
	EXPECT_EQ(Dialogs.front().Title, "Reimport TextureCube PositiveX Face From File");
	const Durin::FXxHash128 InitialSourceId =
		Texture->GetSource().GetBulkData().GetPayloadId();
	const auto InitialPlatformDataIdentity = Texture->GetPlatformDataShared();
	const std::filesystem::path Transparent =
		Durin::Testing::GetTestWorkDirectory() / "ReimportFaceTransparent.tga";
	WriteSolidTga(Transparent, 128, 128, 128);
	Faces[static_cast<size_t>(Durin::ETextureCubeFace::NegativeZ)] =
		Transparent.generic_string();
	// Legacy six-face assets can recover missing source roles via explicit files.
	Texture->GetAssetImportData()->SetState({});
	auto* Factory = Durin::NewObject<Durin::AssetForge::Builtins::DTextureCubeFactory>(
		Durin::GetTransientPackage(), Durin::NAME_None, Durin::EObjectFlags::Transient);
	const auto Caps = Factory->GetReimportCapabilities(*Texture);
	EXPECT_FALSE(Caps.bCanReimport);
	EXPECT_TRUE(Caps.bCanReimportFromFile);
	Durin::FReimportResult Reimported;
	const auto Handle = Durin::OnAssetPackagesChanged().AddLambda([&](const Durin::FPackagePath* Changed) {
		if (Changed && *Changed == Texture->GetPackage()->GetPackagePathIdentity() && Texture->GetPackage()->IsDirty())
			EXPECT_FALSE(GetSourceHint(*Texture, FaceRoles[5]).empty());
	});
	Durin::FReimportManager::ReimportFromFiles(*Texture, Faces, {},
		[&](Durin::FReimportResult ResultValue) {
			Reimported = std::move(ResultValue);
		});
	Durin::OnAssetPackagesChanged().Remove(Handle);
	ASSERT_TRUE(Reimported) << Reimported.Message;
	ASSERT_TRUE(Reimported.SaveResult);
	EXPECT_TRUE(*Reimported.SaveResult);
	EXPECT_NE(Texture->GetSource().GetBulkData().GetPayloadId(), InitialSourceId);
	EXPECT_NE(Texture->GetPlatformDataShared(), InitialPlatformDataIdentity);
	EXPECT_EQ(Texture->GetPixelFormat(), Durin::EPixelFormat::BC3_UNORM_SRGB);
	ExpectCubeSourcePath(*Texture,
		GetSourceHint(*Texture, FaceRoles[5]), Transparent);
	EXPECT_TRUE(std::filesystem::is_regular_file(
		Transparent));

	Durin::FReimportResult ReimportedFromRetainedSources;
	Durin::FReimportManager::Reimport(*Texture, {},
		[&](Durin::FReimportResult ResultValue) {
			ReimportedFromRetainedSources = std::move(ResultValue);
		});
	ASSERT_TRUE(ReimportedFromRetainedSources) << ReimportedFromRetainedSources.Message;
	ASSERT_TRUE(ReimportedFromRetainedSources.SaveResult);
	EXPECT_TRUE(*ReimportedFromRetainedSources.SaveResult);
	ExpectCubeSourcePath(*Texture,
		GetSourceHint(*Texture, FaceRoles[5]), Transparent);

	const Durin::FXxHash128 ValidSourceId =
		Texture->GetSource().GetBulkData().GetPayloadId();
	const auto ValidPlatformDataIdentity = Texture->GetPlatformDataShared();
	const auto ValidMetadata = Texture->GetAssetImportData()->GetState();
	ASSERT_FALSE(Texture->GetPackage()->IsDirty());
	const auto Corrupt = Durin::Testing::GetTestWorkDirectory() / "ReimportFaceCorrupt.png";
	{
		std::ofstream Stream(Corrupt, std::ios::binary | std::ios::trunc);
		Stream << "not an image";
	}
	const auto Mismatched = Durin::Testing::GetTestWorkDirectory() / "ReimportFaceMismatch.tga";
	WriteSolidTga(Mismatched, 4, 4);
	for (const auto& Replacement : {Corrupt, Mismatched})
	{
		Faces[static_cast<size_t>(Durin::ETextureCubeFace::PositiveY)] = Replacement.generic_string();
		Durin::FReimportManager::ReimportFromFiles(*Texture, Faces, {},
			[&](Durin::FReimportResult Completed) { Reimported = std::move(Completed); });
		EXPECT_EQ(Reimported.Status, Durin::EReimportResult::Failed);
		EXPECT_EQ(Texture->GetAssetImportData()->GetState(), ValidMetadata);
		EXPECT_FALSE(Texture->GetPackage()->IsDirty());
		EXPECT_EQ(Texture->GetSource().GetBulkData().GetPayloadId(), ValidSourceId);
		EXPECT_EQ(Texture->GetPlatformDataShared(), ValidPlatformDataIdentity);
	}
	EXPECT_TRUE(Texture->IsSRGB());
	EXPECT_EQ(Texture->GetPixelFormat(), Durin::EPixelFormat::BC3_UNORM_SRGB);
}

TEST(FTextureCubeTests, PostLoadIdentifiesTheMissingFaceAndInvalidatesDerivedData)
{
	const std::filesystem::path Root = InitializeCubeMount();
	const auto Faces = CopyConventionFaces("MissingAfterImportSources");
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Result = Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
		Faces, "/TextureCubeTests/MissingAfterImport");
	ASSERT_TRUE(Result) << Result.Message;
	Durin::DTextureCube* Texture = Result.Asset;
	ASSERT_TRUE(std::filesystem::remove(
		Faces[static_cast<size_t>(Durin::ETextureCubeFace::NegativeY)]));

	Texture->PostLoad();
	EXPECT_TRUE(Texture->HasPlatformData());
	EXPECT_TRUE(Texture->GetSource().IsValid());
	EXPECT_NE(Texture->GetPlatformData(), nullptr);

	std::filesystem::copy_file(GetConventionFaces()[static_cast<size_t>(
		Durin::ETextureCubeFace::NegativeY)],
		Faces[static_cast<size_t>(Durin::ETextureCubeFace::NegativeY)]);
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/MissingAfterImport", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTextureCubeTests, ImportsReloadsMovesAndDeletesPanoramaAsset)
{
	const std::filesystem::path Root = InitializeCubeMount();
	const std::filesystem::path Panorama = GetPanoramaFixture("AnalyticalLDR.tga");
	const Durin::AssetForge::Builtins::FTextureCubeImportValidation Validation =
		Durin::AssetForge::Builtins::ValidateTextureCubePanorama(Panorama.generic_string());
	ASSERT_TRUE(Validation) << Validation.Message;
	EXPECT_EQ(Validation.SourceLayout, Durin::ETextureCubeSourceLayout::EquirectangularPanorama);
	EXPECT_EQ(Validation.SourceWidth, 8u);
	EXPECT_EQ(Validation.SourceHeight, 4u);
	EXPECT_EQ(Validation.Dimension, 2u);
	EXPECT_EQ(Validation.MipCount, 2u);
	EXPECT_FALSE(Validation.bHDR);

	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Result = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		Panorama.generic_string(), "/TextureCubeTests/Panorama");
	ASSERT_TRUE(Result) << Result.Message;
	ASSERT_NE(Result.Asset, nullptr);
	EXPECT_EQ(Result.Asset->GetSourceLayout(), Durin::ETextureCubeSourceLayout::EquirectangularPanorama);
	ExpectCubeSourcePath(*Result.Asset, GetSourceHint(*Result.Asset, "panorama"), Panorama);
	EXPECT_TRUE(GetSourceHint(*Result.Asset, FaceRoles[0]).empty());
	EXPECT_EQ(Result.Asset->GetOriginalSourceWidth(), 8u);
	EXPECT_EQ(Result.Asset->GetOriginalSourceHeight(), 4u);
	EXPECT_EQ(Result.Asset->GetSizeX(), 2u);
	EXPECT_EQ(Result.Asset->GetNumMips(), 2u);
	EXPECT_EQ(Result.Asset->GetPixelFormat(), Durin::EPixelFormat::BC1_UNORM_SRGB);
	ASSERT_TRUE(std::filesystem::is_regular_file(Panorama));
	const Durin::FTextureCubePlatformData ExpectedPlatform = *Result.Asset->GetPlatformData();

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/Panorama", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	Durin::DTextureCube* Loaded = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<Durin::DTextureCube>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->GetSourceLayout(), Durin::ETextureCubeSourceLayout::EquirectangularPanorama);
	EXPECT_EQ(Loaded->GetSource().GetKind(), Durin::ETextureSourceKind::LongLatCube);
	EXPECT_EQ(Loaded->GetSource().GetFormat(), Durin::ETextureSourceFormat::RGBA8);
	EXPECT_EQ(Loaded->GetSource().GetWidth(), 8u);
	ASSERT_TRUE(Loaded->FinishCachePlatformData());
	ExpectCubeSourcePath(*Loaded, GetSourceHint(*Loaded, "panorama"), Panorama);
	EXPECT_TRUE(Loaded->GetSource().IsValid());
	for (size_t FaceIndex = 0; FaceIndex < Durin::TextureCubeFaceCount; ++FaceIndex)
		EXPECT_TRUE(std::ranges::equal(Loaded->GetPlatformData()->Faces[FaceIndex].Mips[0].Pixels, ExpectedPlatform.Faces[FaceIndex].Mips[0].Pixels));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));

	Durin::FPackagePath RenamedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/RenamedPanorama", RenamedPath));
	ASSERT_TRUE(RenameAssetForTest(AssetPath, RenamedPath));
	{
		auto LoadedValue = Durin::LoadObject<Durin::DTextureCube>(Durin::Testing::MakeTopLevelAssetObjectPathForTests(
			RenamedPath, RenamedPath.GetPackageName()), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ExpectCubeSourcePath(*Loaded, GetSourceHint(*Loaded, "panorama"), Panorama);
	// Object rename keeps a live redirector; release its destination reference before unloading.
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(AssetPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(RenamedPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{AssetPath, RenamedPath}));
	EXPECT_TRUE(std::filesystem::is_regular_file(Panorama));
}

TEST(FTextureCubeTests, HDRPanoramaPreservesRadianceAcrossRebuildAndReload)
{
	InitializeCubeMount();
	const auto Source = CopyPanorama("AnalyticalHDR.hdr", "PreservedHDR.hdr");
	auto Result = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		Source.generic_string(), "/TextureCubeTests/PreservedHDR",
		{.FaceDimension = 4, .Output = Durin::ETextureCubeOutput::HDR});
	ASSERT_TRUE(Result) << Result.Message;
	auto* Texture = Result.Asset;
	ASSERT_EQ(Texture->GetPixelFormat(), Durin::EPixelFormat::RGBA32_FLOAT);
	EXPECT_FALSE(Texture->IsSRGB());
	const auto Expected = *Texture->GetPlatformData();
	float Peak = 0.0f;
	for (const auto& Face : Expected.Faces)
		for (const auto& Mip : Face.Mips)
			for (size_t Offset = 0; Offset < Mip.Pixels.size(); Offset += sizeof(float))
			{
				float Value;
				std::memcpy(&Value, Mip.Pixels.data() + Offset, sizeof(Value));
				EXPECT_TRUE(std::isfinite(Value));
				Peak = std::max(Peak, Value);
			}
	EXPECT_GT(Peak, 1.0f);
	ASSERT_TRUE(std::filesystem::remove(Source));
	Texture->PostEditChange();
	ASSERT_TRUE(Texture->FinishCachePlatformData());
	ASSERT_TRUE(Durin::SavePackage(Texture->GetPackage()));
	EXPECT_EQ(Texture->GetOutput(), Durin::ETextureCubeOutput::HDR);
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/PreservedHDR", Path));
	ASSERT_TRUE(Durin::UnloadPackage(Path));
	Durin::DTextureCube* Loaded = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<Durin::DTextureCube>(Durin::Testing::MakeTopLevelAssetObjectPathForTests(
		Path, Path.GetPackageName()), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->GetOutput(), Durin::ETextureCubeOutput::HDR);
	ASSERT_TRUE(Loaded->FinishCachePlatformData());
	ASSERT_TRUE(Loaded->HasPlatformData());
	for (size_t Face = 0; Face < Durin::TextureCubeFaceCount; ++Face)
	{
		ASSERT_EQ(Loaded->GetPlatformData()->Faces[Face].Mips.size(), Expected.Faces[Face].Mips.size());
		for (size_t Mip = 0; Mip < Expected.Faces[Face].Mips.size(); ++Mip)
			EXPECT_TRUE(std::ranges::equal(Loaded->GetPlatformData()->Faces[Face].Mips[Mip].Pixels, Expected.Faces[Face].Mips[Mip].Pixels));
	}
	ASSERT_TRUE(Durin::UnloadPackage(Path));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
}

TEST(FTextureCubeTests, DetachedPanoramaBuildRetainsSharedViewAndRejectsInvalidInput)
{
	InitializeCubeMount();
	Durin::FTextureCubeBuildRequest Request;
	{
		auto Image = Durin::Image::FImage::TryCreate({.Width = 4, .Height = 2,
			.Format = Durin::Image::ERawImageFormat::RGBA8, .GammaSpace = Durin::Image::EImageGammaSpace::SRGB},
			Durin::FByteBuffer(32, std::byte{127}));
		ASSERT_TRUE(Image);
		Request.Input = Durin::FTextureCubePanoramaBuildInput{Image->GetView(), {.FaceDimension = 2}};
		EXPECT_EQ(std::get<Durin::FTextureCubePanoramaBuildInput>(Request.Input).Image.GetPixels().data(),
			Image->GetPixels().data());
	}
	auto Built = Durin::BuildTextureCubeDetached(Request);
	ASSERT_TRUE(Built) << FormatTextureBuildOperationError(Built.error());
	EXPECT_EQ(Built->Faces[0].Mips[0].Width, 2u);
	Request.Input = Durin::FTextureCubePanoramaBuildInput{};
	auto Invalid = Durin::BuildTextureCubeDetached(Request);
	ASSERT_FALSE(Invalid);
	EXPECT_EQ(Invalid.error().Code, Durin::ETextureBuildOperationFailure::InvalidInput);
}

TEST(FTextureCubeTests, RejectsInvalidFacesBeforeSourceReplacement)
{
	InitializeCubeMount();
	Durin::FTextureCubeFaceImages Faces;
	Faces.SourceChannelCount = 4;
	for (auto& Face : Faces.Faces)
	{
		auto ImageResult1 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
			.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4, std::byte{127}));
		ASSERT_TRUE(ImageResult1);
		Face = std::move(*ImageResult1);
	}
	ASSERT_TRUE(Faces.IsValid());
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.InitCube(Faces));
	auto* Texture = Durin::NewObject<Durin::DTextureCube>();
	ASSERT_NE(Texture, nullptr);
	Texture->SetSource(std::move(Source));
	Texture->SetBuildSettings(Durin::ETextureCubeSourceLayout::SixFaces, 1, 0, 1, 1, true);
	const auto Identity = Texture->GetSource().GetIdentity();

	Faces.SourceChannelCount = 0;
	auto Result = Texture->CachePlatformData({.Input = Durin::FTextureCubeFacesBuildInput{.FaceImages = std::cref(Faces)}});
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, Durin::ETextureBuildOperationFailure::InvalidInput);
	EXPECT_FALSE(Result.error().Diagnostic.empty());
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
	EXPECT_EQ(Texture->GetSourceLayout(), Durin::ETextureCubeSourceLayout::SixFaces);
	EXPECT_EQ(Texture->GetPlatformData(), nullptr);
}

TEST(FTextureCubeTests, SourceLayoutReflectionRetainsSixFaceCompatibilityValue)
{
	EXPECT_EQ(static_cast<uint8>(Durin::ETextureCubeSourceLayout::SixFaces), 0u);
	EXPECT_EQ(static_cast<uint8>(
		Durin::ETextureCubeSourceLayout::EquirectangularPanorama), 1u);
	Durin::DEnum* SourceLayoutEnum =
		Durin::FindEnumByQualifiedName("Durin::ETextureCubeSourceLayout");
	ASSERT_NE(SourceLayoutEnum, nullptr);
	EXPECT_NE(SourceLayoutEnum->FindValueRecordByValue(0), nullptr);
	EXPECT_NE(SourceLayoutEnum->FindValueRecordByValue(1), nullptr);
	EXPECT_EQ(SourceLayoutEnum->FindValueRecordByValue(2), nullptr);
	auto* CompatibilityAsset = Durin::NewObject<Durin::DTextureCube>();
	EXPECT_EQ(CompatibilityAsset->GetSourceLayout(), Durin::ETextureCubeSourceLayout::SixFaces);
}

TEST(FTextureCubeTests, RejectsInvalidPanoramaImportsWithoutArtifacts)
{
	const std::filesystem::path Root = InitializeCubeMount();
	const std::filesystem::path WrongAspect = Root / "WrongAspect.tga";
	WriteSolidTga(WrongAspect, 4, 4);
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Result = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		WrongAspect.generic_string(), "/TextureCubeTests/InvalidPanorama");
	EXPECT_FALSE(Result);
	EXPECT_NE(Result.Message.find("2:1"), std::string::npos);

	const std::filesystem::path Corrupt = Root / "CorruptPanorama.hdr";
	{
		std::ofstream Stream(Corrupt, std::ios::binary | std::ios::trunc);
		Stream << "not radiance";
	}
	Result = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		Corrupt.generic_string(), "/TextureCubeTests/InvalidPanorama");
	EXPECT_FALSE(Result);
	EXPECT_NE(Result.Message.find("decode failed"), std::string::npos);
	Result = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		GetPanoramaFixture("AnalyticalLDR.tga").generic_string(),
		"/TextureCubeTests/InvalidPanorama", {.FaceDimension = 4097});
	EXPECT_FALSE(Result);
	EXPECT_NE(Result.Message.find("4096"), std::string::npos);

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/InvalidPanorama", AssetPath));
	EXPECT_EQ(Durin::FindPackageExact(AssetPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(AssetPath), nullptr);
	EXPECT_FALSE(std::filesystem::exists(Root / "InvalidPanorama_panorama.tga"));
	EXPECT_FALSE(std::filesystem::exists(Root / "InvalidPanorama_panorama.hdr"));
}

TEST(FTextureCubeTests, ReimportsPanoramaAtomicallyAndPreservesValidDataOnFailure)
{
	const std::filesystem::path Root = InitializeCubeMount();
	const std::filesystem::path InitialSource = CopyPanorama("AnalyticalHDR.hdr", "OriginalPanorama.hdr");
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Result = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		InitialSource.generic_string(), "/TextureCubeTests/ReimportPanorama",
		{.FaceDimension = 4, .ExposureEV = 2.0f});
	ASSERT_TRUE(Result) << Result.Message;
	Durin::DTextureCube* Texture = Result.Asset;
	std::string DialogError;
	const auto Dialogs = Durin::FReimportManager::GetSourceFileDialogs(*Texture, DialogError);
	ASSERT_EQ(Dialogs.size(), 1u) << DialogError;
	EXPECT_EQ(Dialogs.front().Title, "Reimport TextureCube Panorama From File");
	EXPECT_EQ(Texture->GetSource().GetKind(), Durin::ETextureSourceKind::LongLatCube);
	EXPECT_EQ(Texture->GetSource().GetFormat(), Durin::ETextureSourceFormat::RGBA32_FLOAT);
	EXPECT_EQ(Texture->GetOutput(), Durin::ETextureCubeOutput::LDR);
	const auto InitialPlatformDataIdentity = Texture->GetPlatformDataShared();

	Durin::FReimportResult Reimported;
	const auto OnReimported = [&](Durin::FReimportResult Completed) {
		Reimported = std::move(Completed);
	};
	const std::array ReplacementFiles{GetPanoramaFixture("AnalyticalHDR.hdr").generic_string()};
	Durin::FReimportManager::ReimportFromFiles(*Texture, ReplacementFiles, {}, OnReimported);
	ASSERT_TRUE(Reimported) << Reimported.Message;
	ASSERT_TRUE(Reimported.SaveResult);
	EXPECT_TRUE(*Reimported.SaveResult);
	EXPECT_NE(Texture->GetPlatformDataShared(), InitialPlatformDataIdentity);
	ExpectCubeSourcePath(*Texture, GetSourceHint(*Texture, "panorama"),
		GetPanoramaFixture("AnalyticalHDR.hdr"));
	EXPECT_EQ(Texture->GetPanoramaFaceDimension(), 4u);
	EXPECT_FLOAT_EQ(Texture->GetPanoramaExposureEV(), 2.0f);
	EXPECT_EQ(Texture->GetSizeX(), 4u);
	EXPECT_TRUE(std::filesystem::is_regular_file(
		GetPanoramaFixture("AnalyticalHDR.hdr")));

	const auto FirstReimportPlatformDataIdentity = Texture->GetPlatformDataShared();
	Durin::FReimportManager::Reimport(*Texture, {}, OnReimported);
	ASSERT_TRUE(Reimported) << Reimported.Message;
	ASSERT_TRUE(Reimported.SaveResult);
	EXPECT_TRUE(*Reimported.SaveResult);
	EXPECT_NE(Texture->GetPlatformDataShared(), FirstReimportPlatformDataIdentity);
	EXPECT_FLOAT_EQ(Texture->GetPanoramaExposureEV(), 2.0f);

	const auto ValidPlatformDataIdentity = Texture->GetPlatformDataShared();
	const Durin::FSharedByteBuffer ValidPixels =
		Texture->GetPlatformData()->Faces[0].Mips[0].Pixels;
	const std::filesystem::path Corrupt = Root / "CorruptReplacement.hdr";
	{
		std::ofstream Stream(Corrupt, std::ios::binary | std::ios::trunc);
		Stream << "not radiance";
	}
	const std::array CorruptFiles{Corrupt.generic_string()};
	Durin::FReimportManager::ReimportFromFiles(*Texture, CorruptFiles, {}, OnReimported);
	EXPECT_EQ(Reimported.Status, Durin::EReimportResult::Failed);
	EXPECT_NE(Reimported.Message.find("decode"), std::string::npos);
	EXPECT_FALSE(Reimported.SaveResult);
	EXPECT_EQ(Texture->GetPlatformDataShared(), ValidPlatformDataIdentity);
	ExpectCubeSourcePath(*Texture, GetSourceHint(*Texture, "panorama"),
		GetPanoramaFixture("AnalyticalHDR.hdr"));
	EXPECT_EQ(Texture->GetPanoramaFaceDimension(), 4u);
	EXPECT_FLOAT_EQ(Texture->GetPanoramaExposureEV(), 2.0f);
	EXPECT_TRUE(std::ranges::equal(Texture->GetPlatformData()->Faces[0].Mips[0].Pixels, ValidPixels));
	EXPECT_TRUE(Texture->HasPlatformData());

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/ReimportPanorama", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	Durin::DTextureCube* Loaded = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<Durin::DTextureCube>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ExpectCubeSourcePath(*Loaded, GetSourceHint(*Loaded, "panorama"),
		GetPanoramaFixture("AnalyticalHDR.hdr"));
	ASSERT_TRUE(Loaded->FinishCachePlatformData());
	EXPECT_EQ(Loaded->GetSizeX(), 4u);
	EXPECT_FLOAT_EQ(Loaded->GetPanoramaExposureEV(), 2.0f);
	EXPECT_TRUE(Loaded->GetSource().IsValid());
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTextureCubeTests, PanoramaPostLoadReportsMissingAndCorruptAuthoritativeSource)
{
	const std::filesystem::path Root = InitializeCubeMount();
	const std::filesystem::path CopiedSource =
		CopyPanorama("AnalyticalHDR.hdr", "MissingPanorama.hdr");
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Result = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		CopiedSource.generic_string(), "/TextureCubeTests/MissingPanorama");
	ASSERT_TRUE(Result) << Result.Message;
	Durin::DTextureCube* Texture = Result.Asset;
	ASSERT_TRUE(std::filesystem::remove(CopiedSource));

	Texture->PostLoad();
	EXPECT_TRUE(Texture->HasPlatformData());
	EXPECT_TRUE(Texture->GetSource().IsValid());
	EXPECT_NE(Texture->GetPlatformData(), nullptr);

	std::filesystem::copy_file(GetPanoramaFixture("AnalyticalHDR.hdr"), CopiedSource);
	Texture->PostLoad();
	EXPECT_TRUE(Texture->HasPlatformData());
	{
		std::ofstream Stream(CopiedSource, std::ios::binary | std::ios::trunc);
		Stream << "corrupt";
	}
	Texture->PostLoad();
	EXPECT_TRUE(Texture->HasPlatformData());

	std::filesystem::copy_file(GetPanoramaFixture("AnalyticalHDR.hdr"), CopiedSource,
		std::filesystem::copy_options::overwrite_existing);
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/MissingPanorama", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTextureCubeTests, CookIsDeterministicAndRuntimeLoadsWithoutSources)
{
	for (const bool bHDR : {false, true})
	{
	std::optional<Durin::UnifiedError::FError> LoadError;
	const std::filesystem::path Root = InitializeCubeMount();
	const auto Faces = CopyConventionFaces("CookedCubeSources");
	const auto Panorama = CopyPanorama("AnalyticalHDR.hdr", "CookHDR.hdr");
	const Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Import = bHDR
		? Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(Panorama.generic_string(),
			"/TextureCubeTests/CookedCube", {.FaceDimension = 4, .Output = Durin::ETextureCubeOutput::HDR})
		: Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
		Faces, "/TextureCubeTests/CookedCube");
	ASSERT_TRUE(Import) << Import.Message;
	ASSERT_TRUE(std::filesystem::remove(Panorama));
	ASSERT_NE(Import.Asset, nullptr);
	const Durin::FTextureCubePlatformData Expected = *Import.Asset->GetPlatformData();
	const std::filesystem::path FirstRoot = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / (bHDR ? "HDRTextureCubeCookFirst" : "TextureCubeCookFirst"));
	const std::filesystem::path SecondRoot = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / (bHDR ? "HDRTextureCubeCookSecond" : "TextureCubeCookSecond"));
	Durin::Testing::RemoveTestWorkDirectory(FirstRoot);
	Durin::Testing::RemoveTestWorkDirectory(SecondRoot);
	std::string Error;
	Durin::FCookContext First(Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(First.AddPackage(Import.Asset->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(First, FirstRoot)) << Error;
	Durin::FCookContext Second(Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(Second.AddPackage(Import.Asset->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(Second, SecondRoot)) << Error;

	Durin::FByteBuffer FirstPackage;
	Durin::FByteBuffer SecondPackage;
	auto FirstPackageRead = Durin::FFileHelper::LoadFileToArray((FirstRoot / "Content/TextureCubeTests/CookedCube.dasset"));
	ASSERT_TRUE(FirstPackageRead) << FirstPackageRead.error().GetMessage();
	FirstPackage = std::move(*FirstPackageRead);
	auto SecondPackageRead = Durin::FFileHelper::LoadFileToArray((SecondRoot / "Content/TextureCubeTests/CookedCube.dasset"));
	ASSERT_TRUE(SecondPackageRead) << SecondPackageRead.error().GetMessage();
	SecondPackage = std::move(*SecondPackageRead);
	EXPECT_EQ(FirstPackage, SecondPackage);
	EXPECT_FALSE(std::filesystem::exists(FirstRoot / "Content/TextureCubeTests/CookedCube.dbulk"));
	EXPECT_FALSE(std::filesystem::exists(SecondRoot / "Content/TextureCubeTests/CookedCube.dbulk"));
	Durin::ObjectPackage::FLinkerTables CookedInspection;
	Durin::FPackagePath CookedInspectionPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TextureCubeTests/CookedCube", CookedInspectionPath));
	ASSERT_TRUE(Durin::Testing::ReadTestLinker((FirstRoot / "Content/TextureCubeTests/CookedCube.dasset"), CookedInspectionPath, CookedInspection));
	EXPECT_NE(Durin::Testing::FindTestTag(CookedInspection, "PlatformData"), nullptr);

	for (size_t FaceIndex = 0; FaceIndex < Durin::TextureCubeFaceCount; ++FaceIndex)
	{
		if (bHDR) { ASSERT_TRUE(std::filesystem::remove(Faces[FaceIndex])); continue; }
		std::filesystem::path PhysicalPath;
		ASSERT_TRUE(ResolveCubeSourceHint(*Import.Asset,
			GetSourceHint(*Import.Asset, FaceRoles[FaceIndex]),
			PhysicalPath, Error)) << Error;
		ASSERT_TRUE(std::filesystem::remove(PhysicalPath));
	}
	Durin::FPackagePath AuthoredPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/CookedCube", AuthoredPath));
	ASSERT_TRUE(Durin::UnloadPackage(AuthoredPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AuthoredPath));
	Durin::Testing::RemoveTestWorkDirectory(SecondRoot);
	Durin::Testing::FScopedAssetRuntimeForTests AssetRuntime;
	ASSERT_TRUE(AssetRuntime.RestartCooked(FirstRoot, "TextureCubeTests"));
	ASSERT_TRUE(Durin::IsGameThreadAcceptingTasks());
	const Durin::FAssetCatalogRefreshResult Refresh =
		Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(Refresh) << (Refresh.Errors.empty()
		? "asset catalog refresh failed without a diagnostic"
		: Durin::FormatAssetRegistryError(Refresh.Errors.front()));
	Durin::FPackagePath CookedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCubeTests/CookedCube", CookedPath));
	Durin::DTextureCube* Cooked = nullptr;
	const auto Load = Durin::LoadObject<Durin::DTextureCube>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(CookedPath), nullptr, &LoadError);
	Cooked = Load;
	ASSERT_TRUE(Load) << (LoadError ? LoadError->ToString() : "");
	ASSERT_NE(Cooked, nullptr);
	const auto BulkStateBeforeGet = Cooked->GetCookedPlatformData().GetState();
	const auto PlatformBeforeGetIdentity = Cooked->GetPlatformDataShared();
	const Durin::DTextureCube& ConstTexture = *Cooked;
	EXPECT_EQ(ConstTexture.GetPlatformData(), nullptr);
	EXPECT_EQ(ConstTexture.GetPlatformData(), nullptr);
	EXPECT_FALSE(Cooked->HasPlatformData());
	EXPECT_EQ(Cooked->GetCookedPlatformData().GetState(), BulkStateBeforeGet);
	EXPECT_EQ(Cooked->GetPlatformDataShared(), PlatformBeforeGetIdentity);
	ASSERT_TRUE(static_cast<Durin::DTexture&>(*Cooked).FinishCachePlatformData());
	ASSERT_NE(Cooked->GetPlatformData(), nullptr);
	const auto* InstalledPlatform = Cooked->GetPlatformData();
	const auto InstalledPlatformDataIdentity = Cooked->GetPlatformDataShared();
	ASSERT_TRUE(static_cast<Durin::DTexture&>(*Cooked).FinishCachePlatformData());
	EXPECT_EQ(Cooked->GetPlatformData(), InstalledPlatform);
	EXPECT_EQ(Cooked->GetPlatformDataShared(), InstalledPlatformDataIdentity);
	auto* MissingPlatform = Durin::NewObject<Durin::DTextureCube>();
	EXPECT_FALSE(MissingPlatform->FinishCachePlatformData());
	EXPECT_EQ(MissingPlatform->GetPlatformData(), nullptr);
	EXPECT_EQ(Cooked->GetAssetImportData(), nullptr);
	EXPECT_NE(Cooked->GetCookedPlatformData().GetMetadata().LogicalSize, 0u);
	for (size_t FaceIndex = 0; FaceIndex < Durin::TextureCubeFaceCount; ++FaceIndex)
		EXPECT_TRUE(std::ranges::equal(Cooked->GetPlatformData()->Faces[FaceIndex].Mips[0].Pixels, Expected.Faces[FaceIndex].Mips[0].Pixels));
	ASSERT_TRUE(Durin::UnloadPackage(CookedPath));
	ASSERT_TRUE(AssetRuntime.Restore());
	ASSERT_TRUE(Durin::RefreshAssetRegistry(Durin::EAssetRegistryScanMode::FullValidation));
	}
}
