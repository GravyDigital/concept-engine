/**************************************************************************/
/*  rendering_context_driver_vulkan_windows.cpp                           */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#if defined(WINDOWS_ENABLED) && defined(VULKAN_ENABLED)

#include "rendering_context_driver_vulkan_windows.h"

#include "core/os/os.h"

#include <drivers/vulkan/godot_vulkan.h>

const char *RenderingContextDriverVulkanWindows::_get_platform_surface_extension() const {
	return VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
}

RenderingContextDriverVulkanWindows::RenderingContextDriverVulkanWindows() {
	// Workaround for Vulkan not working on setups with AMD integrated graphics + NVIDIA dedicated GPU (GH-57708).
	// This prevents using AMD integrated graphics with Vulkan entirely, but it allows the engine to start
	// even on outdated/broken driver setups.
	OS::get_singleton()->set_environment("DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1", "1");
}

RenderingContextDriverVulkanWindows::~RenderingContextDriverVulkanWindows() {
	// Does nothing.
}

VkSurfaceKHR RenderingContextDriverVulkanWindows::_create_win32_surface(const WindowPlatformData &p_wpd, void *p_create_fn) {
	VkWin32SurfaceCreateInfoKHR create_info = {};
	create_info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
	create_info.hinstance = p_wpd.instance;
	create_info.hwnd = p_wpd.window;

	PFN_vkCreateWin32SurfaceKHR create_fn = p_create_fn != nullptr ? (PFN_vkCreateWin32SurfaceKHR)p_create_fn : vkCreateWin32SurfaceKHR;
	VkSurfaceKHR vk_surface = VK_NULL_HANDLE;
	VkResult err = create_fn(instance_get(), &create_info, get_allocation_callbacks(VK_OBJECT_TYPE_SURFACE_KHR), &vk_surface);
	ERR_FAIL_COND_V(err != VK_SUCCESS, VK_NULL_HANDLE);
	return vk_surface;
}

RenderingContextDriver::SurfaceID RenderingContextDriverVulkanWindows::surface_create(const void *p_platform_data) {
	const WindowPlatformData *wpd = (const WindowPlatformData *)(p_platform_data);

	// Always the loader's function: a window made after start-up (a native popup, a second Window) never goes through
	// Streamline, as its swapchain doesn't (the device driver uses Streamline's proxies only for the main window's).
	// Its surface is destroyed through the loader too, so Streamline never keeps a stale surface-to-window entry.
	VkSurfaceKHR vk_surface = _create_win32_surface(*wpd, nullptr);
	ERR_FAIL_COND_V(vk_surface == VK_NULL_HANDLE, SurfaceID());

	Surface *surface = memnew(Surface);
	surface->vk_surface = vk_surface;
	surface_windows[surface] = *wpd;
	return SurfaceID(surface);
}

void RenderingContextDriverVulkanWindows::surface_destroy(SurfaceID p_surface) {
	surface_windows.erase((Surface *)(p_surface));
	RenderingContextDriverVulkan::surface_destroy(p_surface);
}

void RenderingContextDriverVulkanWindows::streamline_surfaces_reset() {
	// Nothing to do: only streamline_surfaces_rebind() calls Streamline's function, and later surfaces never do.
}

void RenderingContextDriverVulkanWindows::streamline_surfaces_rebind(void *p_create_surface_fn) {
	// Called before any swapchain exists (right after the device binds Streamline), when the main window's is the only
	// surface: swap it for one made the same way, through Streamline, so its frame generation knows the window.
	for (KeyValue<Surface *, WindowPlatformData> &kv : surface_windows) {
		VkSurfaceKHR fresh = _create_win32_surface(kv.value, p_create_surface_fn);
		if (fresh == VK_NULL_HANDLE) {
			continue;
		}
		vkDestroySurfaceKHR(instance_get(), kv.key->vk_surface, get_allocation_callbacks(VK_OBJECT_TYPE_SURFACE_KHR));
		kv.key->vk_surface = fresh;
	}
}

#endif // WINDOWS_ENABLED && VULKAN_ENABLED
