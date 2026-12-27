#include "NativeRenderingThreadEnvironment.h"
#include "RHIBufferUploadData.h"
#include "NativeRHIExecutionTestSupport.h"
#include "Tasks/TaskScheduler.h"
#include <gtest/gtest.h>
#include "VulkanTestSupport.h"

#include "Backend/RHICompletionBackend.h"
#include "../../RDGTestAccess.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"

#include "PCH.VulkanRHI.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "HAL/PlatformLTS.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RHIResources.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "RenderingThread.h"
#include "SlangShaderCompiler.h"
#include "Shader/Shader.h"
#if DURIN_WITH_EDITOR
#include "Texture/TextureMipBuilder.h"
#include "Texture/Texture2DBuildOperations.h"
#endif
#include "VulkanDynamicRHI.h"
#include "VulkanDiagnostics.h"
#include "VulkanRHIPrivate.h"
#include "VulkanTexture.h"
#include "VulkanView.h"
#include "VulkanDevice.h"
#include "VulkanSubmissionProbe.h"
#include "VulkanContext.h"
#include "VulkanBuffer.h"
#include "NativeTestEnvironmentVariable.h"
#include "VulkanRHITestEnvironment.h"
#include "VulkanIntegrationTestFixture.h"

namespace Durin
{
	namespace
	{
		BEGIN_RDG_PARAMETERS(FInteropInitializeParameters)
			RDG_PARAMETER_FIELD(Buffer, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
			RDG_PARAMETER_FIELD(Texture, (FRDGTextureUAVRef), MakeRDGComputeTextureUAVMetadata, ERDGUse::Write, true)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FInteropInitializeParameters)

		BEGIN_RDG_PARAMETERS(FInteropUpdateParameters)
			RDG_PARAMETER_FIELD(Buffer, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
			RDG_PARAMETER_FIELD(Texture, (FRDGTextureUAVRef), MakeRDGComputeTextureUAVMetadata, ERDGUse::ReadWrite, false)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FInteropUpdateParameters)

		BEGIN_RDG_PARAMETERS(FRasterSamplingParameters)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(Image, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FRasterSamplingParameters)

		BEGIN_RDG_PARAMETERS(FRasterBufferParameters)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(Words, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FRasterBufferParameters)


		constexpr uint32 TestMipCount = 3;
		constexpr uint32 TestTextureCount = 11;
		constexpr uint32 ResultCount = TestMipCount * TestTextureCount;

		struct FFloat4
		{
			float X;
			float Y;
			float Z;
			float W;
		};

		struct FVulkanBufferAllocation
		{
			VkBuffer Buffer = VK_NULL_HANDLE;
			VkDeviceMemory Memory = VK_NULL_HANDLE;
			void* MappedData = nullptr;
		};

		auto FindMemoryType(
			VkPhysicalDevice PhysicalDevice,
			uint32 TypeBits,
			VkMemoryPropertyFlags RequiredProperties
		) -> uint32
		{
			VkPhysicalDeviceMemoryProperties Properties{};
			vkGetPhysicalDeviceMemoryProperties(PhysicalDevice, &Properties);
			for (uint32 Index = 0; Index < Properties.memoryTypeCount; ++Index)
			{
				if ((TypeBits & (1u << Index)) != 0
					&& (Properties.memoryTypes[Index].propertyFlags & RequiredProperties) == RequiredProperties)
				{
					return Index;
				}
			}
			return UINT32_MAX;
		}

		auto CreateReadbackBuffer(
			VkDevice Device,
			VkPhysicalDevice PhysicalDevice,
			VkDeviceSize Size
		) -> FVulkanBufferAllocation
		{
			FVulkanBufferAllocation Allocation;
			const VkBufferCreateInfo BufferInfo{
				.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
				.size = Size,
				.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
				.sharingMode = VK_SHARING_MODE_EXCLUSIVE
			};
			if (vkCreateBuffer(Device, &BufferInfo, nullptr, &Allocation.Buffer) != VK_SUCCESS)
			{
				return {};
			}

			VkMemoryRequirements Requirements{};
			vkGetBufferMemoryRequirements(Device, Allocation.Buffer, &Requirements);
			const uint32 MemoryType = FindMemoryType(
				PhysicalDevice,
				Requirements.memoryTypeBits,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
			);
			if (MemoryType == UINT32_MAX)
			{
				vkDestroyBuffer(Device, Allocation.Buffer, nullptr);
				return {};
			}

			const VkMemoryAllocateInfo AllocateInfo{
				.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
				.allocationSize = Requirements.size,
				.memoryTypeIndex = MemoryType
			};
			if (vkAllocateMemory(Device, &AllocateInfo, nullptr, &Allocation.Memory) != VK_SUCCESS
				|| vkBindBufferMemory(Device, Allocation.Buffer, Allocation.Memory, 0) != VK_SUCCESS
				|| vkMapMemory(Device, Allocation.Memory, 0, Size, 0, &Allocation.MappedData) != VK_SUCCESS)
			{
				if (Allocation.Memory != VK_NULL_HANDLE)
				{
					vkFreeMemory(Device, Allocation.Memory, nullptr);
				}
				vkDestroyBuffer(Device, Allocation.Buffer, nullptr);
				return {};
			}
			std::memset(Allocation.MappedData, 0, static_cast<size_t>(Size));
			return Allocation;
		}

		auto SrgbToLinear(float Value) -> float
		{
			return Value <= 0.04045f
				? Value / 12.92f
				: std::pow((Value + 0.055f) / 1.055f, 2.4f);
		}

		auto MakeSolidMip(uint32 Size, const std::array<uint8, 4>& Color) -> Durin::FByteBuffer
		{
			Durin::FByteBuffer Pixels(static_cast<size_t>(Size) * Size * 4);
			for (size_t Offset = 0; Offset < Pixels.size(); Offset += 4)
			{
				std::memcpy(Pixels.data() + Offset, Color.data(), Color.size());
			}
			return Pixels;
		}

		auto CreateAndUploadTexture(
			FRHICommandListImmediate& RHICmdList,
			EPixelFormat Format,
			const std::array<std::array<uint8, 4>, TestMipCount>& Colors
		) -> FTextureRHIRef
		{
			const FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D("VulkanSamplingTest")
				.SetExtent(FIntPoint(4, 4))
				.SetNumMips(TestMipCount)
				.SetFormat(Format)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy);
			FTextureRHIRef Texture = RHICreateTexture(Desc);
			if (!Texture)
			{
				return nullptr;
			}

			for (uint32 MipIndex = 0; MipIndex < TestMipCount; ++MipIndex)
			{
				const uint32 Size = std::max(1u, 4u >> MipIndex);
				const Durin::FByteBuffer Pixels = MakeSolidMip(Size, Colors[MipIndex]);
				RHICmdList.UpdateTexture2D(Texture,
					MipIndex,
					0,
					FUpdateTextureRegion2D(0, 0, 0, 0, Size, Size),
					Size * 4,
					Pixels
				);
			}
			RHICmdList.Transition({Texture, Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			return Texture;
		}

#if DURIN_WITH_EDITOR
		auto BuildSolidCompressedMipChain(
			ETextureUsage Usage,
			bool bSrgb,
			bool bHasTransparency,
			const std::array<std::array<uint8, 4>, TestMipCount>& Colors
		) -> FTexturePlatformData
		{
			FTexturePlatformData Combined;
			for (uint32 MipIndex = 0; MipIndex < TestMipCount; ++MipIndex)
			{
				const uint32 Size = std::max(1u, 4u >> MipIndex);
				auto ImageResult1 = Image::FImage::TryCreate({.Width = Size, .Height = Size,
					.Format = Image::ERawImageFormat::RGBA8}, MakeSolidMip(Size, Colors[MipIndex]));
				if (!ImageResult1) return {};
				auto Source = std::move(*ImageResult1);

				auto BuildResult = TextureMipBuilder::BuildTextureMips({.SourceMips = std::span(&Source, 1),
					.Settings = {.Usage = Usage, .bSRGB = bSrgb},
					.PixelFormat = TextureMipBuilder::SelectPixelFormat(Durin::GetHostCookPlatform(), Usage, bSrgb, bHasTransparency)});
				if (!BuildResult)
				{
					ADD_FAILURE() << BuildResult.error();
					return {};
				}
				const auto& Built = BuildResult->PlatformData;
				if (MipIndex == 0)
				{
					Combined.PixelFormat = Built.PixelFormat;
				}
				if (Built.PixelFormat != Combined.PixelFormat || Built.Mips.empty())
				{
					ADD_FAILURE() << "Compressed mip build returned an inconsistent format or no mip data.";
					return {};
				}
				Combined.Mips.push_back(Built.Mips.front());
			}
			return Combined;
		}

		auto CreateAndUploadPlatformTexture(
			FRHICommandListImmediate& RHICmdList,
			const FTexturePlatformData& PlatformData
		) -> FTextureRHIRef
		{
			if (!PlatformData.IsValid())
			{
				return nullptr;
			}
			const FTexture2DMipData& BaseMip = PlatformData.Mips.front();
			const FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D("VulkanCompressedSamplingTest")
				.SetExtent(FIntPoint(BaseMip.Width, BaseMip.Height))
				.SetNumMips(static_cast<uint32>(PlatformData.Mips.size()))
				.SetFormat(PlatformData.PixelFormat)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy);
			FTextureRHIRef Texture = RHICreateTexture(Desc);
			for (uint32 MipIndex = 0; Texture && MipIndex < PlatformData.Mips.size(); ++MipIndex)
			{
				const FTexture2DMipData& Mip = PlatformData.Mips[MipIndex];
				RHICmdList.UpdateTexture2D(Texture,
					MipIndex,
					0,
					FUpdateTextureRegion2D(0, 0, 0, 0, Mip.Width, Mip.Height),
					Mip.RowPitch,
					Mip.Pixels
				);
			}
			RHICmdList.Transition({Texture, Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			return Texture;
		}
#endif

		auto ExpectColorNear(
			const FFloat4& Actual,
			const std::array<uint8, 4>& Encoded,
			bool bSrgb,
			float Tolerance = 0.002f,
			bool bForceOpaqueAlpha = false
		) -> void
		{
			const auto Decode = [bSrgb](uint8 Value, bool bAlpha) {
				const float Normalized = static_cast<float>(Value) / 255.0f;
				return bSrgb && !bAlpha ? SrgbToLinear(Normalized) : Normalized;
			};
			EXPECT_NEAR(Actual.X, Decode(Encoded[0], false), Tolerance);
			EXPECT_NEAR(Actual.Y, Decode(Encoded[1], false), Tolerance);
			EXPECT_NEAR(Actual.Z, Decode(Encoded[2], false), Tolerance);
			EXPECT_NEAR(Actual.W, bForceOpaqueAlpha ? 1.0f : Decode(Encoded[3], true), Tolerance);
		}
	}

	using FVulkanInlineTextureSamplingTests = VulkanRHI::TVulkanRHITest<ERHIExecutionMode::Inline>;
	using VulkanRHI::FVulkanValidationTests;

	TEST_F(FVulkanInlineTextureSamplingTests,
		InlineNativeComputeUploadsAndSamplesEveryMipWithKnownColorSpaceValues)
	{
#if !DURIN_WITH_EDITOR
		GTEST_SKIP() << "Offline texture compression is an editor-only capability.";
#else
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			ASSERT_NE(GDynamicRHI, nullptr);
			auto* VulkanRHI = Durin::GetDynamicRHI<VulkanRHI::IVulkanDynamicRHI>();
			const VkDevice Device = VulkanRHI->RHIGetVkDevice();
			const VkPhysicalDevice PhysicalDevice = VulkanRHI->RHIGetVkPhysicalDevice();
			ASSERT_NE(Device, VK_NULL_HANDLE);
			ASSERT_NE(PhysicalDevice, VK_NULL_HANDLE);

			FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
			RHICmdList.GetExecutor().SubmitBeginFrame();
			RHICmdList.SwitchPipeline(ERHIPipeline::Graphics);

			const std::array<std::array<uint8, 4>, TestMipCount> Colors{{
				{128, 64, 32, 255},
				{64, 128, 192, 224},
				{255, 128, 0, 160}
			}};
			FTextureRHIRef LinearTexture = CreateAndUploadTexture(RHICmdList, EPixelFormat::RGBA8_UNORM, Colors);
			FTextureRHIRef SrgbTexture = CreateAndUploadTexture(RHICmdList, EPixelFormat::SRGBA8_UNORM, Colors);
			FTextureRHIRef Bc1Texture = CreateAndUploadPlatformTexture(
				RHICmdList, BuildSolidCompressedMipChain(ETextureUsage::Color, true, false, Colors));
			FTextureRHIRef Bc3Texture = CreateAndUploadPlatformTexture(
				RHICmdList, BuildSolidCompressedMipChain(ETextureUsage::Color, true, true, Colors));
			FTextureRHIRef Bc5Texture = CreateAndUploadPlatformTexture(
				RHICmdList, BuildSolidCompressedMipChain(ETextureUsage::Normal, false, false, Colors));
			FTextureRHIRef Bc7Texture = CreateAndUploadPlatformTexture(
				RHICmdList, BuildSolidCompressedMipChain(ETextureUsage::DataMask, false, false, Colors));
			constexpr std::array<uint16, 3> HalfValues{0xbc00, 0x3800, 0x4400};
			constexpr std::array<float, 3> ExpectedHalf{-1.0f, 0.5f, 4.0f};
			std::array<FTextureRHIRef, 5> Typed;
			uint32 Slot = 0;
			for (auto Format : {Image::ERawImageFormat::G8, Image::ERawImageFormat::G16, Image::ERawImageFormat::RG8,
				Image::ERawImageFormat::R16F, Image::ERawImageFormat::RGBA16F})
			{
				std::vector<Image::FImage> Chain;
				for (uint32 Index = 0; Index < TestMipCount; ++Index)
				{
					const uint32 Size = 4u >> Index;
					const uint16 Scalar = uint16(1001 + 8000 * Index);
					FByteBuffer Bytes;
					for (uint32 Pixel = 0; Pixel < Size * Size; ++Pixel)
					{
						if (Slot == 0 || Slot == 2)
						{
							Bytes.push_back(std::byte{Colors[Index][0]});
							if (Slot == 2) Bytes.push_back(std::byte{Colors[Index][1]});
						}
						else
						{
							for (uint32 Channel = 0; Channel < (Slot == 4 ? 4u : 1u); ++Channel)
							{
								const auto Value = Slot == 1 ? Scalar : HalfValues[Index];
								Bytes.push_back(static_cast<std::byte>(Value & 255));
								Bytes.push_back(static_cast<std::byte>(Value >> 8));
							}
						}
					}
					auto Level = Image::FImage::TryCreate({.Width = Size, .Height = Size, .Format = Format,
						.GammaSpace = Image::EImageGammaSpace::Linear}, std::move(Bytes));
					ASSERT_TRUE(Level);
					Chain.push_back(std::move(*Level));
				}
				auto Product = BuildTexture2D({.SourceMips = Chain, .Settings = {.Usage = ETextureUsage::DataMask}});
				ASSERT_TRUE(Product) << Product.error();
				Typed[Slot] = CreateAndUploadPlatformTexture(RHICmdList, *Product);
				ASSERT_TRUE(Typed[Slot]);
				++Slot;
			}
			ASSERT_TRUE(LinearTexture);
			ASSERT_TRUE(SrgbTexture);
			ASSERT_TRUE(Bc1Texture);
			ASSERT_TRUE(Bc3Texture);
			ASSERT_TRUE(Bc5Texture);
			ASSERT_TRUE(Bc7Texture);

			const std::filesystem::path ShaderPath =
				std::filesystem::path(DURIN_TEST_DATA_DIR) / "VulkanTextureSampling.slang";
			FShaderCompileOptions CompileOptions(VulkanShaderTarget);
			CompileOptions.EntryPoints = {"computeMain"};
			CompileOptions.Frequencies = {EShaderFrequency::Compute};
			FSlangShaderCompiler Compiler;
			const FShaderCompilerOutput CompileOutput = Compiler.Compile(ShaderPath.string(), CompileOptions);
			ASSERT_TRUE(CompileOutput) << FormatShaderCompilerErrors(CompileOutput.Errors);
			ASSERT_EQ(CompileOutput.CompiledShaders.size(), 1u);
			const FShaderCode& CompiledShader = CompileOutput.CompiledShaders[0];

			const VkDeviceSize ResultBytes = sizeof(FFloat4) * ResultCount;
			FVulkanBufferAllocation Readback = CreateReadbackBuffer(Device, PhysicalDevice, ResultBytes);
			ASSERT_NE(Readback.Buffer, VK_NULL_HANDLE);
			ASSERT_NE(Readback.MappedData, nullptr);

			std::array<VkDescriptorSetLayoutBinding, TestTextureCount + 2> LayoutBindings{};
			for (uint32 I = 0; I < TestTextureCount; ++I)
				LayoutBindings[I] = {I, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
			LayoutBindings[TestTextureCount] = {TestTextureCount, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
			LayoutBindings[TestTextureCount + 1] = {TestTextureCount + 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
			const VkDescriptorSetLayoutCreateInfo LayoutInfo{
				.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
				.bindingCount = static_cast<uint32>(LayoutBindings.size()),
				.pBindings = LayoutBindings.data()
			};
			VkDescriptorSetLayout DescriptorSetLayout = VK_NULL_HANDLE;
			ASSERT_EQ(vkCreateDescriptorSetLayout(Device, &LayoutInfo, nullptr, &DescriptorSetLayout), VK_SUCCESS);

			const VkPipelineLayoutCreateInfo PipelineLayoutInfo{
				.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
				.setLayoutCount = 1,
				.pSetLayouts = &DescriptorSetLayout
			};
			VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
			ASSERT_EQ(vkCreatePipelineLayout(Device, &PipelineLayoutInfo, nullptr, &PipelineLayout), VK_SUCCESS);

			const VkShaderModuleCreateInfo ShaderInfo{
				.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
				.codeSize = CompiledShader.GetCode().size(),
				.pCode = reinterpret_cast<const uint32*>(CompiledShader.GetCode().data())
			};
			VkShaderModule ShaderModule = VK_NULL_HANDLE;
			ASSERT_EQ(vkCreateShaderModule(Device, &ShaderInfo, nullptr, &ShaderModule), VK_SUCCESS);
			const VkPipelineShaderStageCreateInfo StageInfo{
				.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
				.stage = VK_SHADER_STAGE_COMPUTE_BIT,
				.module = ShaderModule,
				.pName = CompiledShader->BinaryEntryPoint.c_str()
			};
			const VkComputePipelineCreateInfo PipelineInfo{
				.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
				.stage = StageInfo,
				.layout = PipelineLayout
			};
			VkPipeline Pipeline = VK_NULL_HANDLE;
			ASSERT_EQ(vkCreateComputePipelines(Device, VK_NULL_HANDLE, 1, &PipelineInfo, nullptr, &Pipeline), VK_SUCCESS);

			const std::array<VkDescriptorPoolSize, 3> PoolSizes{{
				{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, TestTextureCount},
				{VK_DESCRIPTOR_TYPE_SAMPLER, 1},
				{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}
			}};
			const VkDescriptorPoolCreateInfo PoolInfo{
				.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
				.maxSets = 1,
				.poolSizeCount = static_cast<uint32>(PoolSizes.size()),
				.pPoolSizes = PoolSizes.data()
			};
			VkDescriptorPool DescriptorPool = VK_NULL_HANDLE;
			ASSERT_EQ(vkCreateDescriptorPool(Device, &PoolInfo, nullptr, &DescriptorPool), VK_SUCCESS);
			const VkDescriptorSetAllocateInfo SetAllocateInfo{
				.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
				.descriptorPool = DescriptorPool,
				.descriptorSetCount = 1,
				.pSetLayouts = &DescriptorSetLayout
			};
			VkDescriptorSet DescriptorSet = VK_NULL_HANDLE;
			ASSERT_EQ(vkAllocateDescriptorSets(Device, &SetAllocateInfo, &DescriptorSet), VK_SUCCESS);

			const VkSamplerCreateInfo SamplerInfo{
				.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
				.magFilter = VK_FILTER_NEAREST,
				.minFilter = VK_FILTER_NEAREST,
				.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
				.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
				.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
				.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
				.maxLod = static_cast<float>(TestMipCount - 1)
			};
			VkSampler Sampler = VK_NULL_HANDLE;
			ASSERT_EQ(vkCreateSampler(Device, &SamplerInfo, nullptr, &Sampler), VK_SUCCESS);

			const std::array<FRHITexture*, TestTextureCount> Textures{
				LinearTexture.GetReference(), SrgbTexture.GetReference(), Bc1Texture.GetReference(),
				Bc3Texture.GetReference(), Bc5Texture.GetReference(), Bc7Texture.GetReference(),
				Typed[0].GetReference(), Typed[1].GetReference(), Typed[2].GetReference(),
				Typed[3].GetReference(), Typed[4].GetReference()};
			std::array<FShaderResourceViewRHIRef, TestTextureCount> TextureViews;
			std::array<VkDescriptorImageInfo, TestTextureCount> ImageInfos{};
			for (uint32 TextureIndex = 0; TextureIndex < TestTextureCount; ++TextureIndex)
			{
				TextureViews[TextureIndex] = RHICmdList.CreateShaderResourceView(Textures[TextureIndex], FRHIViewDesc::CreateTextureSRV());
				ASSERT_TRUE(TextureViews[TextureIndex]);
				ImageInfos[TextureIndex] = {VK_NULL_HANDLE,
					static_cast<VulkanRHI::TVulkanShaderView<FRHIShaderResourceView>*>(TextureViews[TextureIndex].GetReference())->GetHandle(),
					VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
			}
			const VkDescriptorImageInfo SamplerDescriptorInfo{.sampler = Sampler};
			const VkDescriptorBufferInfo BufferInfo{Readback.Buffer, 0, ResultBytes};
			std::array<VkWriteDescriptorSet, TestTextureCount + 2> Writes{};
			for (uint32 TextureIndex = 0; TextureIndex < TestTextureCount; ++TextureIndex)
			{
				Writes[TextureIndex] = {
					VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, DescriptorSet, TextureIndex, 0, 1,
					VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ImageInfos[TextureIndex]
				};
			}
			Writes[TestTextureCount] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, DescriptorSet, TestTextureCount, 0, 1,
				VK_DESCRIPTOR_TYPE_SAMPLER, &SamplerDescriptorInfo};
			Writes[TestTextureCount + 1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, DescriptorSet, TestTextureCount + 1, 0, 1,
				VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &BufferInfo};
			vkUpdateDescriptorSets(Device, static_cast<uint32>(Writes.size()), Writes.data(), 0, nullptr);

			// This native-only fixture remains as sampled-format conformance coverage;
			// public compute PSO, dispatch, storage, and readback acceptance is owned by
			// PublicComputePipelineWritesBufferAndImageInlineAndThreaded below.
			VulkanRHI->RHIExecuteCommandBufferForBackendIntegration(
				[Pipeline, PipelineLayout, DescriptorSet](vk::CommandBuffer CommandBuffer) {
					const VkCommandBuffer RawCommandBuffer = CommandBuffer;
					vkCmdBindPipeline(RawCommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Pipeline);
					vkCmdBindDescriptorSets(RawCommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, PipelineLayout, 0, 1, &DescriptorSet, 0, nullptr);
					vkCmdDispatch(RawCommandBuffer, 1, 1, 1);
					const VkMemoryBarrier HostBarrier{
						.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
						.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
						.dstAccessMask = VK_ACCESS_HOST_READ_BIT
					};
					vkCmdPipelineBarrier(
						RawCommandBuffer,
						VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
						VK_PIPELINE_STAGE_HOST_BIT,
						0,
						1,
						&HostBarrier,
						0,
						nullptr,
						0,
						nullptr);
				});

			RHICmdList.GetExecutor().SubmitEndFrame();
			GDynamicRHI->RHIBlockUntilGPUIdle();

			const auto Results = std::span(static_cast<const FFloat4*>(Readback.MappedData), ResultCount);
			for (uint32 MipIndex = 0; MipIndex < TestMipCount; ++MipIndex)
			{
				ExpectColorNear(Results[MipIndex], Colors[MipIndex], false);
				ExpectColorNear(Results[TestMipCount + MipIndex], Colors[MipIndex], true);
				ExpectColorNear(Results[TestMipCount * 2 + MipIndex], Colors[MipIndex], true, 0.01f, true);
				ExpectColorNear(Results[TestMipCount * 3 + MipIndex], Colors[MipIndex], true, 0.01f);
				EXPECT_NEAR(Results[TestMipCount * 4 + MipIndex].X, static_cast<float>(Colors[MipIndex][0]) / 255.0f, 0.03f);
				EXPECT_NEAR(Results[TestMipCount * 4 + MipIndex].Y, static_cast<float>(Colors[MipIndex][1]) / 255.0f, 0.03f);
				ExpectColorNear(Results[TestMipCount * 5 + MipIndex], Colors[MipIndex], false, 0.01f);
				const auto Sample = [&](uint32 I) { return Results[TestMipCount * I + MipIndex]; };
				EXPECT_NEAR(Sample(6).X, Colors[MipIndex][0] / 255.0f, 0.00001f);
				EXPECT_NEAR(Sample(7).X, (1001 + 8000 * MipIndex) / 65535.0f, 0.00001f);
				EXPECT_NEAR(Sample(8).X, Colors[MipIndex][0] / 255.0f, 0.00001f);
				EXPECT_NEAR(Sample(8).Y, Colors[MipIndex][1] / 255.0f, 0.00001f);
				EXPECT_FLOAT_EQ(Sample(9).X, ExpectedHalf[MipIndex]);
				EXPECT_FLOAT_EQ(Sample(10).X, ExpectedHalf[MipIndex]);
				EXPECT_FLOAT_EQ(Sample(10).W, ExpectedHalf[MipIndex]);
			}

			vkDestroySampler(Device, Sampler, nullptr);
			vkDestroyDescriptorPool(Device, DescriptorPool, nullptr);
			vkDestroyPipeline(Device, Pipeline, nullptr);
			vkDestroyShaderModule(Device, ShaderModule, nullptr);
			vkDestroyPipelineLayout(Device, PipelineLayout, nullptr);
			vkDestroyDescriptorSetLayout(Device, DescriptorSetLayout, nullptr);
			vkUnmapMemory(Device, Readback.Memory);
			vkDestroyBuffer(Device, Readback.Buffer, nullptr);
			vkFreeMemory(Device, Readback.Memory, nullptr);
			TextureViews = {};
			LinearTexture = nullptr;
			SrgbTexture = nullptr;
			Bc1Texture = nullptr;
			Bc3Texture = nullptr;
			Bc5Texture = nullptr;
			Bc7Texture = nullptr;
			Typed = {};
			RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			RHICmdList.SwitchPipeline(ERHIPipeline::None);
		});
#endif
	}

	TEST(FVulkanUniformOverflowTests, ThreadedUniformOverflowAllocatesWithoutSynchronousReplay)
	{
		// The allocation counts below require empty upload and readback arenas.
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		VulkanRHI::ResetVulkanMemoryBaselineStatistics();
		ASSERT_NE(GRHIThread, nullptr);
		if (!GIsGameThreadIdInitialized)
		{
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			GIsGameThreadIdInitialized = true;
		}
		Durin::Testing::FScopedRenderingThread RenderingThreadScope;
		const uint64 InitialFrameNumber =
			GCommandListExecutor.GetFrameNumber();
		auto BeginFrame = []() {
			ENQUEUE_RENDER_COMMAND(BeginThreadedVulkanTestFrame)(
				[](FRHICommandListImmediate& CommandList) {
					CommandList.SwitchPipeline(ERHIPipeline::Graphics);
					CommandList.GetExecutor().SubmitBeginFrame();
				});
			FlushRenderingCommands();
		};
		auto EndFrame = []() {
			ENQUEUE_RENDER_COMMAND(EndThreadedVulkanTestFrame)(
				[](FRHICommandListImmediate& CommandList) {
					CommandList.GetExecutor().SubmitEndFrame();
					CommandList.ImmediateFlush(
						EImmediateFlushType::FlushRHIThread);
				});
			FlushRenderingCommands();
		};
		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
		BeginFrame();

		const FRHIBufferCreateDesc BufferDesc = FRHIBufferCreateDesc::Create(
			"ThreadedCreationBuffer", 256, 16,
			EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static);
		FBufferRHIRef Buffer = GDynamicRHI->RHICreateBuffer(RHICmdList, BufferDesc);
		EXPECT_TRUE(Buffer);
		auto* LockedBuffer = static_cast<uint8*>(GDynamicRHI->RHILockBuffer(
			RHICmdList, Buffer.GetReference(), 32, 16,
			EResourceLockMode::WriteOnly));
		ASSERT_NE(LockedBuffer, nullptr);
		std::fill_n(LockedBuffer, 16, 0x3c);
		GDynamicRHI->RHIUnlockBuffer(RHICmdList, Buffer.GetReference());

		FRHITextureCreateDesc TextureDesc = FRHITextureCreateDesc::Create2D(
			"ThreadedCreationTexture", 4, 4, EPixelFormat::RGBA8_UNORM);
		TextureDesc.Flags = ETextureCreateFlags::ShaderResource
			| ETextureCreateFlags::CPUReadback;
		FTextureRHIRef Texture = GDynamicRHI->RHICreateTexture(RHICmdList, TextureDesc);
		EXPECT_TRUE(Texture);
		std::array<uint8, 4 * 4 * 4> TextureBytes{};
		for (uint32 Index = 0; Index < TextureBytes.size(); ++Index)
		{
			TextureBytes[Index] = static_cast<uint8>(Index);
		}
		const FUpdateTextureRegion2D UpdateRegion(0, 0, 0, 0, 4, 4);
		RHICmdList.UpdateTexture2D(Texture.GetReference(), 0, 0, UpdateRegion,
			4 * 4, std::as_bytes(std::span{TextureBytes}));
		RHICmdList.Transition({Texture.GetReference(), {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
			Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
		Durin::FByteBuffer ReadbackBytes;
		EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(
			RHICmdList, Texture.GetReference(), 0, 0, ReadbackBytes));
		const Durin::FByteView ExpectedTextureBytes =
			std::as_bytes(std::span{TextureBytes});
		EXPECT_EQ(ReadbackBytes, Durin::FByteBuffer(
			ExpectedTextureBytes.begin(), ExpectedTextureBytes.end()));

		FRHISamplerDesc SamplerDesc;
		TRefCountPtr<FRHISampler> Sampler = GDynamicRHI->RHICreateSampler(SamplerDesc);
		EXPECT_TRUE(Sampler);

		const uint64 SynchronousOperationsBeforeUniforms =
			GCommandListExecutor.GetStats().SynchronousOperationCount;
		const auto BeforeUniforms = GetBufferUploadStats().BackingLiveBytes;
		const std::array<uint8, 256> SmallUniformData{};
		const FRHIUniformBufferRange SmallUniformRange =
			RHICmdList.CreateUniformBufferRange(
				SmallUniformData.data(),
				static_cast<uint32>(SmallUniformData.size()));
		EXPECT_NE(SmallUniformRange.Buffer, nullptr);
		EXPECT_EQ(SmallUniformRange.Offset, 0u);
		EXPECT_EQ(GCommandListExecutor.GetStats().SynchronousOperationCount,
			SynchronousOperationsBeforeUniforms);

		Durin::FByteBuffer OversizedUniformData(
			4 * 1024 * 1024 + 256, std::byte{0x5a});
		const FRHIUniformBufferRange UniformRange =
			RHICmdList.CreateUniformBufferRange(
				OversizedUniformData.data(),
				static_cast<uint32>(OversizedUniformData.size()));
		EXPECT_NE(UniformRange.Buffer, nullptr);
		EXPECT_EQ(UniformRange.Offset, 0u);
		EXPECT_EQ(UniformRange.Size, OversizedUniformData.size());
		EXPECT_GE(GetBufferUploadStats().BackingLiveBytes,
			BeforeUniforms + SmallUniformData.size() + OversizedUniformData.size());
		EXPECT_EQ(GCommandListExecutor.GetStats().SynchronousOperationCount,
			SynchronousOperationsBeforeUniforms);

		GDynamicRHI->RHIBlockUntilGPUIdle();
		EndFrame();
		EXPECT_EQ(
			GCommandListExecutor.GetFrameNumber(), InitialFrameNumber + 1);

		BeginFrame();
		const FRHIUniformBufferRange SecondSlotUniformRange =
			RHICmdList.CreateUniformBufferRange(
				SmallUniformData.data(),
				static_cast<uint32>(SmallUniformData.size()));
		EXPECT_EQ(SecondSlotUniformRange.Buffer->GetResourceType(), ERHIResourceType::UniformBuffer);
		EXPECT_EQ(SecondSlotUniformRange.Offset, 0u);
		EndFrame();
		EXPECT_EQ(
			GCommandListExecutor.GetFrameNumber(), InitialFrameNumber + 2);

		BeginFrame();
		const FRHIUniformBufferRange ReusedFirstSlotUniformRange =
			RHICmdList.CreateUniformBufferRange(
				SmallUniformData.data(),
				static_cast<uint32>(SmallUniformData.size()));
		EXPECT_EQ(ReusedFirstSlotUniformRange.Buffer->GetResourceType(), ERHIResourceType::UniformBuffer);
		EXPECT_EQ(ReusedFirstSlotUniformRange.Offset, 0u);
		EndFrame();
		EXPECT_EQ(
			GCommandListExecutor.GetFrameNumber(), InitialFrameNumber + 3);

		constexpr uint32 ChurnFrameCount = 16;
		bool bChurnSucceeded = true;
		for (uint32 FrameIndex = 0; FrameIndex < ChurnFrameCount; ++FrameIndex)
		{
			ENQUEUE_RENDER_COMMAND(ThreadedVulkanResourceChurn)(
				[FrameIndex, &bChurnSucceeded](FRHICommandListImmediate& CommandList) {
					CommandList.GetExecutor().SubmitBeginFrame();

					const FRHIBufferCreateDesc ChurnBufferDesc =
						FRHIBufferCreateDesc::Create(
							"ThreadedChurnBuffer", 256, 16,
							EBufferUsageFlags::VertexBuffer
								| EBufferUsageFlags::Static);
					FBufferRHIRef ChurnBuffer = GDynamicRHI->RHICreateBuffer(
						CommandList, ChurnBufferDesc);

					FRHITextureCreateDesc ChurnTextureDesc =
						FRHITextureCreateDesc::Create2D(
							"ThreadedChurnTexture", 4, 4,
							EPixelFormat::RGBA8_UNORM);
					ChurnTextureDesc.Flags = ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::CPUReadback;
					FTextureRHIRef ChurnTexture = GDynamicRHI->RHICreateTexture(
						CommandList, ChurnTextureDesc);
					std::array<uint8, 4 * 4 * 4> ChurnBytes{};
					for (uint32 ByteIndex = 0; ByteIndex < ChurnBytes.size(); ++ByteIndex)
					{
						ChurnBytes[ByteIndex] = static_cast<uint8>(
							FrameIndex + ByteIndex);
					}
					const FUpdateTextureRegion2D ChurnRegion(0, 0, 0, 0, 4, 4);
					if (ChurnBuffer && ChurnTexture)
					{
						CommandList.UpdateTexture2D(ChurnTexture.GetReference(), 0, 0,
							ChurnRegion, 4 * 4, std::as_bytes(std::span{ChurnBytes}));
						CommandList.Transition({ChurnTexture.GetReference(), {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
							Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
						Durin::FByteBuffer ChurnReadback;
						bChurnSucceeded = bChurnSucceeded
							&& GDynamicRHI->RHIReadTexture2D(
								CommandList, ChurnTexture.GetReference(), 0, 0,
								ChurnReadback)
							&& ChurnReadback == [&] {
								const auto Bytes = std::as_bytes(std::span{ChurnBytes});
								return Durin::FByteBuffer(Bytes.begin(), Bytes.end());
							}();
					}
					else
					{
						bChurnSucceeded = false;
					}

					CommandList.GetExecutor().SubmitEndFrame();
					ChurnBuffer = nullptr;
					ChurnTexture = nullptr;
					CommandList.ImmediateFlush(
						EImmediateFlushType::FlushRHIThreadFlushResources);
				});
		}
		FlushRenderingCommands();
		EXPECT_TRUE(bChurnSucceeded);
		EXPECT_EQ(GCommandListExecutor.GetFrameNumber(),
			InitialFrameNumber + 3 + ChurnFrameCount);
		Buffer = nullptr;
		Texture = nullptr;
		Sampler = nullptr;
		RHICmdList.ImmediateFlush(
			EImmediateFlushType::FlushRHIThreadFlushResources);
		FRHIDiagnosticSnapshot ChurnSnapshot;
		GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
			ChurnSnapshot = GDynamicRHI->RHIGetDiagnosticSnapshot();
		});
		EXPECT_EQ(ChurnSnapshot.Executor.PendingBatchCount, 0u);
		EXPECT_LE(ChurnSnapshot.Memory.RetirementPendingCount, 64u);
		EXPECT_LE(ChurnSnapshot.Memory.RetirementPendingCount,
			ChurnSnapshot.Memory.RetirementHighWater);
		EXPECT_GE(ChurnSnapshot.Memory.UploadOperationCount, 18u);
		EXPECT_GE(ChurnSnapshot.Memory.ReadbackOperationCount, 17u);
		EXPECT_LE(ChurnSnapshot.Timing.LiveIntervals,
			ChurnSnapshot.Timing.IntervalCapacity);
		for (const FRHIMemoryClassStatistics& Class :
			ChurnSnapshot.Memory.Classes)
		{
			if (Class.ArenaCapacityBytes != 0)
				EXPECT_LE(Class.ArenaLiveBytes, Class.ArenaCapacityBytes);
		}

		const VulkanRHI::FVulkanMemoryBaselineStatistics Baseline =
			VulkanRHI::GetVulkanMemoryBaselineStatistics();
		const auto ClassStats = [&Baseline](
			VulkanRHI::EVulkanAllocationClassCandidate Candidate)
			-> const VulkanRHI::FVulkanAllocationCandidateStatistics& {
			return Baseline.AllocationClasses[static_cast<uint32>(Candidate)];
		};
		EXPECT_GE(Baseline.UploadOperationCount, 18u);
		EXPECT_GE(Baseline.UploadBytes, 16u + 17u * 64u);
		EXPECT_GE(Baseline.ReadbackOperationCount, 17u);
		EXPECT_GE(Baseline.ReadbackBytes, 17u * 64u);
		EXPECT_GT(ClassStats(
			VulkanRHI::EVulkanAllocationClassCandidate::DeviceLocal)
			.AllocationCount, 0u);
		EXPECT_EQ(ClassStats(
			VulkanRHI::EVulkanAllocationClassCandidate::TransferUpload)
			.AllocationCount, 1u);
		EXPECT_EQ(ClassStats(
			VulkanRHI::EVulkanAllocationClassCandidate::TransferReadback)
			.AllocationCount, 1u);
		EXPECT_EQ(ClassStats(
			VulkanRHI::EVulkanAllocationClassCandidate::TransferUpload)
			.ArenaCapacityBytes, 8ull * 1024 * 1024);
		EXPECT_EQ(ClassStats(
			VulkanRHI::EVulkanAllocationClassCandidate::TransferReadback)
			.ArenaCapacityBytes, 4ull * 1024 * 1024);
		EXPECT_GE(ClassStats(
			VulkanRHI::EVulkanAllocationClassCandidate::TransferUpload)
			.ArenaReuseCount, 17u);
		EXPECT_GE(ClassStats(
			VulkanRHI::EVulkanAllocationClassCandidate::TransferReadback)
			.ArenaReuseCount, 16u);
		EXPECT_GT(Baseline.DeferredDeleteHighWater, 0u);
		EXPECT_GT(Baseline.HeapCount, 0u);
		for (uint32 HeapIndex = 0; HeapIndex < Baseline.HeapCount; ++HeapIndex)
		{
			EXPECT_GT(Baseline.HeapBudgetBytes[HeapIndex], 0u);
		}
	}

	using FVulkanThreadedTextureSamplingTests = VulkanRHI::TVulkanRHITest<ERHIExecutionMode::Threaded>;

	TEST_F(FVulkanInlineTextureSamplingTests, CreatesExactCountedBufferAndTextureViews)
	{
		VulkanRHI::RunVulkanTestFrame([&] {
			FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
			FBufferRHIRef Buffer = GDynamicRHI->RHICreateBuffer(RHICmdList,
				FRHIBufferCreateDesc::Create("FormattedView", 64, 0,
					EBufferUsageFlags::FormattedBuffer));
			ASSERT_TRUE(Buffer);
			auto BufferView = RHICmdList.CreateShaderResourceView(Buffer,
				FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed)
					.SetFormat(EPixelFormat::R32_FLOAT).SetNumElements(4));
			ASSERT_TRUE(BufferView);
			EXPECT_TRUE(static_cast<VulkanRHI::TVulkanShaderView<FRHIShaderResourceView>*>(
				BufferView.GetReference())->GetBufferView().Handle);

			FTextureRHIRef Cube = GDynamicRHI->RHICreateTexture(RHICmdList,
				FRHITextureCreateDesc::CreateCube("FaceView")
					.SetExtent(16)
					.SetFormat(EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource));
			ASSERT_TRUE(Cube);
			FRHITextureViewDesc FaceDesc = MakeDefaultTextureViewDesc(
				*Cube, ERHITextureViewUsage::Sampled);
			FaceDesc.Dimension = ERHITextureViewDimension::Texture2D;
			FaceDesc.Range.FirstArrayLayer = 3;
			FaceDesc.Range.NumArrayLayers = 1;
			auto FaceView = RHICmdList.CreateShaderResourceView(Cube, FRHIViewDesc::CreateTextureSRV()
				.SetDimension(ERHITextureViewDimension::Texture2D).SetArrayRange(3, 1));
			ASSERT_TRUE(FaceView);
			EXPECT_EQ(FaceView->GetDesc().Texture, FaceDesc);
			EXPECT_TRUE(static_cast<VulkanRHI::TVulkanShaderView<FRHIShaderResourceView>*>(
				FaceView.GetReference())->GetHandle());
		});
	}

	TEST_F(FVulkanInlineTextureSamplingTests, ReusesAutomaticViewsWithoutRepeatedSynchronousCreation)
	{
		VulkanRHI::RunVulkanTestFrame([&] {
			FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
			FTextureRHIRef Texture = GDynamicRHI->RHICreateTexture(
				RHICmdList,
				FRHITextureCreateDesc::Create2D(
					"AutomaticViewReuse", 16, 16, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::RenderTargetable));
			ASSERT_TRUE(Texture);
			const auto SampledDesc = FRHIViewDesc::CreateTextureSRV();

			const uint64 Before = GCommandListExecutor.GetStats().SynchronousOperationCount;
			FRHITextureViewCache TextureViews;
			auto First = TextureViews.GetOrCreateShaderView(RHICmdList,
				Texture, SampledDesc);
			auto Second = TextureViews.GetOrCreateShaderView(RHICmdList,
				Texture, SampledDesc);
			ASSERT_TRUE(First);
			EXPECT_EQ(Second.GetReference(), First.GetReference());
			{
				FRHITextureViewCache OtherOwner;
				auto OtherView = OtherOwner.GetOrCreateShaderView(RHICmdList, Texture, SampledDesc);
				EXPECT_NE(OtherView.GetReference(), First.GetReference());
			}
			EXPECT_EQ(GCommandListExecutor.GetStats().SynchronousOperationCount,
				Before);

			auto ExplicitFirst = RHICmdList.CreateShaderResourceView(Texture, SampledDesc);
			auto ExplicitSecond = RHICmdList.CreateShaderResourceView(Texture, SampledDesc);
			ASSERT_TRUE(ExplicitFirst);
			ASSERT_TRUE(ExplicitSecond);
			EXPECT_NE(ExplicitFirst.GetReference(), ExplicitSecond.GetReference());
		});
	}

	TEST_F(FVulkanInlineTextureSamplingTests, ComputePartialRebindRetainsUnchangedExplicitViews)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		const auto Compiled = FSlangShaderCompiler().Compile(
			(std::filesystem::path(DURIN_TEST_DATA_DIR) / "DeferredBufferVersions.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 1u);
		VulkanRHI::RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			const auto& Source = Compiled.CompiledShaders[0];

			FShaderRHIRef Shader = GDynamicRHI->RHICreateShader(Source);
			ASSERT_TRUE(Shader);
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader;
			FComputePipelineStateRHIRef Pipeline = GDynamicRHI->RHICreateComputePipelineState(
				"ComputePartialRebind", Initializer);
			ASSERT_TRUE(Pipeline);
			FBufferRHIRef Uniform = GDynamicRHI->RHICreateBuffer(Commands,
				FRHIBufferCreateDesc::Create("PartialRebindUniform", 16, 0,
					EBufferUsageFlags::UniformBuffer | EBufferUsageFlags::Dynamic));
			FBufferRHIRef Storage = GDynamicRHI->RHICreateBuffer(Commands,
				FRHIBufferCreateDesc::Create("PartialRebindStorage", 16, 16,
					EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource));
			ASSERT_TRUE(Uniform && Storage);
			FUniformBufferViewRHIRef UniformView = GDynamicRHI->RHICreateUniformBufferView(
				Uniform, MakeDefaultBufferViewDesc(*Uniform, ERHIBufferViewType::Uniform));
			auto StorageView = Commands.CreateShaderResourceView(Storage, FRHIViewDesc::CreateBufferSRV());
			ASSERT_TRUE(UniformView && StorageView);
			auto* Vulkan = Durin::GetDynamicRHI<VulkanRHI::FVulkanDynamicRHI>();
			static_cast<VulkanRHI::IVulkanDynamicRHI*>(Vulkan)->RHIExecuteCommandBufferForBackendIntegration([&](vk::CommandBuffer) {
				auto* Context = static_cast<IRHICommandContext*>(VulkanRHI::GetVulkanDeviceForTest(*Vulkan)->GetImmediateContext());
				Context->RHISetComputePipelineState(*Pipeline);
				const std::array Parameters{
					FRHIShaderParameterResource{.Resource = UniformView.GetReference(),
						.BindingIndex = 0, .Type = ERHIBindingType::UniformBuffer},
					FRHIShaderParameterResource{.Resource = StorageView.GetReference(),
						.BindingIndex = 1, .Type = ERHIBindingType::BufferSRV}};
				Context->RHISetShaderParameters(Shader, Parameters);
				auto* RetainedView = StorageView.GetReference();
				StorageView = nullptr;
				ASSERT_EQ(RetainedView->GetRefCount(), 1u);
				// No dispatch/cache or command-storage owner masks the last pending reference.
				Context->RHISetShaderParameters(Shader, std::span(Parameters).first(1));
				EXPECT_EQ(RetainedView->GetRefCount(), 1u);
				Context->RHISetShaderParameters(Shader, std::span(Parameters).last(1));
				EXPECT_EQ(RetainedView->GetRefCount(), 1u);
			});
		});
	}

	TEST(FVulkanTextureSamplingTests, UniformBindingsCaptureVersionsAndStorageUsesExplicitBuffers)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain", "VertexMain", "FragmentMain"};
		Options.Frequencies = {EShaderFrequency::Compute, EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		const auto Compiled = FSlangShaderCompiler().Compile(
			(std::filesystem::path(DURIN_TEST_DATA_DIR) / "DeferredBufferVersions.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 3u);
		auto CheckBinding = [&](bool bCompute, bool bIndirect) {
			auto& Commands = FRHICommandListImmediate::Get();
			std::array<FShaderRHIRef, 3> Shaders;
			for (uint32 Index = 0; Index < Shaders.size(); ++Index)
			{
				const auto& Source = Compiled.CompiledShaders[Index];
				Shaders[Index] = GDynamicRHI->RHICreateShader(Source);
				ASSERT_TRUE(Shaders[Index]);
			}
			const auto Output = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("DeferredOutput", 4, 1, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource
						| (bCompute ? ETextureCreateFlags::Storage : ETextureCreateFlags::RenderTargetable)));
			ASSERT_TRUE(Output);
			FRHIRenderTargetLayout TargetLayout;
			TargetLayout.NumColorRenderTargets = 1;
			auto& Color = TargetLayout.ColorAttachments[0].RenderTarget;
			Color.Format = EPixelFormat::RGBA8_UNORM;
			Color.LoadAction = ERHIRenderTargetLoadAction::Clear;
			Color.StoreAction = ERHIRenderTargetStoreAction::Store;
			FComputePipelineStateRHIRef Compute;
			FGraphicsPipelineStateRHIRef Graphics;
			FVertexDeclarationRHIRef Declaration;
			if (bCompute)
			{
				FComputePipelineStateInitializer Init;
				Init.ComputeShader = Shaders[0];
				Compute = GDynamicRHI->RHICreateComputePipelineState("DeferredCompute", Init);
				ASSERT_TRUE(Compute);
			}
			else
			{
				Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
				FGraphicsPipelineStateInitializer Init;
				Init.BoundShaders = {Shaders[1], Shaders[2]};
				Init.VertexDeclaration = Declaration; Init.RenderTargetLayout = TargetLayout;
				Graphics = GDynamicRHI->RHICreateGraphicsPipelineState("DeferredGraphics", Init);
				ASSERT_TRUE(Graphics);
			}
			std::array<uint32, 4> UniformData{10, 0, 0, 0};
			std::array<uint32, 4> StorageData{0, 30, 50, 0};
			auto Uniform = Commands.CreateUniformBuffer({16},
				ERHIBufferLifetimeUsage::MultiFrame, std::as_bytes(std::span{UniformData}));
			auto StorageDesc = FRHIBufferCreateDesc::Create("StorageOriginal", 16, 16,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::DestinationCopy);
			StorageDesc.InitialData = {StorageData.data(), sizeof(StorageData)};
			auto Storage = GDynamicRHI->RHICreateBuffer(Commands, StorageDesc);
			StorageDesc.DebugName = "StorageReplacement";
			auto Replacement = GDynamicRHI->RHICreateBuffer(Commands, StorageDesc);
			ASSERT_TRUE(Replacement);
			const uint32 Green = 40;
			Commands.WriteBuffer(Replacement, 4, std::as_bytes(std::span{&Green, 1}));
			const auto StorageAccess = bCompute ? ERHIAccess::ComputeShaderRead : ERHIAccess::GraphicsShaderRead;
			Commands.TransitionInternal({Replacement, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			if (bCompute) Commands.Transition(std::array{
				FRHITransitionInfo{Storage, ERHIAccess::GraphicsShaderRead, StorageAccess},
				FRHITransitionInfo{Replacement, ERHIAccess::GraphicsShaderRead, StorageAccess}});
			ASSERT_TRUE(Uniform && Storage);
			auto StorageView = Commands.CreateShaderResourceView(Storage, FRHIViewDesc::CreateBufferSRV());
			EXPECT_TRUE(StorageView);
			EXPECT_TRUE(Commands.CreateShaderResourceView(Storage, FRHIViewDesc::CreateBufferSRV()));
			const std::array Parameters{
				FRHIShaderParameterResource{.Resource = Uniform.GetReference(), .BindingIndex = 0,
					.Type = ERHIBindingType::UniformBuffer, .Size = 16},
				FRHIShaderParameterResource{.Resource = StorageView.GetReference(), .BindingIndex = 1,
					.Type = ERHIBindingType::BufferSRV}};
			FBufferRHIRef Indirect;
			if (bIndirect)
			{
				const std::array<uint32, 4> Arguments{bCompute ? 1u : 3u, 1, bCompute ? 1u : 0u, 0};
				auto Desc = FRHIBufferCreateDesc::Create("IndirectArguments", sizeof(Arguments), 0,
					EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::Static);
				Desc.InitialData = {Arguments.data(), sizeof(Arguments)};
				Indirect = GDynamicRHI->RHICreateBuffer(Commands, Desc);
				ASSERT_TRUE(Indirect);
			}
			const uint64 Before = GCommandListExecutor.GetStats().SynchronousOperationCount;
			if (bCompute)
			{
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.SetComputePipelineState(*Compute);
				Commands.Transition({Output,
					{ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite});
				Commands.SetShaderParameters(Shaders[0], std::array{FRHIShaderParameterResource{
					.Resource = Commands.CreateUnorderedAccessView(Output, FRHIViewDesc::CreateTextureUAV()), .BindingIndex = 2, .Type = ERHIBindingType::StorageImage}});
			}
			else
			{
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout = TargetLayout;
				Pass.ColorRenderTargets[0] = Output;
				Commands.Transition({Pass.ColorRenderTargets[0],
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, FName("DeferredVersions"));
				Commands.SetGraphicsPipelineState(*Graphics);
				Commands.SetViewport(0, 0, 0, 4, 1, 1);
			}
			Commands.SetShaderParameters(Shaders[bCompute ? 0 : 2], Parameters);
			EXPECT_EQ(GCommandListExecutor.GetStats().SynchronousOperationCount, Before);
			for (uint32 Pixel = 0; Pixel < 4; ++Pixel)
			{
				if (Pixel == 1)
				{
					UniformData[0] = 20;
					Commands.UpdateUniformBuffer(Uniform, std::as_bytes(std::span{UniformData}));
				}
				// Uniform updates preserve captured contents; Storage replacement is explicit.
				if (Pixel == 2) Commands.SetShaderParameters(Shaders[bCompute ? 0 : 2],
					std::span(Parameters).first(1));
				if (Pixel == 3)
				{
					auto Updated = Parameters;
					const auto ReplacementView = Commands.CreateShaderResourceView(Replacement, FRHIViewDesc::CreateBufferSRV());
					Updated[1].Resource = ReplacementView;
					Commands.SetShaderParameters(Shaders[bCompute ? 0 : 2], Updated);
				}
				if (bCompute)
				{
					if (Pixel) Commands.Transition({Output,
						ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderReadWrite});
					const std::array<uint32, 4> DispatchData{Pixel};
					const auto Position = Commands.CreateUniformBufferRange(DispatchData.data(), sizeof(DispatchData));
					Commands.SetShaderParameters(Shaders[0], std::array{FRHIShaderParameterResource{
						.Resource = Position.Buffer, .BindingIndex = 3, .Type = ERHIBindingType::UniformBuffer,
						.Offset = Position.Offset, .Size = Position.Size}});
					if (bIndirect) Commands.DispatchIndirect(Indirect, 0);
					else Commands.Dispatch(1, 1, 1);
				}
				else
				{
					Commands.SetScissor(static_cast<float>(Pixel), 0, 1, 1);
					if (bIndirect) Commands.DrawIndirect(Indirect, 0);
					else Commands.Draw({.VertexCount = 3});
				}
			}
			if (!bCompute) Commands.EndRenderPass();
			Uniform = nullptr; Storage = nullptr;
			FByteBuffer Pixels;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Pixels));
			EXPECT_EQ(Pixels, (FByteBuffer{std::byte{10}, std::byte{30}, std::byte{50}, std::byte{255},
				std::byte{10}, std::byte{30}, std::byte{50}, std::byte{255},
				std::byte{20}, std::byte{30}, std::byte{50}, std::byte{255},
				std::byte{20}, std::byte{40}, std::byte{50}, std::byte{255}}));
		};
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode(Mode));
			for (const bool bCompute : {false, true})
			for (const bool bIndirect : {false, true})
			{
				SCOPED_TRACE(std::format("compute={} indirect={}", bCompute, bIndirect));
				VulkanRHI::RunVulkanTestFrame([&] { CheckBinding(bCompute, bIndirect); });
				ASSERT_FALSE(HasFatalFailure());
			}
		}
	}

	static auto ReflectedSlot(const FShaderCompilerOutput& Compiled, size_t Index, std::string_view Name)
	{
		const auto& Bindings = Compiled.CompiledShaders[Index]->Reflection.ResourceBindings;
		const auto It = std::ranges::find(Bindings, Name, &FShaderResourceBinding::Name);
		require(It != Bindings.end() && It->SetIndex == 0);
		return It->BindingIndex;
	}

	TEST_F(FVulkanThreadedTextureSamplingTests, DiscardUpdatesBoundBuffersAndTypedWritesSurviveReadback)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"Produce", "Consume"};
		Options.Frequencies = {EShaderFrequency::Compute, EShaderFrequency::Compute};
		const auto Compiled = FSlangShaderCompiler().CompileSource("Rename", "/Unit/Rename.slang", R"(
			Buffer<float4> Color;
			StructuredBuffer<uint> Green;
			ByteAddressBuffer Blue;
			RWBuffer<uint> Result;
			Buffer<uint> ReadResult;
			RWTexture2D<float4> Pixels;
			[numthreads(1,1,1)]
			void Produce() {
				uint r = uint(round(Color[0].x * 255)), g = Green[0], b = Blue.Load(0);
				// Each discard increments one channel. Keep every descriptor bound across dispatches.
				uint version = uint(r == 11) + uint(g == 21) + uint(b == 31);
				Result[version] = r | (g << 8) | (b << 16);
			}
			[numthreads(1,1,1)]
			void Consume(uint3 id : SV_DispatchThreadID) {
				uint v = ReadResult[id.x];
				Pixels[id.xy] = float4(v & 255, (v >> 8) & 255, v >> 16, 255) / 255.0;
			}
		)", Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		VulkanRHI::RunVulkanTestFrame([&] {
			auto& Cmd = FRHICommandListImmediate::Get();
			Cmd.SwitchPipeline(ERHIPipeline::Graphics);
			std::array<FShaderRHIRef, 2> Shaders;
			std::array<FComputePipelineStateRHIRef, 2> Pipelines;
			for (uint32 I = 0; I < 2; ++I)
			{
				const auto& Source = Compiled.CompiledShaders[I];

				Shaders[I] = GDynamicRHI->RHICreateShader(Source);
				FComputePipelineStateInitializer Init;
				Init.ComputeShader = Shaders[I];
				Pipelines[I] = GDynamicRHI->RHICreateComputePipelineState("Rename", Init);
				ASSERT_TRUE(Pipelines[I]);
			}
			constexpr uint32 Offset = 256;
			constexpr auto Dynamic = EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
			auto MakeBuffer = [&](EBufferUsageFlags Usage) {
				return GDynamicRHI->RHICreateBuffer(Cmd, FRHIBufferCreateDesc::Create("Rename", 512, 4, Usage | Dynamic));
			};
			auto Color = MakeBuffer(EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::ShaderResource);
			auto Green = MakeBuffer(EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess);
			auto Blue = MakeBuffer(EBufferUsageFlags::ByteAddressBuffer);
			auto Result = MakeBuffer(EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::UnorderedAccess);
			auto Input = FRHIViewDesc::CreateBufferSRV().SetOffsetInBytes(Offset).SetNumElements(1);
			{
				FRHICommandList Discarded;
				auto Unsubmitted = Discarded.CreateShaderResourceView(Green, Input);
				ASSERT_TRUE(Unsubmitted);
				EXPECT_EQ(Unsubmitted->GetRefCount(), 2u);
			}
			auto GreenView = Cmd.CreateShaderResourceView(Green, Input);
			auto Middle = Cmd.CreateShaderResourceView(Green, Input);
			auto GreenWrite = Cmd.CreateUnorderedAccessView(Green, FRHIViewDesc::CreateBufferUAV()
				.SetOffsetInBytes(Offset).SetNumElements(1));
			// Removing a middle link must leave both surviving roles reachable on rename.
			Middle = nullptr;
			auto BlueView = Cmd.CreateShaderResourceView(Blue, Input.SetType(FRHIViewDesc::EBufferType::Raw));
			auto ColorView = Cmd.CreateShaderResourceView(Color, Input.SetType(FRHIViewDesc::EBufferType::Typed)
				.SetFormat(EPixelFormat::RGBA8_UNORM));
			auto Write = Cmd.CreateUnorderedAccessView(Result, FRHIViewDesc::CreateBufferUAV()
				.SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(EPixelFormat::R32_UINT).SetOffsetInBytes(Offset).SetNumElements(4));
			auto Read = Cmd.CreateShaderResourceView(Result, Input.SetFormat(EPixelFormat::R32_UINT).SetNumElements(4));
			auto NativeSRV = [](FRHIShaderResourceView* View) -> const VulkanRHI::FVulkanLinkedView& {
				return static_cast<VulkanRHI::TVulkanShaderView<FRHIShaderResourceView>*>(View)->GetBufferView();
			};
			const auto& NativeWrite = static_cast<VulkanRHI::TVulkanShaderView<FRHIUnorderedAccessView>*>(
				Write.GetReference())->GetBufferView();
			EXPECT_EQ(NativeSRV(ColorView).ViewId, 0u);
			EXPECT_EQ(NativeSRV(GreenView).HandleId, 0u);
			Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_NE(NativeSRV(ColorView).ViewId, 0u);
			EXPECT_NE(NativeSRV(GreenView).HandleId, 0u);
			const uint64 InitialColorId = NativeSRV(ColorView).ViewId;
			const uint64 InitialWriteId = NativeWrite.ViewId;
			const uint64 InitialGreenId = NativeSRV(GreenView).HandleId;
			const uint64 InitialBlueId = NativeSRV(BlueView).HandleId;
			auto Discard = [&](FRHIBuffer* Buffer, uint32 Value, ERHIAccess Access = ERHIAccess::ComputeShaderRead) {
				auto* Data = static_cast<uint32*>(Cmd.LockBuffer(Buffer, 0, 512, EResourceLockMode::WriteOnlyDiscard));
				std::fill_n(Data, 128, 0u);
				Data[Offset / 4] = Value;
				Cmd.UnlockBuffer(Buffer);
				Cmd.Transition({Buffer, ERHIAccess::TransferWrite, Access});
			};
			auto Arguments = MakeBuffer(EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::ByteAddressBuffer);
			auto* Groups = static_cast<uint32*>(Cmd.LockBuffer(Arguments, 0, 512, EResourceLockMode::WriteOnlyDiscard));
			std::fill_n(Groups, 128, 0u);
			std::fill_n(Groups + Offset / 4, 3, 1u);
			Cmd.UnlockBuffer(Arguments);
			Cmd.Transition({Arguments, ERHIAccess::TransferWrite, ERHIAccess::IndirectArgumentRead});
			Discard(Result, 0, ERHIAccess::ComputeShaderReadWrite);
			Discard(Color, 10);
			Discard(Green, 20);
			Discard(Blue, 30);
			Cmd.SetComputePipelineState(*Pipelines[0]);
			Cmd.SetShaderParameters(Shaders[0], std::array{
				FRHIShaderParameterResource{.Resource = ColorView, .BindingIndex = ReflectedSlot(Compiled, 0, "Color"), .Type = ERHIBindingType::TexelBufferSRV},
				FRHIShaderParameterResource{.Resource = GreenView, .BindingIndex = ReflectedSlot(Compiled, 0, "Green"), .Type = ERHIBindingType::BufferSRV},
				FRHIShaderParameterResource{.Resource = BlueView, .BindingIndex = ReflectedSlot(Compiled, 0, "Blue"), .Type = ERHIBindingType::BufferSRV},
				FRHIShaderParameterResource{.Resource = Write, .BindingIndex = ReflectedSlot(Compiled, 0, "Result"), .Type = ERHIBindingType::TexelBufferUAV}});
			for (uint32 I = 0; I < 4; ++I)
			{
				// Change just one allocation at a time without rebinding any descriptor.
				if (I == 1) Discard(Color, 11);
				if (I == 2) Discard(Green, 21);
				if (I == 3) Discard(Blue, 31);
				if (I) Cmd.Transition({Result, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderReadWrite});
				if (I == 3) Cmd.DispatchIndirect(Arguments, Offset);
				else Cmd.Dispatch(1, 1, 1);
			}
			auto Output = GDynamicRHI->RHICreateTexture(Cmd, FRHITextureCreateDesc::Create2D("RenamePixels", 4, 1, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::CPUReadback | ETextureCreateFlags::Storage | ETextureCreateFlags::ShaderResource));
			Cmd.Transition(std::array{
				FRHITransitionInfo::Whole(Result, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderRead),
				FRHITransitionInfo::Whole(Output, ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite)});
			Cmd.SetComputePipelineState(*Pipelines[1]);
			Cmd.SetShaderParameters(Shaders[1], std::array{
				FRHIShaderParameterResource{.Resource = Read, .BindingIndex = ReflectedSlot(Compiled, 1, "ReadResult"), .Type = ERHIBindingType::TexelBufferSRV},
				FRHIShaderParameterResource{.Resource = Cmd.CreateUnorderedAccessView(Output, FRHIViewDesc::CreateTextureUAV()),
					.BindingIndex = ReflectedSlot(Compiled, 1, "Pixels"), .Type = ERHIBindingType::StorageImage}});
			Cmd.Dispatch(4, 1, 1);
			// A repeated dispatch with identical bindings still needs a fresh desktop compute set.
			Cmd.Transition({Output, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderReadWrite});
			Cmd.Dispatch(4, 1, 1);
			FByteBuffer Pixels;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Output, 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 16u);
			for (uint32 I = 0; I < 4; ++I)
			{
				EXPECT_EQ(Pixels[I * 4], std::byte(10 + (I >= 1)));
				EXPECT_EQ(Pixels[I * 4 + 1], std::byte(20 + (I >= 2)));
				EXPECT_EQ(Pixels[I * 4 + 2], std::byte(30 + (I >= 3)));
			}
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				EXPECT_NE(NativeSRV(ColorView).ViewId, InitialColorId);
				EXPECT_NE(NativeWrite.ViewId, InitialWriteId);
				EXPECT_NE(NativeWrite.ViewId, NativeSRV(Read).ViewId);
				auto CheckStorage = [&](FRHIBuffer* Buffer, FRHIShaderResourceView* View, uint64 InitialId) {
					const auto* Backing = VulkanRHI::FVulkanBuffer::Cast(Buffer);
					const auto& Native = NativeSRV(View);
					EXPECT_NE(Native.HandleId, InitialId);
					EXPECT_EQ(Native.HandleId, Backing->GetHandleId());
					EXPECT_EQ(Native.BufferInfo.buffer, Backing->GetHandle());
					EXPECT_EQ(Native.BufferInfo.offset, Backing->GetBackingOffset() + Offset);
					EXPECT_EQ(Native.BufferInfo.range, 4u);
				};
				CheckStorage(Green, GreenView, InitialGreenId);
				CheckStorage(Blue, BlueView, InitialBlueId);
				const auto& StorageWrite = static_cast<VulkanRHI::TVulkanShaderView<FRHIUnorderedAccessView>*>(
					GreenWrite.GetReference())->GetBufferView();
				EXPECT_EQ(StorageWrite.HandleId, NativeSRV(GreenView).HandleId);
				EXPECT_EQ(StorageWrite.BufferInfo, NativeSRV(GreenView).BufferInfo);
			});
		});
	}

	TEST_F(FVulkanThreadedTextureSamplingTests, GraphicsCacheFollowsRenamedTexelBufferAcrossPasses)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"Vertex", "Fragment"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		const auto Compiled = FSlangShaderCompiler().CompileSource("RenameGraphics", "/Unit/RenameGraphics.slang", R"(
			Buffer<float4> Color;
			[shader("vertex")]
			float4 Vertex(uint i : SV_VertexID) : SV_Position {
				return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1);
			}
			[shader("fragment")]
			float4 Fragment() : SV_Target { return Color[0]; }
		)", Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		VulkanRHI::RunVulkanTestFrame([&] {
			auto& Cmd = FRHICommandListImmediate::Get();
			Cmd.SwitchPipeline(ERHIPipeline::Graphics);
			const auto& VS = Compiled.CompiledShaders[0];
			const auto& PS = Compiled.CompiledShaders[1];
			auto MakeShader = [](const auto& Source) {

				return GDynamicRHI->RHICreateShader(Source);
			};
			auto Vertex = MakeShader(VS);
			auto Fragment = MakeShader(PS);
			auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
			FGraphicsPipelineStateInitializer Init;
			Init.BoundShaders = {Vertex, Fragment};
			Init.VertexDeclaration = Declaration;
			Init.RenderTargetLayout.NumColorRenderTargets = 1;
			Init.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
			auto Pipeline = GDynamicRHI->RHICreateGraphicsPipelineState("RenameGraphics", Init);
			ASSERT_TRUE(Pipeline);
			auto Buffer = GDynamicRHI->RHICreateBuffer(Cmd, FRHIBufferCreateDesc::Create("Colors", 4, 0,
				EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard | EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::SourceCopy));
			auto View = Cmd.CreateShaderResourceView(Buffer, FRHIViewDesc::CreateBufferSRV()
				.SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(EPixelFormat::RGBA8_UNORM));
			const auto& Slot = PS->Reflection.ResourceBindings.at(0);
			std::array<FTextureRHIRef, 2> Targets;
			for (uint32 I = 0; I < Targets.size(); ++I)
			{
				Targets[I] = GDynamicRHI->RHICreateTexture(Cmd, FRHITextureCreateDesc::Create2D("Pixel", 1, 1, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
				auto* Bytes = static_cast<uint8*>(Cmd.LockBuffer(Buffer, 0, 4, EResourceLockMode::WriteOnlyDiscard));
				std::fill_n(Bytes, 4, static_cast<uint8>(42 + I));
				Cmd.UnlockBuffer(Buffer);
				Cmd.Transition(std::array{
					FRHITransitionInfo::Whole(Buffer, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead),
					FRHITransitionInfo::Whole(Targets[I], ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite)});
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout = Init.RenderTargetLayout;
				Pass.ColorRenderTargets[0] = Targets[I];
				Cmd.BeginRenderPass(Pass, "Rename");
				Cmd.SetGraphicsPipelineState(*Pipeline);
				Cmd.SetViewport(0, 0, 0, 1, 1, 1);
				Cmd.SetScissor(0, 0, 1, 1);
				Cmd.SetShaderParameters(Fragment, std::array{FRHIShaderParameterResource{
					.Resource = View, .SetIndex = Slot.SetIndex, .BindingIndex = Slot.BindingIndex, .Type = Slot.Type}});
				Cmd.Draw({.VertexCount = 3});
				Cmd.EndRenderPass();
			}
			auto Copy = GDynamicRHI->RHICreateTexture(Cmd, FRHITextureCreateDesc::Create2D("CopiedPixel", 1, 1, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
			Cmd.Transition(std::array{
				FRHITransitionInfo::Whole(Buffer, ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead),
				FRHITransitionInfo::Whole(Copy, ERHIAccess::Discard, ERHIAccess::TransferWrite)});
			Cmd.CopyBufferToTexture(Buffer, Copy, std::array{FRHIBufferTextureCopyRegion{.TextureExtent = {1, 1, 1}}});
			FByteBuffer Copied;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Copy, 0, 0, Copied));
			EXPECT_EQ(Copied, FByteBuffer(4, std::byte{43}));
			for (uint32 I = 0; I < Targets.size(); ++I)
			{
				FByteBuffer Pixels;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Targets[I], 0, 0, Pixels));
				EXPECT_EQ(Pixels, FByteBuffer(4, std::byte(42 + I)));
			}
		});
	}

	TEST_F(FVulkanThreadedTextureSamplingTests, GraphPatchesPreserveTexelsAndUntouchedMipAcrossReadback)
	{
		VulkanRHI::RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("PartialGraphUpload", 4, 4, EPixelFormat::RGBA8_UNORM)
					.SetNumMips(2).SetFlags(ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Texture);
			FByteBuffer Base(64, std::byte{1});
			FByteBuffer Mip(16, std::byte{2});
			Commands.UpdateTexture2D(Texture, 0, 0, {0, 0, 0, 0, 4, 4}, 16, Base);
			Commands.UpdateTexture2D(Texture, 1, 0, {0, 0, 0, 0, 2, 2}, 8, Mip);
			Commands.Transition({Texture, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			FRDGBuilder Graph;
			const auto Target = Graph.RegisterExternalTexture(Texture, "Patches",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead);
			for (uint32 X : {1u, 2u})
			{
				const FByteBuffer Pixel(4, static_cast<std::byte>(X + 5));
				Graph.QueueTextureUpload(Target, 0, 0, {X, 1, 0, 0, 1, 1}, 4, Pixel);
				std::copy(Pixel.begin(), Pixel.end(), Base.begin() + (4 + X) * 4);
			}
			Graph.Execute(Commands);
			FByteBuffer Actual;
			ASSERT_TRUE(Commands.ReadTexture2D(Texture, 0, 0, Actual));
			EXPECT_EQ(Actual, Base);
			ASSERT_TRUE(Commands.ReadTexture2D(Texture, 1, 0, Actual));
			EXPECT_EQ(Actual, Mip);
		});
	}

	TEST_F(FVulkanThreadedTextureSamplingTests, GraphBufferUploadLeavesTransferWrite)
	{
		VulkanRHI::RunVulkanTestFrame([&] {
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();
			FBufferRHIRef Buffer = GDynamicRHI->RHICreateBuffer(Commands,
				FRHIBufferCreateDesc::Create("GraphUpload", 16, 4,
					EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::SourceCopy));
			FTextureRHIRef Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("GraphUploadReadback", 2, 2,
					EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::DestinationCopy
						| ETextureCreateFlags::CPUReadback
						| ETextureCreateFlags::ShaderResource));
			ASSERT_TRUE(Buffer && Texture);
			std::array<uint8, 16> Source{};
			for (uint32 Index = 0; Index < Source.size(); ++Index)
				Source[Index] = static_cast<uint8>(Index + 1);
			{
				FRDGBuilder Builder;
				const auto Target = Builder.RegisterExternalBuffer(Buffer, "BatchedUpload",
					ERHIAccess::Discard, ERHIAccess::TransferRead);
				Builder.QueueBufferUpload(Target, 0, std::as_bytes(std::span{Source}).first(8));
				Builder.QueueBufferUpload(Target, 8, std::as_bytes(std::span{Source}).subspan(8));
				Source[4] = 77;
				Builder.QueueBufferUpload(Target, 4, std::as_bytes(std::span{Source}).subspan(4, 4));
				Builder.Execute(Commands);

			}
			const FRHITextureSubresourceRange WholeColor{
				ERHITextureAspect::Color, 0, 1, 0, 1};
			Commands.Transition({Texture, WholeColor, ERHIAccess::Discard, ERHIAccess::TransferWrite});
			Commands.CopyBufferToTexture(Buffer, Texture,
				std::array{FRHIBufferTextureCopyRegion{.TextureExtent = {2, 2, 1}}});
			Commands.Transition({Texture, WholeColor, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			FByteBuffer Actual;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
			EXPECT_EQ(Actual, (FByteBuffer(std::as_bytes(std::span{Source}).begin(),
				std::as_bytes(std::span{Source}).end())));
		});
	}

	TEST_F(FVulkanThreadedTextureSamplingTests, PublicCopyMatrixPreservesExactBytes)
	{
		ASSERT_GE(GetTaskSchedulerWorkerCount(), 2u);
		VulkanRHI::RunVulkanTestFrame([&] {
			FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

			const FRHITextureCreateDesc SourceDesc = FRHITextureCreateDesc::Create2D(
				"CopySource", 4, 4, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
			const FRHITextureCreateDesc MiddleDesc = FRHITextureCreateDesc::Create2D(
				"CopyMiddle", 4, 4, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy);
			const FRHITextureCreateDesc FinalDesc = FRHITextureCreateDesc::Create2D(
				"CopyFinal", 4, 4, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback |
					ETextureCreateFlags::ShaderResource);
			FTextureRHIRef SourceTexture = GDynamicRHI->RHICreateTexture(RHICmdList, SourceDesc);
			FTextureRHIRef MiddleTexture = GDynamicRHI->RHICreateTexture(RHICmdList, MiddleDesc);
			FTextureRHIRef FinalTexture = GDynamicRHI->RHICreateTexture(RHICmdList, FinalDesc);
			FBufferRHIRef FirstBuffer = GDynamicRHI->RHICreateBuffer(RHICmdList,
				FRHIBufferCreateDesc::Create("FirstCopyBuffer", 64, 4,
					EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
			FBufferRHIRef SecondBuffer = GDynamicRHI->RHICreateBuffer(RHICmdList,
				FRHIBufferCreateDesc::Create("SecondCopyBuffer", 64, 4,
					EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
			ASSERT_TRUE(SourceTexture && MiddleTexture && FinalTexture && FirstBuffer && SecondBuffer);

			std::array<uint8, 64> Expected{};
			for (uint32 Index = 0; Index < Expected.size(); ++Index)
				Expected[Index] = static_cast<uint8>(Index * 3 + 1);
			RHICmdList.UpdateTexture2D(SourceTexture, 0, 0,
				FUpdateTextureRegion2D(0, 0, 0, 0, 4, 4), 16,
				std::as_bytes(std::span{Expected}));
			RHICmdList.Transition({SourceTexture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});

			const FRHITextureSubresourceRange WholeColor{ERHITextureAspect::Color, 0, 1, 0, 1};
			RHICmdList.Transition(std::array{
				FRHITransitionInfo{SourceTexture, WholeColor,
					ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead},
				FRHITransitionInfo{MiddleTexture, WholeColor,
					ERHIAccess::Discard, ERHIAccess::TransferWrite}});
			const std::array TextureRegions{
				FRHITextureCopyRegion{.Extent = {2, 4, 1}},
				FRHITextureCopyRegion{
					.SourceOffset = {2, 0, 0},
					.DestinationOffset = {2, 0, 0},
					.Extent = {2, 4, 1}}};
			RHICmdList.CopyTexture(SourceTexture, MiddleTexture, TextureRegions);
			RHICmdList.Transition({MiddleTexture, WholeColor, ERHIAccess::TransferWrite, ERHIAccess::TransferRead});
			RHICmdList.Transition({FirstBuffer, ERHIAccess::Discard, ERHIAccess::TransferWrite});
			const std::array BufferTextureRegion{FRHIBufferTextureCopyRegion{
				.TextureExtent = {4, 4, 1}}};
			RHICmdList.CopyTextureToBuffer(MiddleTexture, FirstBuffer, BufferTextureRegion);
			RHICmdList.Transition(std::array{
				FRHITransitionInfo{FirstBuffer, ERHIAccess::TransferWrite, ERHIAccess::TransferRead},
				FRHITransitionInfo{SecondBuffer, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
			// One serial multi-region copy and two isolated primaries write
			// disjoint ranges between the same two ordered barriers.
			RHICmdList.CopyBuffer(FirstBuffer, SecondBuffer,
				std::array{FRHIBufferCopyRegion{0, 0, 16}, FRHIBufferCopyRegion{16, 16, 16}});
			std::atomic<uint32> Primaries = 0;
			FRHIRenderPassTranslationProbe Probe;
			Probe.OnPrimary = [&](size_t) { ++Primaries; };
			Probe.MaxCommandsPerTranslate = -1;
			auto* Device = VulkanRHI::GetVulkanDeviceForTest(VulkanRHI::FVulkanDynamicRHI::Get());
			auto Snapshot = [&] {
				VulkanRHI::FVulkanCompletionTestStats Stats;
				RHICmdList.GetExecutor().ExecuteSynchronousOperation(false, [&] {
					Device->GetSubmissionCoordinator().DrainSubmissions();
					Stats = VulkanRHI::GetVulkanCompletionTestStats();
				});
				return Stats;
			};
			RHICmdList.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
			const auto Before = Snapshot();
			VulkanRHI::FSubmissionSample Collected;
			{
				VulkanRHI::FVulkanSubmissionProbe Submits(*Device);
				SetRenderPassTranslationProbe(&Probe);
				for (uint64 Offset : {32u, 48u})
				{
					FRHICommandList Copy;
					Copy.SwitchPipeline(ERHIPipeline::Graphics);
					Copy.CopyBuffer(FirstBuffer, SecondBuffer, std::array{FRHIBufferCopyRegion{Offset, Offset, 16}});
					Copy.FinishRecording();
					RHICmdList.QueueCommandList(std::move(Copy));
				}
				RHICmdList.Transition({SecondBuffer, ERHIAccess::TransferWrite, ERHIAccess::TransferRead});
				RHICmdList.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
				SetRenderPassTranslationProbe(nullptr);
				Submits.WaitForDriver();
				Collected = Submits.Snapshot();
			}
			// Collection may encounter a gap after the first primary. The
			// serial prefix travels with it. Each ready prefix groups separately.
			EXPECT_EQ(Collected.ScheduledPayloads, 3u);
			EXPECT_GE(Collected.Schedules, 1u);
			const bool Timeline = Device->SupportsTimelineSemaphores();
			if (Timeline) EXPECT_LE(Collected.Schedules, 2u);
			else EXPECT_EQ(Collected.Schedules, 3u);
			EXPECT_EQ(Collected.Calls, Collected.Schedules);
			const auto Signals = Timeline && Device->UseMinimalSubmits() ? Collected.Schedules : 3u;
			EXPECT_EQ(Collected.Payloads, Signals);
			const auto Ready = Snapshot();
			EXPECT_EQ(Ready.LastSubmittedToken, Before.LastSubmittedToken + Signals);
			RHICmdList.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
			const auto Submitted = Snapshot();
			// The explicit submit owns only the tail.
			EXPECT_EQ(Submitted.LastSubmittedToken, Ready.LastSubmittedToken + 1);
			EXPECT_LE(Submitted.PendingSubmissionCount, Ready.PendingSubmissionCount + 1);
			EXPECT_EQ(Primaries.load(), 2u);
			RHICmdList.Transition({FinalTexture, WholeColor, ERHIAccess::Discard, ERHIAccess::TransferWrite});
			RHICmdList.CopyBufferToTexture(SecondBuffer, FinalTexture, BufferTextureRegion);
			RHICmdList.Transition({FinalTexture, WholeColor, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});

			Durin::FByteBuffer Actual;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
				RHICmdList, FinalTexture, 0, 0, Actual));
			const auto ExpectedBytes = std::as_bytes(std::span{Expected});
			EXPECT_EQ(Actual, (Durin::FByteBuffer(
				ExpectedBytes.begin(), ExpectedBytes.end())));

			const FRHITextureCreateDesc CubeDesc = FRHITextureCreateDesc::CreateCube("CopyCube")
				.SetExtent(4)
				.SetNumMips(2)
				.SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy |
					ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback);
			FTextureRHIRef SourceCube = GDynamicRHI->RHICreateTexture(RHICmdList, CubeDesc);
			FTextureRHIRef DestinationCube = GDynamicRHI->RHICreateTexture(RHICmdList, CubeDesc);
			ASSERT_TRUE(SourceCube && DestinationCube);
			std::array<uint8, 16> CubeMipBytes{};
			for (uint32 Index = 0; Index < CubeMipBytes.size(); ++Index)
				CubeMipBytes[Index] = static_cast<uint8>(0xa0 + Index);
			RHICmdList.UpdateTexture2D(SourceCube, 1, 2,
				FUpdateTextureRegion2D(0, 0, 0, 0, 2, 2), 8,
				std::as_bytes(std::span{CubeMipBytes}));
			RHICmdList.TransitionInternal({SourceCube, {Durin::ERHITextureAspect::Color, 1, 1, 2, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			const FRHITextureSubresourceRange SourceCubeRange{
				ERHITextureAspect::Color, 1, 1, 2, 1};
			RHICmdList.TransitionInternal({SourceCube, SourceCubeRange,
				ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead});
			RHICmdList.Transition({DestinationCube, ERHIAccess::Discard, ERHIAccess::TransferWrite});
			const std::array CubeCopyRegion{FRHITextureCopyRegion{
				.SourceMip = 1,
				.SourceFirstArrayLayer = 2,
				.DestinationMip = 1,
				.DestinationFirstArrayLayer = 4,
				.Extent = {2, 2, 1}}};
			RHICmdList.CopyTexture(SourceCube, DestinationCube, CubeCopyRegion);
			RHICmdList.Transition({DestinationCube, ERHIAccess::TransferWrite, ERHIAccess::ComputeShaderRead});
			Durin::FByteBuffer CubeActual;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
				RHICmdList, DestinationCube, 1, 4, CubeActual));
			const auto ExpectedCubeBytes = std::as_bytes(std::span{CubeMipBytes});
			EXPECT_EQ(CubeActual, (Durin::FByteBuffer(
				ExpectedCubeBytes.begin(), ExpectedCubeBytes.end())));

			const FRHITextureCreateDesc CompressedDesc = FRHITextureCreateDesc::Create2D(
				"CompressedCopy", 8, 8, EPixelFormat::BC1_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy |
					ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback);
			FTextureRHIRef CompressedSource = GDynamicRHI->RHICreateTexture(RHICmdList, CompressedDesc);
			FTextureRHIRef CompressedDestination = GDynamicRHI->RHICreateTexture(RHICmdList, CompressedDesc);
			ASSERT_TRUE(CompressedSource && CompressedDestination);
			std::array<uint8, 32> CompressedBytes{};
			for (uint32 Index = 0; Index < CompressedBytes.size(); ++Index)
				CompressedBytes[Index] = static_cast<uint8>(Index * 7 + 3);
			RHICmdList.UpdateTexture2D(CompressedSource, 0, 0,
				FUpdateTextureRegion2D(0, 0, 0, 0, 8, 8), 16,
				std::as_bytes(std::span{CompressedBytes}));
			RHICmdList.Transition({CompressedSource, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			RHICmdList.Transition(std::array{
				FRHITransitionInfo{CompressedSource, WholeColor,
					ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead},
				FRHITransitionInfo{CompressedDestination, WholeColor,
					ERHIAccess::Discard, ERHIAccess::TransferWrite}});
			RHICmdList.CopyTexture(CompressedSource, CompressedDestination,
				std::array{FRHITextureCopyRegion{.Extent = {8, 8, 1}}});
			RHICmdList.Transition({CompressedDestination, WholeColor,
				ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			Durin::FByteBuffer CompressedActual;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
				RHICmdList, CompressedDestination, 0, 0, CompressedActual));
			const auto ExpectedCompressedBytes =
				std::as_bytes(std::span{CompressedBytes});
			EXPECT_EQ(CompressedActual, (Durin::FByteBuffer(
				ExpectedCompressedBytes.begin(), ExpectedCompressedBytes.end())));

			const FRHITextureCreateDesc VolumeDesc = FRHITextureCreateDesc::Create3D(
				"VolumeCopySource").SetExtent(4, 4).SetDepth(3)
				.SetFormat(EPixelFormat::R8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
			const FRHITextureCreateDesc SliceDesc = FRHITextureCreateDesc::Create2D(
				"VolumeCopySlice", 4, 4, EPixelFormat::R8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback);
			FTextureRHIRef Volume = GDynamicRHI->RHICreateTexture(RHICmdList, VolumeDesc);
			FTextureRHIRef Slice = GDynamicRHI->RHICreateTexture(RHICmdList, SliceDesc);
			ASSERT_TRUE(Volume && Slice);
			std::array<uint8, 48> VolumeBytes{};
			for (uint32 Index = 0; Index < VolumeBytes.size(); ++Index)
				VolumeBytes[Index] = static_cast<uint8>(Index + 1);
			RHICmdList.UpdateTexture3D(Volume, 0,
				FUpdateTextureRegion3D(0, 0, 0, 0, 0, 0, 4, 4, 3),
				4, 16, std::as_bytes(std::span{VolumeBytes}));
			RHICmdList.Transition({Volume, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			RHICmdList.Transition(std::array{
				FRHITransitionInfo{Volume, WholeColor,
					ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead},
				FRHITransitionInfo{Slice, WholeColor,
					ERHIAccess::Discard, ERHIAccess::TransferWrite}});
			RHICmdList.CopyTexture(Volume, Slice, std::array{FRHITextureCopyRegion{
				.SourceOffset = {0, 0, 1}, .Extent = {4, 4, 1}}});
			RHICmdList.Transition({Slice, WholeColor, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			Durin::FByteBuffer SliceActual;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
				RHICmdList, Slice, 0, 0, SliceActual));
			const auto ExpectedVolumeBytes = std::as_bytes(std::span{VolumeBytes});
			EXPECT_EQ(SliceActual, (Durin::FByteBuffer(
				ExpectedVolumeBytes.begin() + 16,
				ExpectedVolumeBytes.begin() + 32)));
		});
	}

	TEST(FVulkanTextureSamplingTests,
		PublicComputePipelineWritesBufferAndImageInlineAndThreaded)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain", "ComputeSecondMain"};
		Options.Frequencies = {
			EShaderFrequency::Compute, EShaderFrequency::Compute};
		const FShaderCompilerOutput Compiled = FSlangShaderCompiler().Compile(
			(std::filesystem::path(DURIN_TEST_DATA_DIR)
				/ "PublicComputePipeline.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 2u);
		const FShaderCode& CompiledShader = Compiled.CompiledShaders[0];
		FShaderCompileOptions InteropOptions(VulkanShaderTarget);
		InteropOptions.EntryPoints = {"VertexMain", "FragmentMain"};
		InteropOptions.Frequencies = {
			EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		const FShaderCompilerOutput InteropCompiled =
			FSlangShaderCompiler().Compile(
				(std::filesystem::path(DURIN_TEST_DATA_DIR)
					/ "ComputeGraphicsInterop.slang").string(), InteropOptions);
		ASSERT_TRUE(InteropCompiled) << FormatShaderCompilerErrors(InteropCompiled.Errors);
		ASSERT_EQ(InteropCompiled.CompiledShaders.size(), 2u);

		// Compare executors on the default queue. Exercise each override once.
		struct FVariant { const char* Mode; const char* QueuePolicy; };
		for (const auto& [Mode, QueuePolicy] : {FVariant{"inline", ""}, FVariant{"threaded", ""},
			FVariant{"threaded", "disabled"}, FVariant{"threaded", "same-family"}, FVariant{"threaded", "dedicated"}})
		{
			SCOPED_TRACE(Mode);
			SCOPED_TRACE(QueuePolicy);
			Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", QueuePolicy);
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode(Mode));
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();

				FShaderRHIRef Shader = GDynamicRHI->RHICreateShader(CompiledShader);
				const FShaderCode& SecondCompiledShader = Compiled.CompiledShaders[1];

				FShaderRHIRef SecondShader =
					GDynamicRHI->RHICreateShader(SecondCompiledShader);
				auto MakeInteropShader = [&](uint32 Index) {
					const FShaderCode& Source = InteropCompiled.CompiledShaders[Index];

					return GDynamicRHI->RHICreateShader(Source);
				};
				FShaderRHIRef InteropVertex = MakeInteropShader(0);
				FShaderRHIRef InteropFragment = MakeInteropShader(1);
				FVertexDeclarationRHIRef VertexDeclaration =
					GDynamicRHI->RHICreateVertexDeclaration({});
				FComputePipelineStateInitializer PipelineInitializer;
				PipelineInitializer.ComputeShader = Shader;
				FComputePipelineStateRHIRef Pipeline =
					GDynamicRHI->RHICreateComputePipelineState(
						"PublicComputePipeline", PipelineInitializer);
				FComputePipelineStateInitializer SecondPipelineInitializer;
				SecondPipelineInitializer.ComputeShader = SecondShader;
				FComputePipelineStateRHIRef SecondPipeline =
					GDynamicRHI->RHICreateComputePipelineState(
						"PublicComputeSecondPipeline", SecondPipelineInitializer);
				ASSERT_TRUE(Shader && SecondShader && Pipeline && SecondPipeline
					&& InteropVertex && InteropFragment
					&& VertexDeclaration);
				FComputePipelineStateRHIRef EqualPipeline =
					GDynamicRHI->RHICreateComputePipelineState(
						"DifferentDiagnosticName", PipelineInitializer);
				ASSERT_EQ(EqualPipeline.GetReference(), Pipeline.GetReference());
				FBufferRHIRef OutputBuffer = GDynamicRHI->RHICreateBuffer(Commands,
					FRHIBufferCreateDesc::Create("ComputeOutputBuffer", 16, 4,
						EBufferUsageFlags::StructuredBuffer
							| EBufferUsageFlags::UnorderedAccess
							| EBufferUsageFlags::SourceCopy));
				FTextureRHIRef OutputImage = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("ComputeOutputImage", 4, 1,
						EPixelFormat::RGBA8_UNORM).SetFlags(
							ETextureCreateFlags::Storage
							| ETextureCreateFlags::ShaderResource
							| ETextureCreateFlags::CPUReadback));
				FTextureRHIRef BufferReadback = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("ComputeBufferReadback", 4, 1,
						EPixelFormat::RGBA8_UNORM).SetFlags(
							ETextureCreateFlags::DestinationCopy
							| ETextureCreateFlags::CPUReadback));
				ASSERT_TRUE(OutputBuffer && OutputImage && BufferReadback);
				FRHIRenderTargetLayout RenderTargetLayout;
				RenderTargetLayout.NumColorRenderTargets = 1;
				auto& Color = RenderTargetLayout.ColorAttachments[0].RenderTarget;
				Color.Format = EPixelFormat::RGBA8_UNORM;
				Color.LoadAction = ERHIRenderTargetLoadAction::Clear;
				Color.StoreAction = ERHIRenderTargetStoreAction::Store;
				FGraphicsPipelineStateInitializer GraphicsInitializer;
				GraphicsInitializer.BoundShaders = {InteropVertex, InteropFragment};
				GraphicsInitializer.VertexDeclaration = VertexDeclaration;
				GraphicsInitializer.RenderTargetLayout = RenderTargetLayout;
				FGraphicsPipelineStateRHIRef GraphicsPipeline =
					GDynamicRHI->RHICreateGraphicsPipelineState(
						"ComputeGraphicsInterop", GraphicsInitializer);
				FTextureRHIRef GraphicsReadback = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("ComputeGraphicsReadback", 4, 1,
						EPixelFormat::RGBA8_UNORM).SetFlags(
							ETextureCreateFlags::RenderTargetable
							| ETextureCreateFlags::CPUReadback
							| ETextureCreateFlags::ShaderResource));
				ASSERT_TRUE(GraphicsPipeline && GraphicsReadback);

				const FRHITextureSubresourceRange WholeColor{
					ERHITextureAspect::Color, 0, 1, 0, 1};
				{
					const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
					// A forced diagnostic topology still has to preserve the graphics
					// fallback when the device exposes no independent compute queue.
					if (std::string_view(QueuePolicy) == "disabled" || !Queues.bIndependentCompute)
						EXPECT_EQ(Queues.Compute, Queues.Graphics);
					FRDGBuilder Graph;
					Graph.Configure({.bEnableAsyncCompute = true});
					const auto GraphBuffer = Graph.RegisterExternalBuffer(OutputBuffer, "Buffer",
						ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite);
					const auto GraphImage = Graph.RegisterExternalTexture(OutputImage, "Image",
						ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
					const auto ImageUAV = Graph.CreateUAV(GraphImage, WholeColor);
					auto AddDispatch = [&](uint32 Index, auto Params)
					{
						const auto Use = Index == 0 ? ERDGUse::Write : ERDGUse::ReadWrite;
						Params->Buffer = {GraphBuffer, 0, 16, Use, ERHIAccess::ComputeShaderReadWrite, Index == 0};
						Params->Texture = ImageUAV;
						const auto Pass = Graph.AddPass("Dispatch" + std::to_string(Index),
							ERDGPassType::Compute, Params, [Pipeline, SecondPipeline, Shader, SecondShader, Index](FRHICommandListImmediate& List,
								const auto& P) {
								List.SetComputePipelineState(Index == 0 ? *Pipeline : *SecondPipeline);
								const std::array<uint32, 4> Increment{Index == 0 ? 0u : 1u};
								const auto ParamsRange = List.CreateUniformBufferRange(Increment.data(), sizeof(Increment));
								const auto Range = P.Buffer.Binding.GetRange();
								const auto BufferUAV = CreateShaderBufferView(List, P.Buffer.Binding.GetBuffer()->GetRHI(),
									ERHIBindingType::BufferUAV, Range.Offset, Range.Size);
								std::array Parameters{
									FRHIShaderParameterResource{.Resource = ParamsRange.Buffer, .BindingIndex = 2,
										.Type = ERHIBindingType::UniformBuffer, .Offset = ParamsRange.Offset, .Size = ParamsRange.Size},
									FRHIShaderParameterResource{.Resource = BufferUAV,
										.SetIndex = 0, .BindingIndex = 0, .Type = ERHIBindingType::BufferUAV},
									FRHIShaderParameterResource{.Resource = P.Texture->GetRHI(),
										.SetIndex = 0, .BindingIndex = 1, .Type = ERHIBindingType::StorageImage}};
								List.SetShaderParameters(Index == 0 ? Shader : SecondShader, Parameters);
								List.Dispatch(4, 1, 1);
							});
						Graph.SetPassAsyncComputeEligible(Pass);
					};
					AddDispatch(0, Graph.AllocParameters<FInteropInitializeParameters>());
					for (uint32 Index = 1; Index < 3; ++Index)
						AddDispatch(Index, Graph.AllocParameters<FInteropUpdateParameters>());
					Graph.Execute(Commands);

					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::None);
					const auto Signals = FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Graph);
					ASSERT_EQ(Signals.size(), 3u);
					EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Signals.back()).Queue, Queues.Graphics);
					for (uint32 Index = 0; Index < 2; ++Index)
						EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Signals[Index]).Queue, Queues.Compute);
				}
				if (!*QueuePolicy)
				{
					auto BufferView = Commands.CreateUnorderedAccessView(OutputBuffer, FRHIViewDesc::CreateBufferUAV());
					auto ImageView = Commands.CreateUnorderedAccessView(OutputImage, FRHIViewDesc::CreateTextureUAV());
					ASSERT_TRUE(BufferView && ImageView);
					Commands.Transition({OutputBuffer, ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite});
					Commands.Transition({OutputImage, WholeColor, ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite});
					Commands.SwitchPipeline(ERHIPipeline::Graphics);
					Commands.SetComputePipelineState(*Pipeline);
					std::array<uint32, 4> Values{};
					auto Uniform = Commands.CreateUniformBuffer({16}, ERHIBufferLifetimeUsage::MultiFrame, std::as_bytes(std::span{Values}));
					std::array Parameters{
						FRHIShaderParameterResource{.Resource = Uniform, .BindingIndex = 2, .Type = ERHIBindingType::UniformBuffer, .Size = 16},
						FRHIShaderParameterResource{.Resource = BufferView.GetReference(),
							.SetIndex = 0, .BindingIndex = 0,
							.Type = ERHIBindingType::BufferUAV},
						FRHIShaderParameterResource{.Resource = ImageView.GetReference(),
							.SetIndex = 0, .BindingIndex = 1,
							.Type = ERHIBindingType::StorageImage}};
					Commands.SetShaderParameters(Shader, Parameters);
					// A native boundary must preserve the pipeline and descriptors.
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
					Commands.Dispatch(4, 1, 1);
					Commands.Transition({OutputBuffer, ERHIAccess::ComputeShaderReadWrite,
						ERHIAccess::ComputeShaderReadWrite});
					Commands.Transition({OutputImage, WholeColor, ERHIAccess::ComputeShaderReadWrite,
						ERHIAccess::ComputeShaderReadWrite});
					Commands.SwitchPipeline(ERHIPipeline::Graphics);
					Commands.SetComputePipelineState(*SecondPipeline);
					Values[0] = 1;
					Commands.UpdateUniformBuffer(Uniform, std::as_bytes(std::span{Values}));
					Commands.SetShaderParameters(SecondShader, Parameters);
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
					Commands.Dispatch(4, 1, 1);
					Commands.Transition({OutputBuffer, ERHIAccess::ComputeShaderReadWrite,
						ERHIAccess::ComputeShaderReadWrite});
					Commands.Transition({OutputImage, WholeColor, ERHIAccess::ComputeShaderReadWrite,
						ERHIAccess::ComputeShaderReadWrite});
					Commands.SwitchPipeline(ERHIPipeline::Graphics);
					Commands.SetComputePipelineState(*SecondPipeline);
					Commands.SetShaderParameters(SecondShader, Parameters);
					// Repeat the same bindings after pool retirement without relying on
					// BeginFrame. Pending bindings must survive.
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
					GCommandListExecutor.ExecuteSynchronousOperation(false, [] {
						VulkanRHI::SubmitImmediateContextForTesting();
						VulkanRHI::WaitForAllVulkanSubmissionsForTesting();
					});
					Commands.Dispatch(4, 1, 1);
					Commands.Transition({OutputImage, WholeColor, ERHIAccess::ComputeShaderReadWrite,
						ERHIAccess::GraphicsShaderRead});
				}
				auto SampledOutput = Commands.CreateShaderResourceView(OutputImage, FRHIViewDesc::CreateTextureSRV());
				ASSERT_TRUE(SampledOutput);
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout = RenderTargetLayout;
				Pass.ColorRenderTargets[0] = GraphicsReadback;
				Commands.Transition({Pass.ColorRenderTargets[0],
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, "ComputeGraphicsInteropPass");
				Commands.SetGraphicsPipelineState(*GraphicsPipeline);
				Commands.SetViewport(0, 0, 0, 4, 1, 1);
				std::array SampleParameter{FRHIShaderParameterResource{
					.Resource = SampledOutput.GetReference(), .SetIndex = 0,
					.BindingIndex = 0, .Type = ERHIBindingType::Texture}};
				Commands.SetShaderParameters(InteropFragment, SampleParameter);
				Commands.Draw({.VertexCount = 3});
				Commands.EndRenderPass();
				Commands.Transition({OutputBuffer, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::TransferRead});
				Commands.Transition(std::array{
					FRHITransitionInfo{OutputImage, WholeColor,
						ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead},
					FRHITransitionInfo{BufferReadback, WholeColor,
						ERHIAccess::Discard, ERHIAccess::TransferWrite}});
				Commands.CopyBufferToTexture(OutputBuffer, BufferReadback,
					std::array{FRHIBufferTextureCopyRegion{
						.TextureExtent = {4, 1, 1}}});
				Commands.Transition({BufferReadback, WholeColor, ERHIAccess::TransferWrite, ERHIAccess::TransferRead});

				Durin::FByteBuffer ImageBytes;
				Durin::FByteBuffer BufferBytes;
				Durin::FByteBuffer GraphicsBytes;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
					Commands, OutputImage, 0, 0, ImageBytes));
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
					Commands, BufferReadback, 0, 0, BufferBytes));
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
					Commands, GraphicsReadback, 0, 0, GraphicsBytes));
				Durin::FByteBuffer Expected;
				for (uint8 Index = 0; Index < 4; ++Index)
					Expected.insert(Expected.end(), {
						static_cast<std::byte>(18 + Index),
						static_cast<std::byte>(34 + Index),
						static_cast<std::byte>(50 + Index), std::byte{255}});
				EXPECT_EQ(ImageBytes, Expected);
				EXPECT_EQ(BufferBytes, Expected);
				EXPECT_EQ(GraphicsBytes, Expected);
				const FRHIPipelineCacheStatistics Stats =
					GDynamicRHI->RHIGetPipelineCacheStatistics();
				EXPECT_GE(Stats.ComputePipelines.NativeCreations, 1u);
				EXPECT_GE(Stats.ComputePipelines.Hits, 1u);
				EXPECT_GE(Stats.DescriptorSnapshots.NativeCreations, 3u);
			});
		}
	}

	TEST_F(FVulkanThreadedTextureSamplingTests, CubeArrayFaceWriteCopyAndSample)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"WriteFace", "SampleCubes"};
		Options.Frequencies = {EShaderFrequency::Compute, EShaderFrequency::Compute};
		const auto Compiled = FSlangShaderCompiler().CompileSource("CubeArray", "/Unit/CubeArray.slang", R"(
			RWTexture2D<float4> Output;
			TextureCubeArray<float4> Cubes;
			TextureCube<float4> Second;
			SamplerState Point;
			TextureCubeArray<float4> Subarray;
			[numthreads(1,1,1)]
			void WriteFace() { Output[uint2(0,0)] = float4(0,0,2,1); }
			[numthreads(1,1,1)]
			void SampleCubes() {
				Output[uint2(0,0)] = Cubes.SampleLevel(Point, float4(0,0,1,0), 1);
				Output[uint2(1,0)] = Cubes.SampleLevel(Point, float4(0,0,1,1), 0);
				Output[uint2(2,0)] = Cubes.SampleLevel(Point, float4(0,0,-1,1), 1);
				Output[uint2(3,0)] = Cubes.SampleLevel(Point, float4(0,0,1,1), 1);
				Output[uint2(4,0)] = Second.SampleLevel(Point, float3(0,0,1), 0);
				Output[uint2(5,0)] = Subarray.SampleLevel(Point, float4(0,0,1,0), 0);
			}
		)", Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);

		VulkanRHI::RunVulkanTestFrame([&] {
			if (!EnumHasAnyFlags(GDynamicRHI->RHIGetCapabilities()->SupportedTextureDimensions,
				ERHITextureDimensionFlags::TextureCubeArray))
				GTEST_SKIP() << "Device lacks imageCubeArray";
			auto& Cmd = FRHICommandListImmediate::Get();
			Cmd.SwitchPipeline(ERHIPipeline::Graphics);
			const auto Desc = FRHITextureCreateDesc::CreateCubeArray("ReflectionCubes")
				.SetExtent(2).SetNumMips(2).SetArraySize(12).SetFormat(EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage
					| ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy);
			ASSERT_TRUE(GDynamicRHI->RHIIsTextureSupported(Desc));
			auto Cubes = GDynamicRHI->RHICreateTexture(Cmd, Desc);
			const auto Readback = [&](const char* Name, int32 Width, ETextureCreateFlags Usage) {
				return GDynamicRHI->RHICreateTexture(Cmd, FRHITextureCreateDesc::Create2D(Name, Width, 1,
					EPixelFormat::RGBA16_FLOAT).SetFlags(Usage | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			};
			auto Copy = Readback("FaceCopy", 1, ETextureCreateFlags::DestinationCopy);
			auto Samples = Readback("CubeSamples", 6, ETextureCreateFlags::Storage);

			// Red base and green lower level on all faces. Only +Z of cube 1 becomes HDR blue.
			using FPixel = std::array<uint16, 4>;
			constexpr FPixel Red{0x3c00, 0, 0, 0x3c00}, Green{0, 0x3c00, 0, 0x3c00}, Blue{0, 0, 0x4000, 0x3c00};
			const std::array Base{Red, Red, Red, Red};
			for (uint32 Layer = 0; Layer < 12; ++Layer)
			{
				Cmd.UpdateTexture2D(Cubes, 0, Layer, {0, 0, 0, 0, 2, 2}, 16, std::as_bytes(std::span(Base)));
				Cmd.UpdateTexture2D(Cubes, 1, Layer, {0, 0, 0, 0, 1, 1}, 8, std::as_bytes(std::span(Green)));
			}
			Cmd.Transition({Cubes, ERHIAccess::TransferWrite, ERHIAccess::ComputeShaderRead});
			const FRHITextureSubresourceRange Face{ERHITextureAspect::Color, 1, 1, 10, 1};
			auto Write = Cmd.CreateUnorderedAccessView(Cubes, FRHIViewDesc::CreateTextureUAV()
				.SetDimension(ERHITextureViewDimension::Texture2D).SetMipLevel(1).SetArrayRange(10, 1));
			const auto Dispatch = [&](uint32 Index, const auto& Bindings) {
				auto Shader = GDynamicRHI->RHICreateShader(Compiled.CompiledShaders[Index]);
				FComputePipelineStateInitializer Init;
				Init.ComputeShader = Shader;
				auto Pipeline = GDynamicRHI->RHICreateComputePipelineState("CubeArray", Init);
				ASSERT_TRUE(Pipeline);
				Cmd.SetComputePipelineState(*Pipeline);
				Cmd.SetShaderParameters(Shader, Bindings);
				Cmd.Dispatch(1, 1, 1);
			};
			Cmd.TransitionInternal({Cubes, Face, ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderReadWrite});
			Dispatch(0, std::array{FRHIShaderParameterResource{.Resource = Write, .BindingIndex = ReflectedSlot(Compiled, 0, "Output"), .Type = ERHIBindingType::StorageImage}});
			Cmd.TransitionInternal({Cubes, Face, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::TransferRead});
			Cmd.Transition({Copy, ERHIAccess::Discard, ERHIAccess::TransferWrite});
			Cmd.CopyTexture(Cubes, Copy, std::array{FRHITextureCopyRegion{
				.SourceMip = 1, .SourceFirstArrayLayer = 10, .Extent = {1, 1, 1}}});
			Cmd.TransitionInternal({Cubes, Face, ERHIAccess::TransferRead, ERHIAccess::ComputeShaderRead});
			Cmd.Transition({Samples, ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite});
			auto Array = Cmd.CreateShaderResourceView(Cubes, FRHIViewDesc::CreateTextureSRV());
			auto Subarray = Cmd.CreateShaderResourceView(Cubes, FRHIViewDesc::CreateTextureSRV().SetMipLevel(1).SetArrayRange(1, 1));
			auto Second = Cmd.CreateShaderResourceView(Cubes, FRHIViewDesc::CreateTextureSRV()
				.SetDimension(ERHITextureViewDimension::TextureCube).SetMipLevel(1).SetArrayRange(1, 1));
			auto Sampler = GDynamicRHI->RHICreateSampler(FRHISamplerDesc{});
			auto Output = Cmd.CreateUnorderedAccessView(Samples, FRHIViewDesc::CreateTextureUAV());
			Dispatch(1, std::array{
				FRHIShaderParameterResource{.Resource = Output, .BindingIndex = ReflectedSlot(Compiled, 1, "Output"), .Type = ERHIBindingType::StorageImage},
				FRHIShaderParameterResource{.Resource = Array, .BindingIndex = ReflectedSlot(Compiled, 1, "Cubes"), .Type = ERHIBindingType::Texture},
				FRHIShaderParameterResource{.Resource = Second, .BindingIndex = ReflectedSlot(Compiled, 1, "Second"), .Type = ERHIBindingType::Texture},
				FRHIShaderParameterResource{.Resource = Sampler, .BindingIndex = ReflectedSlot(Compiled, 1, "Point"), .Type = ERHIBindingType::Sampler},
				FRHIShaderParameterResource{.Resource = Subarray, .BindingIndex = ReflectedSlot(Compiled, 1, "Subarray"), .Type = ERHIBindingType::Texture}});

			const auto CheckPixels = [&](FRHITexture* Texture, const auto& Expected) {
				FByteBuffer Bytes;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Texture, 0, 0, Bytes));
				const auto Reference = std::as_bytes(std::span(Expected));
				EXPECT_EQ(Bytes, FByteBuffer(Reference.begin(), Reference.end()));
			};
			CheckPixels(Copy, Blue);
			CheckPixels(Samples, std::array{Green, Red, Green, Blue, Blue, Blue});
		});
	}

	TEST_F(FVulkanThreadedTextureSamplingTests,
		PublicTexture3DSamplingAndStorageWrites)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		const FShaderCompilerOutput Compiled = FSlangShaderCompiler().Compile(
			(std::filesystem::path(DURIN_TEST_DATA_DIR)
				/ "VolumeTextureCompute.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 1u);
		const FShaderCode& CompiledShader = Compiled.CompiledShaders[0];

		VulkanRHI::RunVulkanTestFrame([&] {
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();

			FShaderRHIRef Shader = GDynamicRHI->RHICreateShader(CompiledShader);
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader;
			FComputePipelineStateRHIRef Pipeline =
				GDynamicRHI->RHICreateComputePipelineState("VolumeTextureCompute", Initializer);
			ASSERT_TRUE(Shader && Pipeline);
			const FRHIMemoryStatistics MemoryBefore =
				GDynamicRHI->RHIGetMemoryStatistics();

			const FRHITextureCreateDesc InputDesc = FRHITextureCreateDesc::Create3D(
				"SampledVolume").SetExtent(1, 1).SetDepth(2)
				.SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource);
			const FRHITextureCreateDesc StorageDesc = FRHITextureCreateDesc::Create3D(
				"StorageVolume").SetExtent(2, 1).SetDepth(1)
				.SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::Storage | ETextureCreateFlags::SourceCopy);
			const FRHITextureCreateDesc OutputDesc = FRHITextureCreateDesc::Create2D(
				"VolumeOutput", 2, 1, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::Storage | ETextureCreateFlags::CPUReadback
					| ETextureCreateFlags::ShaderResource);
			FTextureRHIRef Input = GDynamicRHI->RHICreateTexture(Commands, InputDesc);
			FTextureRHIRef Storage = GDynamicRHI->RHICreateTexture(Commands, StorageDesc);
			FTextureRHIRef Output = GDynamicRHI->RHICreateTexture(Commands, OutputDesc);
			FTextureRHIRef StorageReadback = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("StorageVolumeReadback", 2, 1,
					EPixelFormat::RGBA8_UNORM).SetFlags(
						ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback
						| ETextureCreateFlags::ShaderResource));
			ASSERT_TRUE(Input && Storage && Output && StorageReadback);
			const std::array<uint8, 8> Source{
				255, 0, 0, 255, 0, 0, 255, 255};
			EXPECT_GE(Input->GetBackendAllocationBytes(), Source.size());
			Commands.UpdateTexture3D(Input, 0,
				FUpdateTextureRegion3D(0, 0, 0, 0, 0, 0, 1, 1, 2),
				4, 4, std::as_bytes(std::span{Source}));
			Commands.Transition({Input, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			auto InputView = Commands.CreateShaderResourceView(Input, FRHIViewDesc::CreateTextureSRV());
			auto StorageView = Commands.CreateUnorderedAccessView(Storage, FRHIViewDesc::CreateTextureUAV());
			auto OutputView = Commands.CreateUnorderedAccessView(Output, FRHIViewDesc::CreateTextureUAV());
			FSamplerRHIRef Sampler = GDynamicRHI->RHICreateSampler(FRHISamplerDesc{});
			ASSERT_TRUE(InputView && StorageView && OutputView && Sampler);
			const FRHITextureSubresourceRange Whole{
				ERHITextureAspect::Color, 0, 1, 0, 1};
			Commands.Transition(std::array{
				FRHITransitionInfo{Input, Whole, ERHIAccess::GraphicsShaderRead,
					ERHIAccess::ComputeShaderRead},
				FRHITransitionInfo{Storage, Whole, ERHIAccess::Discard,
					ERHIAccess::ComputeShaderReadWrite},
				FRHITransitionInfo{Output, Whole, ERHIAccess::Discard,
					ERHIAccess::ComputeShaderReadWrite}});
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.SetComputePipelineState(*Pipeline);
			std::array Parameters{
				FRHIShaderParameterResource{.Resource = InputView.GetReference(),
					.SetIndex = 0, .BindingIndex = 0, .Type = ERHIBindingType::Texture},
				FRHIShaderParameterResource{.Resource = Sampler.GetReference(),
					.SetIndex = 0, .BindingIndex = 1, .Type = ERHIBindingType::Sampler},
				FRHIShaderParameterResource{.Resource = StorageView.GetReference(),
					.SetIndex = 0, .BindingIndex = 2, .Type = ERHIBindingType::StorageImage},
				FRHIShaderParameterResource{.Resource = OutputView.GetReference(),
					.SetIndex = 0, .BindingIndex = 3, .Type = ERHIBindingType::StorageImage}};
			Commands.SetShaderParameters(Shader, Parameters);
			Commands.Dispatch(2, 1, 1);
			Commands.Transition(std::array{
				FRHITransitionInfo{Output, Whole, ERHIAccess::ComputeShaderReadWrite,
					ERHIAccess::GraphicsShaderRead},
				FRHITransitionInfo{Storage, Whole, ERHIAccess::ComputeShaderReadWrite,
					ERHIAccess::TransferRead},
				FRHITransitionInfo{StorageReadback, Whole, ERHIAccess::Discard,
					ERHIAccess::TransferWrite}});
			Commands.CopyTexture(Storage, StorageReadback,
				std::array{FRHITextureCopyRegion{.Extent = {2, 1, 1}}});
			Commands.Transition({StorageReadback, Whole, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			Durin::FByteBuffer OutputBytes;
			Durin::FByteBuffer StorageBytes;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, OutputBytes));
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
				Commands, StorageReadback, 0, 0, StorageBytes));
			const auto ExpectedSourceBytes = std::as_bytes(std::span{Source});
			EXPECT_EQ(OutputBytes, (Durin::FByteBuffer(
				ExpectedSourceBytes.begin(), ExpectedSourceBytes.end())));
			EXPECT_EQ(StorageBytes, OutputBytes);
			const FRHIMemoryStatistics MemoryAfter =
				GDynamicRHI->RHIGetMemoryStatistics();
			EXPECT_GE(MemoryAfter.UploadBytes - MemoryBefore.UploadBytes, Source.size());
		});
	}

	TEST_F(FVulkanThreadedTextureSamplingTests,
		VolumetricCloudDeterministicInputsUploadAndSample)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		const FShaderCompilerOutput Compiled = FSlangShaderCompiler().Compile(
			(std::filesystem::path(DURIN_TEST_DATA_DIR)
				/ "VolumetricCloudFixture.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 1u);
		const FShaderCode& CompiledShader = Compiled.CompiledShaders[0];

		VulkanRHI::RunVulkanTestFrame([&] {
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();

			FShaderRHIRef Shader = GDynamicRHI->RHICreateShader(CompiledShader);
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader;
			FComputePipelineStateRHIRef Pipeline =
				GDynamicRHI->RHICreateComputePipelineState(
					"VolumetricCloudFixture", Initializer);
			ASSERT_TRUE(Shader && Pipeline);

			auto MakeDeterministicBytes = [](uint32 Width, uint32 Height,
				uint32 Depth, uint8 Seed) {
				Durin::FByteBuffer Bytes(
					static_cast<size_t>(Width) * Height * Depth);
				for (uint32 Z = 0; Z < Depth; ++Z)
					for (uint32 Y = 0; Y < Height; ++Y)
						for (uint32 X = 0; X < Width; ++X)
						{
							Bytes[(static_cast<size_t>(Z) * Height + Y)
								* Width + X] = static_cast<std::byte>(
								Seed + X * 3u + Y * 5u + Z * 7u);
						}
				return Bytes;
			};
			auto MakeVolume = [&](const char* Name, uint32 Size,
				const Durin::FByteBuffer& Bytes) {
				const FRHITextureCreateDesc Desc =
					FRHITextureCreateDesc::Create3D(Name)
						.SetExtent(Size, Size).SetDepth(Size)
						.SetFormat(EPixelFormat::R8_UNORM)
						.SetFlags(ETextureCreateFlags::ShaderResource);
				FTextureRHIRef Texture =
					GDynamicRHI->RHICreateTexture(Commands, Desc);
				if (Texture)
				{
					Commands.UpdateTexture3D(Texture, 0,
						FUpdateTextureRegion3D(
							0, 0, 0, 0, 0, 0, Size, Size, Size),
						Size, Size * Size, Bytes);
					Commands.Transition({Texture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
				}
				return Texture;
			};
			const Durin::FByteBuffer BaseBytes =
				MakeDeterministicBytes(64, 64, 64, 11);
			const Durin::FByteBuffer DetailBytes =
				MakeDeterministicBytes(32, 32, 32, 29);
			const Durin::FByteBuffer WeatherBytes =
				MakeDeterministicBytes(64, 64, 1, 47);
			FTextureRHIRef Base = MakeVolume(
				"CloudFixtureBase", 64, BaseBytes);
			FTextureRHIRef Detail = MakeVolume(
				"CloudFixtureDetail", 32, DetailBytes);
			FTextureRHIRef Weather = GDynamicRHI->RHICreateTexture(
				Commands, FRHITextureCreateDesc::Create2D(
					"CloudFixtureWeather", 64, 64, EPixelFormat::R8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource));
			FTextureRHIRef Output = GDynamicRHI->RHICreateTexture(
				Commands, FRHITextureCreateDesc::Create2D(
					"CloudFixtureOutput", 2, 1, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::Storage
						| ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Base && Detail && Weather && Output);
			Commands.UpdateTexture2D(Weather, 0, 0,
				FUpdateTextureRegion2D(0, 0, 0, 0, 64, 64), 64,
				WeatherBytes);
			Commands.Transition({Weather, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});

			auto BaseView = Commands.CreateShaderResourceView(Base, FRHIViewDesc::CreateTextureSRV());
			auto DetailView = Commands.CreateShaderResourceView(Detail, FRHIViewDesc::CreateTextureSRV());
			auto WeatherView = Commands.CreateShaderResourceView(Weather, FRHIViewDesc::CreateTextureSRV());
			auto OutputView = Commands.CreateUnorderedAccessView(Output, FRHIViewDesc::CreateTextureUAV());
			FSamplerRHIRef Sampler =
				GDynamicRHI->RHICreateSampler(FRHISamplerDesc::PointClamp());
			ASSERT_TRUE(BaseView && DetailView && WeatherView
				&& OutputView && Sampler);

			const FRHITextureSubresourceRange Whole{
				ERHITextureAspect::Color, 0, 1, 0, 1};
			Commands.Transition(std::array{
				FRHITransitionInfo{Base, Whole,
					ERHIAccess::GraphicsShaderRead,
					ERHIAccess::ComputeShaderRead},
				FRHITransitionInfo{Detail, Whole,
					ERHIAccess::GraphicsShaderRead,
					ERHIAccess::ComputeShaderRead},
				FRHITransitionInfo{Weather, Whole,
					ERHIAccess::GraphicsShaderRead,
					ERHIAccess::ComputeShaderRead},
				FRHITransitionInfo{Output, Whole, ERHIAccess::Discard,
					ERHIAccess::ComputeShaderReadWrite}});
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.SetComputePipelineState(*Pipeline);
			std::array Parameters{
				FRHIShaderParameterResource{.Resource = BaseView.GetReference(),
					.SetIndex = 0, .BindingIndex = 0,
					.Type = ERHIBindingType::Texture},
				FRHIShaderParameterResource{.Resource = DetailView.GetReference(),
					.SetIndex = 0, .BindingIndex = 1,
					.Type = ERHIBindingType::Texture},
				FRHIShaderParameterResource{.Resource = WeatherView.GetReference(),
					.SetIndex = 0, .BindingIndex = 2,
					.Type = ERHIBindingType::Texture},
				FRHIShaderParameterResource{.Resource = Sampler.GetReference(),
					.SetIndex = 0, .BindingIndex = 3,
					.Type = ERHIBindingType::Sampler},
				FRHIShaderParameterResource{.Resource = OutputView.GetReference(),
					.SetIndex = 0, .BindingIndex = 4,
					.Type = ERHIBindingType::StorageImage}};
			Commands.SetShaderParameters(Shader, Parameters);
			Commands.Dispatch(2, 1, 1);
			Commands.Transition(std::array{
				FRHITransitionInfo{Base, Whole,
					ERHIAccess::ComputeShaderRead,
					ERHIAccess::GraphicsShaderRead},
				FRHITransitionInfo{Detail, Whole,
					ERHIAccess::ComputeShaderRead,
					ERHIAccess::GraphicsShaderRead},
				FRHITransitionInfo{Weather, Whole,
					ERHIAccess::ComputeShaderRead,
					ERHIAccess::GraphicsShaderRead},
				FRHITransitionInfo{Output, Whole,
					ERHIAccess::ComputeShaderReadWrite,
					ERHIAccess::GraphicsShaderRead}});
			Durin::FByteBuffer Actual;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
				Commands, Output, 0, 0, Actual));
			EXPECT_EQ(Actual, (Durin::FByteBuffer{
				std::byte{123}, std::byte{213}, std::byte{255}, std::byte{255},
				std::byte{91}, std::byte{69}, std::byte{95}, std::byte{255}}));
		});
	}

	TEST_F(FVulkanValidationTests, DualUseTextureBindsStorageThenSampled)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"VertexMain", "StorageMain", "SampleMain", "StoreWordMain", "ReadWordMain"};
		Options.Frequencies = {EShaderFrequency::Vertex,
			EShaderFrequency::Fragment, EShaderFrequency::Fragment, EShaderFrequency::Fragment, EShaderFrequency::Fragment};
		const FShaderCompilerOutput Compiled = FSlangShaderCompiler().Compile(
			(std::filesystem::path(DURIN_TEST_DATA_DIR) / "DualUseTexture.slang").string(),
			Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 5u);

		VulkanRHI::RunVulkanTestFrame([&] {
			const auto& Backend = VulkanRHI::FVulkanDynamicRHI::Get();
			ASSERT_TRUE(Backend.GetDiagnosticAvailability().bValidationLayerActive);
			ASSERT_TRUE(Backend.GetDiagnosticAvailability().bMessengerActive);
			bool bFragmentStoresSupported = false;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
				VkPhysicalDeviceFeatures Features{};
				vkGetPhysicalDeviceFeatures(
					Durin::GetDynamicRHI<VulkanRHI::IVulkanDynamicRHI>()->RHIGetVkPhysicalDevice(),
					&Features);
				bFragmentStoresSupported = Features.fragmentStoresAndAtomics == VK_TRUE;
			});
			if (!bFragmentStoresSupported)
				GTEST_SKIP() << "The physical device does not support fragment storage writes.";
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();
			auto MakeShader = [&](uint32 Index) {
				const FShaderCode& Shader = Compiled.CompiledShaders[Index];

				return GDynamicRHI->RHICreateShader(Shader);
			};
			FShaderRHIRef Vertex = MakeShader(0);
			FShaderRHIRef StorageFragment = MakeShader(1);
			FShaderRHIRef SampleFragment = MakeShader(2);
			FVertexDeclarationRHIRef VertexDeclaration =
				GDynamicRHI->RHICreateVertexDeclaration({});
			ASSERT_TRUE(Vertex && StorageFragment && SampleFragment && VertexDeclaration);

			FRHIRenderTargetLayout Layout;
			Layout.NumColorRenderTargets = 1;
			auto& Attachment = Layout.ColorAttachments[0].RenderTarget;
			Attachment.Format = EPixelFormat::RGBA8_UNORM;
			Attachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
			Attachment.StoreAction = ERHIRenderTargetStoreAction::Store;
			auto MakePipeline = [&](FRHIShader* Fragment,
				const char* Name, ERHIColorWriteMask Mask = ERHIColorWriteMask::All) {
				FGraphicsPipelineStateInitializer Initializer;
				Initializer.RenderTargetLayout = Layout;
				Initializer.BlendState = RHICreateBlendState({FRHIColorBlendState{.ColorWriteMask = Mask}});
				Initializer.BoundShaders = {Vertex, Fragment};
				Initializer.VertexDeclaration = VertexDeclaration;
				return GDynamicRHI->RHICreateGraphicsPipelineState(Name, Initializer);
			};
			FGraphicsPipelineStateRHIRef StoragePipeline = MakePipeline(
				StorageFragment, "DualUseStoragePipeline");
			FGraphicsPipelineStateRHIRef SamplePipeline = MakePipeline(
				SampleFragment, "DualUseSamplePipeline");
			ASSERT_TRUE(StoragePipeline && SamplePipeline);

			FTextureRHIRef DualUse = RHICreateTexture(
				FRHITextureCreateDesc::Create2D("DualUseTexture", 4, 4,
					EPixelFormat::RGBA8_UNORM).SetFlags(
					ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage));
			ASSERT_TRUE(DualUse);
			auto StorageView = Commands.CreateUnorderedAccessView(DualUse, FRHIViewDesc::CreateTextureUAV());
			auto SampleView = Commands.CreateShaderResourceView(DualUse, FRHIViewDesc::CreateTextureSRV());
			TRefCountPtr<FRHISampler> Sampler =
				GDynamicRHI->RHICreateSampler(FRHISamplerDesc{});
			ASSERT_TRUE(StorageView && SampleView && Sampler);

			auto MakeTarget = [&](const char* Name, bool bReadback) {
				ETextureCreateFlags Flags = ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::ShaderResource;
				if (bReadback) Flags |= ETextureCreateFlags::CPUReadback;
				return RHICreateTexture(FRHITextureCreateDesc::Create2D(
					Name, 4, 4, EPixelFormat::RGBA8_UNORM).SetFlags(Flags));
			};
			FTextureRHIRef StorageTarget0 = MakeTarget("DualUseStorageTarget0", false);
			FTextureRHIRef SampleTarget = MakeTarget("DualUseSampleTarget", true);
			FTextureRHIRef StorageTarget1 = MakeTarget("DualUseStorageTarget1", false);
			ASSERT_TRUE(StorageTarget0 && SampleTarget && StorageTarget1);

			auto RecordDraw = [&](FRHIGraphicsPipelineState* Pipeline, FRHIShader* Shader,
				FRHIView* View, ERHIBindingType Type, uint32 Left) {
				Commands.SetGraphicsPipelineState(*Pipeline);
				Commands.SetViewport(float(Left), 0, 0, 4, 4, 1);
				Commands.SetScissor(float(Left), 0, float(4 - Left), 4);
				std::array Image{FRHIShaderParameterResource{
					.Resource = View, .SetIndex = 0, .BindingIndex = Type == ERHIBindingType::Texture ? 0u : 2u,
					.ArrayElement = 0, .Type = Type}};
				Commands.SetShaderParameters(Shader, Image);
				if (Type == ERHIBindingType::Texture)
				{
					std::array SamplerParameter{FRHIShaderParameterResource{
						.Resource = Sampler.GetReference(), .SetIndex = 0,
						.BindingIndex = 1, .ArrayElement = 0,
						.Type = ERHIBindingType::Sampler}};
					Commands.SetShaderParameters(Shader, SamplerParameter);
				}
				Commands.Draw({.VertexCount = 3});
			};
			auto Draw = [&](FRHITexture* Target, FRHIGraphicsPipelineState* Pipeline,
				FRHIShader* Shader, FRHIView* View, ERHIBindingType Type) {
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout = Layout;
				Pass.ColorRenderTargets[0] = Target;
				Commands.Transition({Pass.ColorRenderTargets[0],
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, "DualUseDescriptorPass");
				RecordDraw(Pipeline, Shader, View, Type, 0);
				Commands.EndRenderPass();
			};

			const FRHITextureSubresourceRange Whole{
				ERHITextureAspect::Color, 0, 1, 0, 1};
			Commands.Transition({DualUse, Whole, ERHIAccess::Discard, ERHIAccess::GraphicsShaderReadWrite});
			Draw(StorageTarget0, StoragePipeline, StorageFragment, StorageView,
				ERHIBindingType::StorageImage);
			Commands.Transition({DualUse, Whole, ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderRead});
			Draw(SampleTarget, SamplePipeline, SampleFragment, SampleView,
				ERHIBindingType::Texture);
			Commands.Transition({DualUse, Whole, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderReadWrite});
			Draw(StorageTarget1, StoragePipeline, StorageFragment, StorageView,
				ERHIBindingType::StorageImage);

			Durin::FByteBuffer Pixels;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
				Commands, SampleTarget, 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 64u);
			EXPECT_NEAR(std::to_integer<uint8>(Pixels[0]), 64, 1);
			EXPECT_NEAR(std::to_integer<uint8>(Pixels[1]), 128, 1);
			EXPECT_NEAR(std::to_integer<uint8>(Pixels[2]), 191, 1);
			EXPECT_EQ(Pixels[3], std::byte{255});
			// Exercise the same descriptors through two graph-owned raster draws.
			// Red in the left half proves the first draw survived the second pass load.
			Attachment = MakeRDGAttachmentLayout(EPixelFormat::RGBA8_UNORM,
				ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Clear);
			Commands.Transition({StorageTarget0.GetReference(),
				ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::GraphicsShaderRead});
			const auto SeedView = Commands.CreateShaderResourceView(StorageTarget0, FRHIViewDesc::CreateTextureSRV());
			const auto FirstSample = MakePipeline(SampleFragment, "FirstSample", ERHIColorWriteMask::Red);
			const auto FirstStore = MakePipeline(StorageFragment, "FirstStore", ERHIColorWriteMask::Red);
			const auto SecondSample = MakePipeline(SampleFragment, "SecondSample");
			ASSERT_TRUE(SeedView && FirstSample && FirstStore && SecondSample);
			for (bool bWriteInput : {false, true})
			{
				SCOPED_TRACE(bWriteInput);
				const auto Input = bWriteInput ? RHICreateTexture(FRHITextureCreateDesc::Create2D("DrawProducedInput", 4, 4,
					EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage)) : DualUse;
				ASSERT_TRUE(Input);
				const auto ReadView = Commands.CreateShaderResourceView(Input, FRHIViewDesc::CreateTextureSRV());
				const auto WriteView = Commands.CreateUnorderedAccessView(Input, FRHIViewDesc::CreateTextureUAV());
				ASSERT_TRUE(ReadView && WriteView);
				const auto Output = MakeTarget("RasterOutput", true);
				FRDGBuilder Graph;
				Graph.BeginCapture();
				const auto Color = Graph.RegisterExternalTexture(Output, "Output", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
				const auto Sampled = Graph.RegisterExternalTexture(Input, "Input", bWriteInput ? ERHIAccess::Discard
					: ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderRead);
				auto First = Graph.AllocParameters<FRasterSamplingParameters>();
				First->RenderTargets[0] = {Color, Whole, ERHIRenderTargetLoadAction::Clear};
				if (bWriteInput)
					First->Image = {Sampled, Whole, ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true};
				else
					First->Image = {Graph.RegisterExternalTexture(StorageTarget0, "Seed", ERHIAccess::GraphicsShaderRead,
						ERHIAccess::GraphicsShaderRead), Whole, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
				Graph.AddRasterPass("FirstDraw", First, [&](FRHICommandListImmediate&) {
					if (bWriteInput) RecordDraw(FirstStore, StorageFragment, WriteView, ERHIBindingType::StorageImage, 0);
					else RecordDraw(FirstSample, SampleFragment, SeedView, ERHIBindingType::Texture, 0);
				});
				auto Second = Graph.AllocParameters<FRasterSamplingParameters>();
				Second->RenderTargets[0] = {Color, Whole, ERHIRenderTargetLoadAction::Load};
				Second->Image = {Sampled, Whole, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
				Graph.AddRasterPass("SecondDraw", Second, [&](FRHICommandListImmediate&) {
					RecordDraw(SecondSample, SampleFragment, ReadView, ERHIBindingType::Texture, 2);
				});
				Graph.Execute(Commands);
				ASSERT_EQ(Graph.GetPasses().size(), 2u);
				EXPECT_EQ(Graph.GetPasses()[0].bRasterEnd, bWriteInput);
				EXPECT_EQ(Graph.GetPasses()[1].bRasterBegin, bWriteInput);
				const auto Capture = Graph.Capture();
				const auto Resource = std::ranges::find(Capture.Resources, "Input", &FRDGResourceCapture::Name);
				ASSERT_NE(Resource, Capture.Resources.end());
				const uint32 Prologue = bWriteInput ? 1u : 0u;
				EXPECT_EQ(std::ranges::count_if(Capture.Transitions, [&](const auto& Event) {
					return Event.ResourceId == Resource->ResourceId
						&& Event.PassIndex == Prologue && Event.After == ERHIAccess::GraphicsShaderRead;
				}), 1);
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Pixels));
				ASSERT_EQ(Pixels.size(), 64u);
				for (size_t Offset = 0; Offset < Pixels.size(); Offset += 4)
				{
					const bool bRight = (Offset / 4) % 4 >= 2;
					EXPECT_NEAR(std::to_integer<uint8>(Pixels[Offset]), 64, 1);
					EXPECT_NEAR(std::to_integer<uint8>(Pixels[Offset + 1]), bRight ? 128 : 0, 1);
					EXPECT_NEAR(std::to_integer<uint8>(Pixels[Offset + 2]), bRight ? 191 : 0, 1);
				}
			}
			const auto StoreWord = MakeShader(3);
			const auto ReadWord = MakeShader(4);
			ASSERT_TRUE(StoreWord && ReadWord);
			const auto StorePSO = MakePipeline(StoreWord, "StoreWord");
			const auto ReadPSO = MakePipeline(ReadWord, "ReadWord");
			ASSERT_TRUE(StorePSO && ReadPSO);
			for (bool bOverlap : {false, true})
			{
				SCOPED_TRACE(bOverlap);
				const auto Output = MakeTarget("RasterBufferOutput", true);
				ASSERT_TRUE(Output);
				FRDGBuilder Graph;
				const auto Color = Graph.RegisterExternalTexture(Output, "Color", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
				const auto Backing = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create("Words", 1536, 4, EBufferUsageFlags::StructuredBuffer
					| EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::DestinationCopy));
				ASSERT_TRUE(Backing);
				const auto Words = Graph.RegisterExternalBuffer(Backing, "Words", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
				std::array<uint32, 384> Initial;
				Initial.fill(32);
				Initial[320] = 96;
				Graph.QueueBufferUpload(Words, 0, std::as_bytes(std::span{Initial}));
				auto AddDraw = [&](bool bStore, uint64 Offset, uint64 Size, float Left) {
					auto P = Graph.AllocParameters<FRasterBufferParameters>();
					P->RenderTargets[0] = {Color, Whole, bStore ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
					P->Words = {Words, Offset, Size, bStore ? ERDGUse::ReadWrite : ERDGUse::Read,
						bStore ? ERHIAccess::GraphicsShaderReadWrite : ERHIAccess::GraphicsShaderRead};
					Graph.AddRasterPass(bStore ? "Store" : "Read", P, [&, bStore, Left](FRHICommandListImmediate& List, const FRasterBufferParameters& Params) {
						List.SetGraphicsPipelineState(*(bStore ? StorePSO : ReadPSO));
						List.SetViewport(Left, 0, 0, 4, 4, 1);
						List.SetScissor(Left, 0, 4 - Left, 4);
						const auto Type = bStore ? ERHIBindingType::BufferUAV : ERHIBindingType::BufferSRV;
						const auto Range = Params.Words.Binding.GetRange();
						const auto View = CreateShaderBufferView(List, Params.Words.Binding.GetBuffer()->GetRHI(), Type, Range.Offset, Range.Size);
						List.SetShaderParameters(bStore ? StoreWord : ReadWord, std::array{FRHIShaderParameterResource{
							.Resource = View, .SetIndex = 0, .BindingIndex = bStore ? 3u : 4u, .Type = Type}});
						List.Draw({.VertexCount = 3});
					});
				};
				AddDraw(true, 256, 512, 0);
				AddDraw(false, bOverlap ? 512 : 768, 512, 2);
				AddDraw(false, 1280, 256, 3);
				Graph.Execute(Commands);
				const auto& Passes = Graph.GetPasses();
				ASSERT_GE(Passes.size(), 3u);
				EXPECT_TRUE(Passes[Passes.size() - 3].bRasterEnd);
				EXPECT_TRUE(Passes[Passes.size() - 2].bRasterBegin);
				EXPECT_FALSE(Passes[Passes.size() - 2].bRasterEnd);
				EXPECT_FALSE(Passes.back().bRasterBegin);
				EXPECT_TRUE(Passes.back().bRasterEnd);
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Pixels));
				ASSERT_EQ(Pixels.size(), 64u);
				for (size_t Offset = 0; Offset < Pixels.size(); Offset += 4)
				{
					const auto Column = (Offset / 4) % 4;
					const bool bRight = Column >= 2;
					EXPECT_EQ(std::to_integer<uint8>(Pixels[Offset]), bRight ? 0 : 255);
					EXPECT_EQ(std::to_integer<uint8>(Pixels[Offset + 1]), Column == 3 ? 96 : (bRight ? (bOverlap ? 224 : 32) : 0));
					EXPECT_EQ(Pixels[Offset + 2], std::byte{0});
					EXPECT_EQ(Pixels[Offset + 3], std::byte{255});
				}
			}
		});
		EXPECT_EQ(VulkanRHI::FVulkanDynamicRHI::Get().GetDebugMessageStatistics().ErrorCount, 0u);
	}
}
