/**************************************************************************/
/*  upscaler_common.h                                                     */
/**************************************************************************/
/* Concept Engine: what the vendor upscaler SDKs (NVIDIA Streamline in    */
/* modules/streamline, AMD FidelityFX in modules/fidelityfx) are told     */
/* about one of the engine's Vulkan images. Filled on the render thread   */
/* by RenderForwardClustered and read in the driver callback that records */
/* the SDK's dispatch.                                                    */
/**************************************************************************/

#pragma once

#include <cstdint>

// Plain handles and numbers, so including this needs neither the SDK nor the Vulkan headers.
struct UpscalerVulkanImage {
	void *vk_image = nullptr; // VkImage
	void *vk_image_view = nullptr; // VkImageView (Streamline only)
	uint32_t vk_format = 0; // VkFormat
	uint32_t vk_layout = 0; // VkImageLayout while the SDK reads or writes it (Streamline only)
	uint32_t vk_usage = 0; // VkImageUsageFlags the image was created with
	uint32_t width = 0;
	uint32_t height = 0;
};
