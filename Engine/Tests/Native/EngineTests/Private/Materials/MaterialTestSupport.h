#pragma once

#include "CoreMinimal.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "EngineTestEnvironment.h"
#include "Texture/TextureDefines.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"

#include "StaticMeshTestAccess.h"

#include "Asset/PackageSerialization.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "Asset/AssetRetention.h"
#include "Asset/AssetCompilingManager.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/DObjectArray.h"
#include "DObject/Archive.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/PackageFormat.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/DObjectGlobals.h"
#include "Engine/Actor.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "DObject/Class.h"
#include "StaticMeshMaterialSlotDetails.h"
#include "Workspace/LevelEditorContext.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleTestSupport.h"
#include "RenderingThread.h"
#include "MaterialShaderInventoryTestSupport.h"
#include "RendererModule.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Texture/Texture2D.h"

#include <gtest/gtest.h>

namespace
{
	auto FinishMaterialCompileForTest(
		Durin::DMaterialInterface& Material,
		std::chrono::milliseconds Timeout = std::chrono::seconds(10)) -> bool
	{
		const auto Deadline = std::chrono::steady_clock::now() + Timeout;
		while (std::chrono::steady_clock::now() < Deadline)
		{
			Durin::FAssetCompilingManager::Get().ProcessAsyncTasks();
			const auto State = Material.GetMaterialResourceStatus().State;
			if (State != Durin::EMaterialResourceState::Preparing)
				return State == Durin::EMaterialResourceState::Ready;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return false;
	}

	auto MakeCompiledPBRMaterialForTest() -> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>();
		if (!Material || !Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Material)) return nullptr;
		return FinishMaterialCompileForTest(*Material) ? Material : nullptr;
	}

	constexpr uint8 MaterialTexturePngBytes[] = {
		137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 2, 0, 0, 0, 1, 8, 6, 0, 0, 0, 244, 34, 127, 138,
		0, 0, 0, 17, 73, 68, 65, 84, 120, 156, 99, 248, 207, 192, 240, 159, 129, 129, 129, 1, 0, 12, 252, 1, 255, 253, 45, 119, 109,
		0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};

	auto WriteMaterialTextureFixture(const std::filesystem::path& Path) -> void
	{
		std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
		Stream.write(reinterpret_cast<const char*>(MaterialTexturePngBytes), sizeof(MaterialTexturePngBytes));
	}

	auto ReplaceAll(std::string& Text, std::string_view From, std::string_view To) -> void
	{
		size_t Offset = 0;
		while ((Offset = Text.find(From, Offset)) != std::string::npos)
		{
			Text.replace(Offset, From.size(), To);
			Offset += To.size();
		}
	}

		auto WriteStaticMeshSlotVariant(
		const std::filesystem::path& Path,
		std::string_view MaterialDeclarations,
		std::optional<std::pair<std::string_view, std::string_view>> PrimitiveReplacement = std::nullopt,
		bool bReplaceLastOnly = false,
		std::optional<uint32> AppendedMaterialIndex = std::nullopt,
		bool bSwapPrimitiveMaterialIndices = false) -> void
	{
		std::ifstream Input(std::filesystem::path(DURIN_TEST_DATA_DIR) / "MultiSection.gltf");
		ASSERT_TRUE(Input.is_open());
		std::string Text((std::istreambuf_iterator<char>(Input)), std::istreambuf_iterator<char>());
		const size_t MaterialsBegin = Text.find("\"materials\": [");
		const size_t MaterialsEnd = Text.find("],", MaterialsBegin);
		ASSERT_NE(MaterialsBegin, std::string::npos);
		ASSERT_NE(MaterialsEnd, std::string::npos);
		const size_t ContentBegin = Text.find('[', MaterialsBegin) + 1;
		Text.replace(ContentBegin, MaterialsEnd - ContentBegin, MaterialDeclarations);
		if (PrimitiveReplacement)
		{
			if (bReplaceLastOnly)
			{
				const size_t Offset = Text.rfind(PrimitiveReplacement->first);
				ASSERT_NE(Offset, std::string::npos);
				Text.replace(Offset, PrimitiveReplacement->first.size(), PrimitiveReplacement->second);
			}
			else
			{
				ReplaceAll(Text, PrimitiveReplacement->first, PrimitiveReplacement->second);
			}
		}
		if (AppendedMaterialIndex)
		{
			const size_t PrimitiveBegin = Text.find("{ \"attributes\"");
			const size_t PrimitiveEnd = Text.find('\n', PrimitiveBegin);
			ASSERT_NE(PrimitiveBegin, std::string::npos);
			ASSERT_NE(PrimitiveEnd, std::string::npos);
			std::string Primitive = Text.substr(PrimitiveBegin, PrimitiveEnd - PrimitiveBegin);
			if (!Primitive.empty() && Primitive.back() == ',') Primitive.pop_back();
			const size_t MaterialOffset = Primitive.rfind("\"material\": ");
			ASSERT_NE(MaterialOffset, std::string::npos);
			const size_t ValueOffset = MaterialOffset + std::string_view("\"material\": ").size();
			Primitive.replace(ValueOffset, 1, std::to_string(*AppendedMaterialIndex));
			const size_t PrimitivesEnd = Text.find("\n      ]", PrimitiveEnd);
			ASSERT_NE(PrimitivesEnd, std::string::npos);
			Text.insert(PrimitivesEnd, ",\n        " + Primitive);
		}
		if (bSwapPrimitiveMaterialIndices)
		{
			ReplaceAll(Text, R"("material": 0)", R"("material": 2)");
			ReplaceAll(Text, R"("material": 1)", R"("material": 0)");
			ReplaceAll(Text, R"("material": 2)", R"("material": 1)");
			const size_t FirstBegin = Text.find("        { \"attributes\"");
			const size_t FirstEnd = Text.find('\n', FirstBegin);
			const size_t SecondBegin = Text.find("        { \"attributes\"", FirstEnd);
			const size_t SecondEnd = Text.find('\n', SecondBegin);
			ASSERT_NE(FirstBegin, std::string::npos);
			ASSERT_NE(FirstEnd, std::string::npos);
			ASSERT_NE(SecondBegin, std::string::npos);
			ASSERT_NE(SecondEnd, std::string::npos);
			std::string First = Text.substr(FirstBegin, FirstEnd - FirstBegin);
			std::string Second = Text.substr(SecondBegin, SecondEnd - SecondBegin);
			if (!First.empty() && First.back() == ',') First.pop_back();
			if (!Second.empty() && Second.back() == ',') Second.pop_back();
			Text.replace(FirstBegin, SecondEnd - FirstBegin, Second + ",\n" + First);
		}
		std::ofstream Output(Path, std::ios::trunc);
		ASSERT_TRUE(Output.is_open());
		Output << Text;
		ASSERT_TRUE(Output.good());
	}

	class FMaterialTestEngine final : public Durin::DEngine
	{
	public:
		explicit FMaterialTestEngine(Durin::EWorldType Host = Durin::EWorldType::Game)
			: DEngine(Durin::FObjectInitializer::Get()), HostType(Host) {}

		auto GetInitialWorldType() const -> Durin::EWorldType override { return HostType; }
	private:
		const Durin::EWorldType HostType;
	};

	auto WaitForRenderingThread() -> void
	{
		Durin::FRenderCommandFence Fence;
		Fence.BeginFence();
		Fence.Wait();
	}

	using namespace Durin;
	class FRenderSceneHarness
	{
	public:
		explicit FRenderSceneHarness(EWorldType Host = EWorldType::Game) : Engine(Host)
		{
			EXPECT_TRUE(EngineEnv.InitForMaterialTests());
			EngineEnv.SetEngine(&Engine);
			World = Durin::NewObject<Durin::DWorld>(&Engine, "MaterialTestWorld");
			EXPECT_TRUE(World->InitWorld({.Renderer = &Renderer}));
			Durin::AddToRoot(World.Get());
			Engine.SetWorld(World.Get());
		}

		~FRenderSceneHarness()
		{
			Engine.SetWorld(nullptr);
			if (World)
			{
				World->CleanupWorld();
				WaitForRenderingThread();
				Durin::RemoveFromRoot(World.Get());
				Durin::MarkObjectHierarchyAsGarbage(World.Get());
				World = nullptr;
			}
			EngineEnv.Reset();
			// Retire world children while their stack-owned engine outer is still alive.
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		}

		auto CreateStaticMeshComponent(Durin::FName Name)
			-> Durin::DStaticMeshComponent*
		{
			Durin::AActor* Actor = World->SpawnActor<Durin::AActor>(
				Durin::FName(std::format("{}Owner", Name.ToString())));
			return Actor
				? Durin::Cast<Durin::DStaticMeshComponent>(Actor->AddInstanceComponent(
					Durin::DStaticMeshComponent::StaticClass(), Name))
				: nullptr;
		}

		FMaterialTestEngine Engine;
		Durin::FRendererModule Renderer;
		Durin::TObjectPtr<Durin::DWorld> World;
		Durin::Testing::FEngineTestEnvironment EngineEnv;
	};

	class FMaterialPreviewHarness
	{
	public:
		FMaterialPreviewHarness()
			: RendererLifecycle("MaterialPreviewRendererTest")
		{
			EXPECT_TRUE(EngineEnv.InitForMaterialTests());
			RendererLifecycle.Start(RendererModule);
			EngineEnv.SetEngine(&Engine);
		}

		~FMaterialPreviewHarness()
		{
			EngineEnv.RestoreEngine();
			ShutdownRenderer();
			WaitForRenderingThread();
		}
		auto ShutdownRenderer() -> void
		{
			if (!bRendererStarted) return;
			RendererLifecycle.Shutdown();
			bRendererStarted = false;
		}

		auto GetPreviewWorlds() const -> std::vector<Durin::DWorld*>
		{
			using namespace Durin;
			std::vector<DWorld*> Worlds;
			for (auto* Child : GDObjectArray.GetObjectsWithOuter(&Engine, EObjectQueryScope::LiveOnly))
			{
				auto* World = Cast<DWorld>(Child);
				if (World && World->GetWorldType() == EWorldType::EditorPreview)
					Worlds.push_back(World);
			}
			return Worlds;
		}

		Durin::FRendererModule RendererModule;
		Durin::Testing::FRenderTestEngine Engine{RendererModule, Durin::EWorldType::Game};
		Durin::FModuleTestHarness RendererLifecycle;
		Durin::Testing::FEngineTestEnvironment EngineEnv;
		bool bRendererStarted = true;
	};

	auto ExpectColorNear(const Durin::FVector4f& Actual, const Durin::FVector4f& Expected) -> void
	{
		EXPECT_NEAR(Actual.r, Expected.r, 1.e-6f);
		EXPECT_NEAR(Actual.g, Expected.g, 1.e-6f);
		EXPECT_NEAR(Actual.b, Expected.b, 1.e-6f);
		EXPECT_NEAR(Actual.a, Expected.a, 1.e-6f);
	}

	auto AddDebugMaterialSlot(Durin::DStaticMesh* Mesh, std::string_view Name) -> void
	{
		auto* Slots = static_cast<Durin::FArrayProperty*>(Mesh->GetClass()->FindPropertyByName("MaterialSlots"));
		ASSERT_NE(Slots, nullptr);
		const uint64 Index = Slots->Num(Mesh);
		ASSERT_TRUE(Slots->Resize(Mesh, Index + 1).has_value());
		auto* Slot = static_cast<Durin::FMeshMaterialSlotDefinition*>(Slots->GetMutableElementPtr(Mesh, Index));
		ASSERT_NE(Slot, nullptr);
		Slot->Name = Durin::FName(Name);
		Slot->SourceName = std::string(Name);
		Slot->SourceMaterialIndex = static_cast<uint32>(Index);
		Durin::FStaticMeshTestAccess::GetMutableRenderData(Mesh)
			->MaterialSlots.push_back(
				{std::string(Name),
					static_cast<uint32>(Index)});
	}
}
