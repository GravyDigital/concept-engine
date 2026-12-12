/**************************************************************************/
/*  rendering_context_driver_vulkan_windows.h                             */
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

#pragma once

#ifdef VULKAN_ENABLED

#include "core/templates/hash_map.h"
#include "drivers/vulkan/rendering_context_driver_vulkan.h"

#include <windows.h>

class RenderingContextDriverVulkanWindows : public RenderingContextDriverVulkan {
private:
	const char *_get_platform_surface_extension() const override final;

public:
	struct WindowPlatformData {
		HWND window;
		HINSTANCE instance;
	};

private:
	// Concept Engine (DLSS frame generation): each surface's window, so streamline_surfaces_rebind() can re-make the
	// main window's surface through Streamline's vkCreateWin32SurfaceKHR (p_create_fn; nullptr is the loader's).
	HashMap<Surface *, WindowPlatformData> surface_windows;
	VkSurfaceKHR _create_win32_surface(const WindowPlatformData &p_wpd, void *p_create_fn);

protected:
	SurfaceID surface_create(const void *p_platform_data) override final;

public:
	void surface_destroy(SurfaceID p_surface) override;
	void streamline_surfaces_rebind(void *p_create_surface_fn) override;
	void streamline_surfaces_reset() override;

	RenderingContextDriverVulkanWindows();
	~RenderingContextDriverVulkanWindows() override;
};

#endif // VULKAN_ENABLED
