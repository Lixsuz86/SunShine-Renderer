#include "vulkan_rhi_texture.hpp"
#include "backend/vulkan/vulkan_context.hpp"
#include "sunshine/error.hpp"
#include <cstring>

namespace Sunshine::Vulkan {

VulkanRHITexture::VulkanRHITexture(VulkanContext& context, const RHI::TextureDesc& desc, const void* initialData)
    : m_context(context), m_desc(desc) 
{
    VkDevice device = m_context.GetDevice();

    bool isDepth = (desc.format == RHI::TextureFormat::D32_FLOAT || desc.format == RHI::TextureFormat::D24_UNORM_S8_UINT);
    VkFormat vkFormat = VK_FORMAT_R8G8B8A8_UNORM;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImageAspectFlags aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    uint32_t bytesPerPixel = 4;

    if (desc.format == RHI::TextureFormat::RGBA8_SRGB) {
        vkFormat = VK_FORMAT_R8G8B8A8_SRGB;
        bytesPerPixel = 4;
    } else if (desc.format == RHI::TextureFormat::RGBA16_FLOAT) {
        vkFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        bytesPerPixel = 8;
    } else if (desc.format == RHI::TextureFormat::RGBA32_FLOAT) {
        vkFormat = VK_FORMAT_R32G32B32A32_SFLOAT;
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        bytesPerPixel = 16;
    } else if (desc.format == RHI::TextureFormat::D32_FLOAT) {
        vkFormat = VK_FORMAT_D32_SFLOAT;
        usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        bytesPerPixel = 4;
    } else if (desc.format == RHI::TextureFormat::D24_UNORM_S8_UINT) {
        vkFormat = VK_FORMAT_D24_UNORM_S8_UINT;
        usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        bytesPerPixel = 4;
    }

    if (desc.isRenderTarget && !isDepth) {
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if (desc.isStorage && !isDepth) {
        usage |= VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    }

    uint32_t layerCount = 1;
    if (desc.type == RHI::TextureType::TextureCube) {
        layerCount = 6;
    } else if (desc.type == RHI::TextureType::Texture2DArray) {
        layerCount = std::max(1u, desc.arrayLayers);
    }
    uint32_t mipLevels = std::max(1u, desc.mipLevels);

    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    if (desc.type == RHI::TextureType::TextureCube) {
        imageInfo.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    }
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.extent.width = desc.width;
    imageInfo.extent.height = desc.height;
    imageInfo.extent.depth = 1;
    imageInfo.mipLevels = mipLevels;
    imageInfo.arrayLayers = layerCount;
    imageInfo.format = vkFormat;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    imageInfo.usage = usage;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;

    VK_CHECK(vkCreateImage(device, &imageInfo, nullptr, &m_image));

    VkMemoryRequirements memRequirements;
    vkGetImageMemoryRequirements(device, m_image, &memRequirements);

    VkMemoryAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocInfo.allocationSize = memRequirements.size;
    allocInfo.memoryTypeIndex = FindMemoryType(memRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    VK_CHECK(vkAllocateMemory(device, &allocInfo, nullptr, &m_memory));
    VK_CHECK(vkBindImageMemory(device, m_image, m_memory, 0));

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = m_image;
    if (desc.type == RHI::TextureType::TextureCube) {
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
    } else if (desc.type == RHI::TextureType::Texture2DArray) {
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    } else {
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    }
    viewInfo.format = vkFormat;
    viewInfo.subresourceRange.aspectMask = aspectMask;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = mipLevels;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = layerCount;

    VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &m_imageView));

    if (initialData && !isDepth) {
        std::vector<VkBufferImageCopy> copyRegions;
        VkDeviceSize currentOffset = 0;

        for (uint32_t mip = 0; mip < mipLevels; ++mip) {
            uint32_t mipW = std::max(1u, desc.width >> mip);
            uint32_t mipH = std::max(1u, desc.height >> mip);
            VkDeviceSize mipFaceSize = static_cast<VkDeviceSize>(mipW) * mipH * bytesPerPixel;

            for (uint32_t layer = 0; layer < layerCount; ++layer) {
                VkBufferImageCopy region{};
                region.bufferOffset = currentOffset;
                region.bufferRowLength = 0;
                region.bufferImageHeight = 0;
                region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                region.imageSubresource.mipLevel = mip;
                region.imageSubresource.baseArrayLayer = layer;
                region.imageSubresource.layerCount = 1;
                region.imageOffset = {0, 0, 0};
                region.imageExtent = {mipW, mipH, 1};

                copyRegions.push_back(region);
                currentOffset += mipFaceSize;
            }
        }

        VkDeviceSize totalImageSize = currentOffset;

        // Create CPU staging buffer
        VkBuffer stagingBuffer;
        VkDeviceMemory stagingBufferMemory;

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = totalImageSize;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VK_CHECK(vkCreateBuffer(device, &bufferInfo, nullptr, &stagingBuffer));

        VkMemoryRequirements stagingMemReq;
        vkGetBufferMemoryRequirements(device, stagingBuffer, &stagingMemReq);

        VkMemoryAllocateInfo stagingAlloc{};
        stagingAlloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        stagingAlloc.allocationSize = stagingMemReq.size;
        stagingAlloc.memoryTypeIndex = FindMemoryType(stagingMemReq.memoryTypeBits, 
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK_CHECK(vkAllocateMemory(device, &stagingAlloc, nullptr, &stagingBufferMemory));
        VK_CHECK(vkBindBufferMemory(device, stagingBuffer, stagingBufferMemory, 0));

        void* data = nullptr;
        VK_CHECK(vkMapMemory(device, stagingBufferMemory, 0, totalImageSize, 0, &data));
        std::memcpy(data, initialData, static_cast<size_t>(totalImageSize));
        vkUnmapMemory(device, stagingBufferMemory);

        // Transition image layout & copy from staging
        m_context.TransitionImageLayout(m_image, vkFormat, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mipLevels, layerCount);
        m_context.CopyBufferToImageRegions(stagingBuffer, m_image, copyRegions);
        m_context.TransitionImageLayout(m_image, vkFormat, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, mipLevels, layerCount);

        vkDestroyBuffer(device, stagingBuffer, nullptr);
        vkFreeMemory(device, stagingBufferMemory, nullptr);
    } else if (desc.isStorage && !isDepth) {
        m_context.TransitionImageLayout(m_image, vkFormat, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, mipLevels, layerCount);
    }
}

VulkanRHITexture::~VulkanRHITexture() {
    VkDevice device = m_context.GetDevice();
    if (m_imageView != VK_NULL_HANDLE) {
        vkDestroyImageView(device, m_imageView, nullptr);
        m_imageView = VK_NULL_HANDLE;
    }
    if (m_image != VK_NULL_HANDLE) {
        vkDestroyImage(device, m_image, nullptr);
        m_image = VK_NULL_HANDLE;
    }
    if (m_memory != VK_NULL_HANDLE) {
        vkFreeMemory(device, m_memory, nullptr);
        m_memory = VK_NULL_HANDLE;
    }
}

uint32_t VulkanRHITexture::FindMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties) const {
    VkPhysicalDeviceMemoryProperties memProperties;
    vkGetPhysicalDeviceMemoryProperties(m_context.GetPhysicalDevice(), &memProperties);

    for (uint32_t i = 0; i < memProperties.memoryTypeCount; ++i) {
        if ((typeFilter & (1 << i)) && (memProperties.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    throw GraphicsException("Failed to find suitable memory type for texture image!");
}

} // namespace Sunshine::Vulkan
