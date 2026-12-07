/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <vulkan/vulkan_core.h>

#include <nvsdk_ngx_vk.h>
#include <windows.h>

#include <array>

namespace blender::gpu {

/* Use a custom engine project ID when no NVIDIA application ID has been assigned. */
inline constexpr NVSDK_NGX_ProjectIdDescription ngx_project = {
    "c31c340a-633f-4669-9996-57cf878e149f", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0"};

using NGXDataPath = std::array<wchar_t, MAX_PATH>;

inline bool ngx_data_path_get(NGXDataPath &path)
{
  const DWORD length = GetTempPathW(DWORD(path.size()), path.data());
  return length != 0 && length < path.size();
}

inline NVSDK_NGX_FeatureDiscoveryInfo ngx_dlss_discovery_info(
    const wchar_t *data_path, NVSDK_NGX_Feature feature = NVSDK_NGX_Feature_SuperSampling)
{
  NVSDK_NGX_FeatureDiscoveryInfo info{};
  info.SDKVersion = NVSDK_NGX_Version_API;
  info.FeatureID = feature;
  info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
  info.Identifier.v.ProjectDesc = ngx_project;
  info.ApplicationDataPath = data_path;
  return info;
}

}  // namespace blender::gpu
