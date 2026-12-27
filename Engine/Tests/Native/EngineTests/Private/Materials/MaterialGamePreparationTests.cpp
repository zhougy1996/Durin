#include "NativeCookFixture.h"
#include "Asset/BulkData.h"
#include "DObject/Archive.h"
#include "Hash/XxHash.h"
#include "Misc/TargetIdentity.h"
#include "Serialization/Archive.h"
#include "Shader/ShaderData.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

TEST(FMaterialGamePreparationTests, CookedOnlyPreparationReportsFailureOnTheRequestedResource)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	Testing::FScopedAssetRuntimeForTests Runtime;
	const auto Root = std::filesystem::absolute(Testing::CreateTestFixtureDirectory("MaterialGamePreparation")).lexically_normal();
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(Root));
	ASSERT_TRUE(Runtime.RestartCooked(Root));
	const auto Shaders = InitializeShaderData(FShaderDataConfiguration::Cooked(Root));
	ASSERT_TRUE(Shaders) << Shaders.error();
	struct FShaderScope { ~FShaderScope() { ShutdownShaderData(); } } ShaderScope;

	auto* Material = NewObject<DMaterial>();
	ASSERT_FALSE(Material->GetMaterialResource());
	EXPECT_FALSE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::NeverRequested);
	EXPECT_TRUE(Material->GetMaterialCompileDiagnostics().empty());
	EXPECT_FALSE(Material->GetMaterialResource());

	const auto Level = ERHIFeatureLevel::ES3_1;
	Material->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->GetMaterialResource(Level));
	EXPECT_EQ(Material->GetMaterialCompileStatus(Level).State, EMaterialCompileState::Failed);
	EXPECT_FALSE(Material->GetGameThreadShaderMap(Level));
	const auto Errors = Material->GetMaterialCompileDiagnostics(Level);
	ASSERT_EQ(Errors.size(), 1u);
	EXPECT_EQ(Errors.front().Message, "Cooked material programs are unavailable.");

	auto* Instance = DMaterialInstanceDynamic::Create(Material);
	ASSERT_TRUE(Instance);
	const FMaterialParameterInfo Info{.Name = "Roughness"};
	EXPECT_FALSE(Instance->SetParameterValueByInfo(Info, FMaterialParameterValue::MakeScalar(0.5f)));
	EXPECT_FALSE(Instance->HasLocalParameterValueByInfo(Info));
	const std::array Clear{FMaterialDynamicParameterUpdate::ClearByInfo(Info)};
	EXPECT_TRUE(Instance->ApplyDynamicParameterUpdates(Clear));

	// Give the obsolete header a valid checksum so rejection reaches the schema gate.
	FByteBuffer Payload;
	FCanonicalMemoryWriter Header(Payload, EArchivePurpose::CookedPayload);
	uint32 Magic = 0x4d534d44, OldSchema = 13;
	auto Platform = GetHostCookPlatform();
	Header << Magic << OldSchema << Platform;
	auto Digest = FXxHash128::HashBuffer(Payload);
	Header << Digest.HashLow << Digest.HashHigh;
	ASSERT_FALSE(Header.IsError());
	auto Bulk = FBulkData::TryCreateDetached(Payload);
	ASSERT_TRUE(Bulk);
	FByteBuffer Bytes;
	auto* Stale = NewObject<DMaterial>();
	FObjectMemoryWriter Writer(Bytes, EArchivePurpose::CookedPayload);
	Stale->Serialize(Writer);
	Bulk->Serialize(Writer);
	ASSERT_FALSE(Writer.IsError()) << Writer.GetFailure()->Message;

	struct FCookedReader final : FObjectArchive
	{
		explicit FCookedReader(FByteView Data)
			: FObjectArchive({.Direction = EArchiveDirection::Load, .Purpose = EArchivePurpose::CookedPayload,
				.Capabilities = EArchiveCapability::StructuredFields | EArchiveCapability::RawBytes
					| EArchiveCapability::Position | EArchiveCapability::RemainingPayload | EArchiveCapability::SoftObjectReferences,
				.Target = {std::string(GetTargetPlatformName(GetHostCookPlatform())), "Game"}}), Input(Data) {}
		auto Tell() const -> uint64 override { return Input.Tell(); }
		auto GetRemainingPayloadBytes() const -> uint64 override { return Input.GetRemainingPayloadBytes(); }
		void SerializeRawBytes(FMutableByteView Data) override
		{
			Input.SerializeRawBytes(Data);
			if (Input.IsError()) Fail(EArchiveFailureCode::InvalidData, Input.GetFailure()->Message);
		}
		FCanonicalMemoryReader Input;
	} Reader(Bytes);
	Stale->DMaterialInterface::SerializeCooked(Reader);
	ASSERT_FALSE(Reader.IsError()) << Reader.GetFailure()->Message;
	Stale->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_FALSE(Stale->GetGameThreadShaderMap(Level));
	const auto Diagnostics = Stale->GetMaterialCompileDiagnostics(Level);
	ASSERT_EQ(Diagnostics.size(), 1u);
	EXPECT_TRUE(Diagnostics.front().Message.contains("Incompatible material payload")) << Diagnostics.front().Message;
}
