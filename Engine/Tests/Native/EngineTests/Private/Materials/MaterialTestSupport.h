#pragma once

#include "CoreMinimal.h"
#include "Texture/TextureDefines.h"
#include "RHITextureReference.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialIR.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVector.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "ExplicitMaterialProgramTestFixture.h"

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
#include "EngineTestSupport.h"
#include "SceneInfo.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Engine/Actor.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "PropertyEditor/PropertyEditing.h"
#include "PropertyEditor/PropertyView.h"
#include "DObject/Class.h"
#include "StaticMeshMaterialSlotDetails.h"
#include "Workspace/LevelEditorContext.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Modules/ModuleTestSupport.h"
#include "RenderingThread.h"
#include "MaterialShaderInventoryTestSupport.h"
#include "SceneTestAccess.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Texture/Texture2D.h"
#include "Widgets/MaterialPreview.h"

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
			const auto State = Material.GetMaterialCompileStatus().State;
			if (State != Durin::EMaterialCompileState::Running)
				return State == Durin::EMaterialCompileState::Ready;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return false;
	}

	auto MakeCompiledPBRMaterialForTest() -> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>();
		if (!Material || !Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Material)) return nullptr;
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

	auto ContainsSerializedField(const Durin::ObjectPackage::FLinkerTables& Linker,
		std::string_view Name) -> bool
	{
		auto Contains = [&](auto& Self, const auto& Value) -> bool {
			for (const auto& Tag : Value.Properties)
				if (Tag.FieldName == Name || Self(Self, Tag.Value)) return true;
			if constexpr (requires { Value.Elements; })
				for (const auto& Element : Value.Elements)
					if (Self(Self, Element)) return true;
			return false;
		};
		return std::ranges::any_of(Linker.Exports, [&](const auto& Export) { return Contains(Contains, Export); });
	}

	auto ContainsSerializedField(Durin::FByteView Bytes,
		const Durin::FPackagePath& PackagePath, std::string_view Name) -> bool
	{
		Durin::ObjectPackage::FLinkerTables Linker;
		return Durin::ObjectPackage::ReadPackage(Bytes, {}, PackagePath, Linker)
			&& ContainsSerializedField(Linker, Name);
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
		FMaterialTestEngine()
			: DEngine(Durin::FObjectInitializer::Get())
		{
		}

		auto CreateTestScene() -> Durin::FScene*
		{
			Durin::FRendererModule SceneFactory;
			MainScene = SceneFactory.CreateScene();
			auto* Result = static_cast<Durin::FScene*>(MainScene.get());
			return Result;
		}

		auto ResetTestScene() -> void { Durin::FSceneInterfaceTestAccess::ReleaseScene(MainScene); }
		auto SetTestRendererModule(Durin::IRendererModule* InRendererModule) -> void { RendererModule = InRendererModule; }
	};

	auto WaitForRenderingThread() -> void
	{
		Durin::FRenderCommandFence Fence;
		Fence.BeginFence();
		Fence.Wait();
	}

	using namespace Durin;
	// Test-only projection of familiar PBR names from generic compiled fields.
	struct FMaterialTestBinding
	{
		FMaterialRenderRepresentation Representation;
		FVector4f BaseColor{0.f, 0.f, 0.f, 1.f};
		FVector3f Emissive{0.0f};
		FVector3f Normal{0.0f, 0.0f, 1.0f};
		float Metallic = 0.0f;
		float Roughness = 0.5f;
		float AmbientOcclusion = 1.0f;
		float OpacityMask = 1.0f;
		std::array<float, 8> UVChannels{};
		std::array<FVector2f, 8> UVScales{};
		std::array<FVector2f, 8> UVOffsets{};
		std::array<FRHITextureReferenceRef, 8> Textures{};
		std::array<float, 8> UVRotations{};
		std::array<FMaterialSamplerState, 8> Samplers{};

		FMaterialTestBinding()
		{
			UVScales.fill(FVector2f(1.0f, 1.0f));
		}
	};

	auto GetMaterialBinding(
		const Durin::FMaterialRenderRepresentation& Representation)
		-> FMaterialTestBinding
	{
		FMaterialTestBinding Binding;
		Binding.Representation = Representation;
		if (Binding.Representation.GetLayout().Identity.Version
			== Durin::CompiledMaterialRenderLayoutVersion)
		{
			const auto Payload = Representation.GetUniformPayload();
			const auto Resources = Representation.GetResources();
			auto Read = [&](const Durin::FMaterialFieldKey& Id, uint32 Component = 0) {
				const auto& Fields = Representation.GetLayout().Fields;
				const auto It = std::ranges::find(
					Fields, Id, &Durin::FMaterialRenderField::ParameterId);
				float Value = 0.0f;
				if (It != Fields.end()
					&& It->Storage == Durin::EMaterialRenderFieldStorage::Uniform
					&& It->Offset + (Component + 1) * sizeof(float) <= Payload.size())
					std::memcpy(&Value, Payload.data() + It->Offset
						+ Component * sizeof(float), sizeof(Value));
				return Value;
			};
			using Role = Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterRole;
			using Kind = Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind;
			const auto FieldName = [](Role R, Kind K) {
				const auto Definitions = Durin::AssetForge::Builtins::GetPBRMaterialParameterDefinitions();
				const auto Id = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterId(R, K);
				const auto It = std::ranges::find(Definitions, Id, &Durin::FMaterialParameterDefinition::Id);
				return It == Definitions.end() ? Durin::FMaterialFieldKey{} : Durin::FMaterialFieldKey(It->Name.ToString());
			};
			const auto ValueId = [&](Role R) {
				return FieldName(R, Kind::Value);
			};
			const auto& Fields = Representation.GetLayout().Fields;
			const auto Has = [&](const Durin::FMaterialFieldKey& Id) {
				return std::ranges::find(Fields, Id,
					&Durin::FMaterialRenderField::ParameterId) != Fields.end();
			};
			if (Has(ValueId(Role::BaseColor)))
				Binding.BaseColor = {Read(ValueId(Role::BaseColor), 0),
					Read(ValueId(Role::BaseColor), 1), Read(ValueId(Role::BaseColor), 2),
					Has(ValueId(Role::Opacity)) ? Read(ValueId(Role::Opacity)) : Binding.BaseColor.a};
			if (Has(ValueId(Role::Normal))) Binding.Normal = {Read(ValueId(Role::Normal), 0),
				Read(ValueId(Role::Normal), 1), Read(ValueId(Role::Normal), 2)};
			if (Has(ValueId(Role::Metallic))) Binding.Metallic = Read(ValueId(Role::Metallic));
			if (Has(ValueId(Role::Roughness))) Binding.Roughness = Read(ValueId(Role::Roughness));
			if (Has(ValueId(Role::AmbientOcclusion))) Binding.AmbientOcclusion = Read(ValueId(Role::AmbientOcclusion));
			if (Has(ValueId(Role::Emissive))) Binding.Emissive = {Read(ValueId(Role::Emissive), 0),
				Read(ValueId(Role::Emissive), 1), Read(ValueId(Role::Emissive), 2)};
			if (Has(ValueId(Role::OpacityMask))) Binding.OpacityMask = Read(ValueId(Role::OpacityMask));
			for (size_t RoleIndex = 0; RoleIndex < 8; ++RoleIndex)
			{
				const Role R = static_cast<Role>(RoleIndex);
				const auto ChannelId = FieldName(R, Kind::UVChannel);
				const auto ScaleId = FieldName(R, Kind::UVScale);
				const auto OffsetId = FieldName(R, Kind::UVOffset);
				const auto RotationId = FieldName(R, Kind::UVRotation);
				if (Has(ChannelId)) Binding.UVChannels[RoleIndex] = Read(ChannelId);
				if (Has(ScaleId)) Binding.UVScales[RoleIndex] = {Read(ScaleId, 0), Read(ScaleId, 1)};
				if (Has(OffsetId)) Binding.UVOffsets[RoleIndex] = {Read(OffsetId, 0), Read(OffsetId, 1)};
				if (Has(RotationId)) Binding.UVRotations[RoleIndex] = Read(RotationId);
				const auto TextureId = FieldName(R, Kind::Texture);
				const auto Field = std::ranges::find(Fields, TextureId,
					&Durin::FMaterialRenderField::ParameterId);
				if (Field != Fields.end() && Field->CompactIndex < Resources.size())
				{
					Binding.Textures[RoleIndex] = Resources[Field->CompactIndex];
					Binding.Samplers[RoleIndex] = Binding.Representation.GetSamplers()[Field->CompactIndex];
				}
			}
		}
		// Error color is shader-owned; it has no declared uniform field.
		if (Representation.GetRecordId() == 0u)
			Binding.BaseColor = Durin::FVector4f(1.0f, 0.0f, 1.0f, 1.0f);
		return Binding;
	}

	struct FSceneSnapshot
	{
		Durin::FStaticMeshSceneProxy* Proxy = nullptr;
		Durin::FMaterialRenderRepresentation Material;
		std::shared_ptr<const Durin::FMaterialShaderMap> ShaderMap;
		Durin::EMaterialBlendMode BlendMode{};
		Durin::FMatrix Transform{1.0};

		uint64 ProxyCount = 0;
	};

	struct FMaterialSlotsSnapshot
	{
		Durin::FStaticMeshSceneProxy* Proxy = nullptr;
		const Durin::FStaticMeshRenderData* RenderData = nullptr;
		std::vector<Durin::FMaterialRenderRepresentation> Materials;
		std::vector<Durin::FMaterialStaticProperties> Properties;
		std::vector<const Durin::FMaterialRenderProxy*> MaterialProxies;

	};

	auto CaptureScene(Durin::FScene* Scene) -> FSceneSnapshot
	{
		FSceneSnapshot Snapshot;
		Durin::EnqueueRenderCommand("CaptureMaterialTestScene", [Scene, &Snapshot](Durin::FRHICommandListImmediate& CommandList) {
			Scene->UpdateAllPrimitiveSceneInfos();
			Snapshot.ProxyCount = Scene->GetPrimitiveSceneInfos().size();
			if (Scene->GetPrimitiveSceneInfos().empty()) return;
			const Durin::FPrimitiveSceneInfo* Info = Scene->GetPrimitiveSceneInfos().front();
			Snapshot.Proxy = dynamic_cast<Durin::FStaticMeshSceneProxy*>(&Info->GetProxy());
			if (Snapshot.Proxy == nullptr) return;
			const auto& Proxy = Snapshot.Proxy->GetMaterialRenderProxy(0);
			if (Proxy && Proxy->EvaluateUniformExpressions_RenderThread())
			{
				const auto* Resource = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
				Snapshot.Material = Proxy->GetUniformExpressionCache().Representation;
				Snapshot.ShaderMap = Resource->GetRenderingThreadShaderMap();
				Snapshot.BlendMode = Resource->GetBlendMode();
			}
			Snapshot.Transform = Info->GetProxy().GetLocalToWorld();
		});
		WaitForRenderingThread();
		return Snapshot;
	}

	auto CaptureMaterialSlots(Durin::FScene* Scene) -> FMaterialSlotsSnapshot
	{
		FMaterialSlotsSnapshot Snapshot;
		Durin::EnqueueRenderCommand("CaptureMaterialSlots", [Scene, &Snapshot](Durin::FRHICommandListImmediate&) {
			Scene->UpdateAllPrimitiveSceneInfos();
			if (Scene->GetPrimitiveSceneInfos().empty()) return;
			Snapshot.Proxy = dynamic_cast<Durin::FStaticMeshSceneProxy*>(&Scene->GetPrimitiveSceneInfos().front()->GetProxy());
			if (Snapshot.Proxy == nullptr) return;
			Snapshot.RenderData = Snapshot.Proxy->GetRenderData();
			for (const auto& Proxy : Snapshot.Proxy->GetUsedMaterials())
			{
				const auto* Resource = Proxy ? Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel()) : nullptr;
				Snapshot.Properties.push_back(Resource ? Resource->GetRenderingThreadProperties() : Durin::FMaterialStaticProperties{});
				Snapshot.Materials.push_back(Proxy && Proxy->EvaluateUniformExpressions_RenderThread()
					? Proxy->GetUniformExpressionCache().Representation : Durin::FMaterialRenderRepresentation{});
				Snapshot.MaterialProxies.push_back(Proxy.GetReference());
			}
		});
		WaitForRenderingThread();
		return Snapshot;
	}

	class FRenderSceneHarness
	{
	public:
		FRenderSceneHarness()
		{
			InitializeDObjectSystem();
			bOwnsRenderingThread =
				!Durin::IsRenderingThreadRunning();
			if (bOwnsRenderingThread) Durin::InitRenderingThread();
			if (Durin::FMountPaths::FindMountForVirtualPath(
					Durin::DMaterial::DefaultMaterialPackagePath))
			{
				Durin::DMaterial::InitDefaultMaterials();
			}
			Scene = Engine.CreateTestScene();
			Durin::GEngine = &Engine;
			World = Durin::NewObject<Durin::DWorld>(&Engine, "MaterialTestWorld");
			EXPECT_TRUE(World->InitWorld());
			Durin::AddToRoot(World.Get());
			World->ActivatePersistentLevel();
			Engine.SetWorld(World.Get());
		}

		~FRenderSceneHarness() { Shutdown(); }

		auto Shutdown() -> void
		{
			if (!bActive) return;
			Engine.SetWorld(nullptr);
			if (Scene != nullptr)
			{
				Engine.ResetTestScene();
				WaitForRenderingThread();
				Scene = nullptr;
			}
			if (World)
			{
				Durin::RemoveFromRoot(World.Get());
				Durin::MarkObjectHierarchyAsGarbage(World.Get());
				World = nullptr;
			}
			Durin::GEngine = nullptr;
			Durin::DMaterial::ShutdownDefaultMaterials();
			if (bOwnsRenderingThread) Durin::ShutdownRenderingThread();
			bActive = false;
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
		Durin::FScene* Scene = nullptr;
		Durin::TObjectPtr<Durin::DWorld> World;
		bool bActive = true;
		bool bOwnsRenderingThread = false;
	};

	class FMaterialPreviewHarness
	{
	public:
		FMaterialPreviewHarness()
			: RendererLifecycle("MaterialPreviewRendererTest")
		{
			InitializeDObjectSystem();
			bOwnsRenderingThread =
				!Durin::IsRenderingThreadRunning();
			if (bOwnsRenderingThread) Durin::InitRenderingThread();
			if (Durin::FMountPaths::FindMountForVirtualPath(
					Durin::DMaterial::DefaultMaterialPackagePath))
			{
				Durin::DMaterial::InitDefaultMaterials();
			}
			RendererLifecycle.Start(RendererModule);
			Engine.SetTestRendererModule(&RendererModule);
			Durin::GEngine = &Engine;
		}

		~FMaterialPreviewHarness()
		{
			Durin::GEngine = nullptr;
			ShutdownRenderer();
			WaitForRenderingThread();
			Durin::DMaterial::ShutdownDefaultMaterials();
			if (bOwnsRenderingThread) Durin::ShutdownRenderingThread();
		}
		auto ShutdownRenderer() -> void
		{
			if (!bRendererStarted) return;
			RendererLifecycle.Shutdown();
			bRendererStarted = false;
		}

		FMaterialTestEngine Engine;
		Durin::FRendererModule RendererModule;
		Durin::FModuleTestHarness RendererLifecycle;
		bool bOwnsRenderingThread = false;
		bool bRendererStarted = true;
	};

	auto ExpectColorNear(const Durin::FVector4f& Actual, const Durin::FVector4f& Expected) -> void
	{
		EXPECT_NEAR(Actual.r, Expected.r, 1.e-6f);
		EXPECT_NEAR(Actual.g, Expected.g, 1.e-6f);
		EXPECT_NEAR(Actual.b, Expected.b, 1.e-6f);
		EXPECT_NEAR(Actual.a, Expected.a, 1.e-6f);
	}

	auto FindObjectByName(std::string_view Name) -> Durin::DObject*
	{
		const auto Objects = Durin::GDObjectArray.GetAll(Durin::EObjectQueryScope::LiveOnly);
		const auto It = std::ranges::find_if(Objects, [Name](const Durin::DObject* Object) {
			return Object && Object->GetName() == Name;
		});
		return It == Objects.end() ? nullptr : *It;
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

	auto MakeMaterialValueTarget(Durin::DMaterial* Material, const Durin::FGuid& Id, Durin::FName FieldName)
		-> std::optional<Durin::FPropertyEditTarget>
	{
		using namespace Durin;
		for (const auto& Expression : Material->GetExpressionCollection().Expressions)
			if (auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get()); Parameter && Parameter->Metadata.Id == Id)
			{
				auto* Field = Parameter->GetClass()->FindPropertyByName("DefaultValue");
				if (FieldName != FName("ScalarValue") || !Cast<DMaterialExpressionScalarParameter>(Parameter) || !Field) return std::nullopt;
				return FPropertyEditTarget::ForMember(Parameter, Field);
			}
		return std::nullopt;
	}
}

namespace
{
	struct FDualLayerRustFixture
	{
		std::vector<Durin::FMaterialParameterDefinition> Definitions;
		Durin::Testing::FTestMaterialExpressionGraph Graph;
	};

	inline auto MakeDualLayerRustFixture() -> FDualLayerRustFixture
	{
		using namespace Durin;
		auto Numeric = [](const char* Name, EMaterialParameterType Type,
			FMaterialParameterValue Value) {
			FMaterialParameterDefinition Result;
			Result.Id = FGuid::NewGuid(); Result.Name = FName(Name);
			Result.DisplayName = Name; Result.Type = Type; Result.Value = Value;
			return Result;
		};
		auto Texture = [](const char* Name, EMaterialTextureFallback Fallback) {
			FMaterialParameterDefinition Result;
			Result.Id = FGuid::NewGuid(); Result.Name = FName(Name);
			Result.DisplayName = Name; Result.Type = EMaterialParameterType::Texture;
			Result.Value = FMaterialParameterValue::MakeTexture(nullptr, {}, Fallback);
			Result.TextureUsage = Fallback == EMaterialTextureFallback::FlatRGNormal ? ETextureUsage::Normal : ETextureUsage::Color;
			return Result;
		};
		std::vector<FMaterialParameterDefinition> Definitions{
			Texture("MetalColorTexture", EMaterialTextureFallback::White),
			Texture("MetalNormalTexture", EMaterialTextureFallback::FlatRGNormal),
			Texture("RustColorTexture", EMaterialTextureFallback::White),
			Texture("RustNormalTexture", EMaterialTextureFallback::FlatRGNormal),
			Texture("RustMaskTexture", EMaterialTextureFallback::Black),
			Numeric("RustAmount", EMaterialParameterType::Scalar,
				FMaterialParameterValue::MakeScalar(0.35f)),
			Numeric("RustTiling", EMaterialParameterType::Scalar,
				FMaterialParameterValue::MakeScalar(2.0f))};
		const FGuid RustAmountId = Definitions[5].Id;
		Testing::FTestMaterialExpressionGraph Graph;
		auto Add = [&](MIR::FInstruction Opcode, EMaterialProgramValueType Type,
			std::vector<FMaterialExpressionInput> Inputs = {}, FGuid ParameterId = {}) {
			return Testing::MakeLink(Graph.Add(Opcode, Type, std::move(Inputs), ParameterId, {}, Definitions));
		};
		auto Swizzle = [&](FMaterialExpressionInput Input,
			EMaterialProgramValueType Type, std::initializer_list<uint8> Channels) {
			const auto Result = Add(MIR::FInstruction{MIR::FSwizzle{}}, Type, {Input});
			std::array<bool, 4> Selected{};
			for (uint8 Channel : Channels) Selected.at(Channel) = true;
			Cast<DMaterialExpressionComponentMask>(Graph.Expressions.back().Get())->SetChannels(Selected);
			return Result;
		};
		const auto Channel = Add(MIR::FInstruction{MIR::FConstant{}},
			EMaterialProgramValueType::Float);
		const auto UV = Add(MIR::FInstruction{MIR::EExternal::UVChannel},
			EMaterialProgramValueType::Float2, {Channel});
		const auto Tiling = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}},
			EMaterialProgramValueType::Float, {}, Definitions[6].Id);
		const auto Tiling2 = Add(MIR::FInstruction{MIR::EComposite::Splat2},
			EMaterialProgramValueType::Float2, {Tiling});
		const auto ScaledUV = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}},
			EMaterialProgramValueType::Float2, {UV, Tiling2});
		auto Sample = [&](size_t DefinitionIndex) {
			const auto Parameter = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::TextureParameter, {}}},
				EMaterialProgramValueType::Texture2D, {}, Definitions[DefinitionIndex].Id);
			return Add(MIR::FInstruction{MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false}},
				EMaterialProgramValueType::Float4, {Parameter, ScaledUV});
		};
		const auto MetalColor = Swizzle(Sample(0), EMaterialProgramValueType::Float3, {0, 1, 2});
		auto MetalNormal = Sample(1); MetalNormal.OutputIndex = 1;
		const auto RustColor = Swizzle(Sample(2), EMaterialProgramValueType::Float3, {0, 1, 2});
		auto RustNormal = Sample(3); RustNormal.OutputIndex = 1;
		const auto RustMask = Swizzle(Sample(4), EMaterialProgramValueType::Float, {0});
		const auto Amount = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}},
			EMaterialProgramValueType::Float, {}, RustAmountId);
		const auto WeightedMask = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}},
			EMaterialProgramValueType::Float, {RustMask, Amount});
		const auto Alpha = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Saturate}},
			EMaterialProgramValueType::Float, {WeightedMask});
		Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Lerp}},
			EMaterialProgramValueType::Float3, {MetalColor, RustColor, Alpha});
		Graph.Outputs.Get(EMaterialProperty::MP_Normal) = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Lerp}},
			EMaterialProgramValueType::Float3, {MetalNormal, RustNormal, Alpha});
		return {std::move(Definitions), std::move(Graph)};
	}
}
