/*
 * Copyright (c) 2016-2024, NVIDIA CORPORATION.  All rights reserved.
 * NVIDIA CORPORATION and its licensors retain all intellectual property
 * and proprietary rights in and to this software, related documentation
 * and any modifications thereto.  Any use, reproduction, disclosure or
 * distribution of this software and related documentation without an express
 * license agreement from NVIDIA CORPORATION is strictly prohibited.
 */

#include "NvDrmRenderer.h"
#include "NvLogging.h"
#include "nvbufsurface.h"

#include <sys/time.h>
#include <sys/poll.h>
#include <unistd.h>
#include <string.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include "tegra_drm.h"
#include <sys/mman.h>
#include <dirent.h>
#include <unordered_map>
#ifndef DOWNSTREAM_TEGRA_DRM
#include "tegra_drm_nvdc.h"
#endif

using namespace std;

#define CAT_NAME "DrmRenderer"
#define DRM_DEVICE_NAME "drm-nvdc"
#define ZERO_FD 0x0

// 所有 renderer 必須共用同一個 DRM master file description。第二個輸出若
// 再次獨立 open card，通常沒有 KMS master 權限。保留一個 dup fd，後續
// renderer 再從它 dup，便可在不更動 header 的情況下共用 DRM master。
static pthread_mutex_t g_drm_device_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_shared_drm_master_fd = -1;

// DRM-NVDC 的 plane 可能固定綁定特定 CRTC。記住每個 CRTC 已選到的 plane
// resource index，避免兩個輸出誤用同一個 plane。
static pthread_mutex_t g_plane_lock = PTHREAD_MUTEX_INITIALIZER;
static std::unordered_map<uint32_t, uint32_t> g_plane_by_crtc;
static pthread_mutex_t g_crtc_lock = PTHREAD_MUTEX_INITIALIZER;
static std::unordered_map<uint32_t, uint32_t> g_crtc_by_connector;
static pthread_mutex_t g_rotation_lock = PTHREAD_MUTEX_INITIALIZER;
static std::unordered_map<uint32_t, uint64_t> g_rotation_by_plane;
static uint32_t g_output_width = 0;
static uint32_t g_output_height = 0;

#ifndef DRM_MODE_ROTATE_0
#define DRM_MODE_ROTATE_0 (1ULL << 0)
#endif
#ifndef DRM_MODE_ROTATE_180
#define DRM_MODE_ROTATE_180 (1ULL << 2)
#endif

void configureDrmOutputSize(uint32_t width, uint32_t height)
{
  g_output_width = width;
  g_output_height = height;
}

static int countConnectedConnectors(int fd, drmModeResPtr resources)
{
  int connected = 0;
  for (int i = 0; i < resources->count_connectors; ++i) {
    drmModeConnectorPtr connector =
        drmModeGetConnector(fd, resources->connectors[i]);
    if (connector && connector->connection == DRM_MODE_CONNECTED &&
        connector->count_modes > 0) {
      ++connected;
    }
    if (connector)
      drmModeFreeConnector(connector);
  }
  return connected;
}

static int reserveCrtcForConnector(drmModeResPtr resources,
                                   drmModeEncoderPtr encoder,
                                   uint32_t connector_id,
                                   uint32_t crtc_mask,
                                   uint32_t *crtc_id)
{
  pthread_mutex_lock(&g_crtc_lock);

  auto existing = g_crtc_by_connector.find(connector_id);
  if (existing != g_crtc_by_connector.end()) {
    for (int i = 0; i < resources->count_crtcs; ++i) {
      if (resources->crtcs[i] == existing->second) {
        *crtc_id = existing->second;
        pthread_mutex_unlock(&g_crtc_lock);
        return i;
      }
    }
  }

  uint32_t allowed_mask = crtc_mask;
  if (encoder)
    allowed_mask &= encoder->possible_crtcs;

  int selected_index = -1;

  // 優先沿用 connector 目前 encoder 所連接的 CRTC，但不能與另一個輸出重複。
  if (encoder && encoder->crtc_id) {
    for (int i = 0; i < resources->count_crtcs; ++i) {
      if (resources->crtcs[i] != encoder->crtc_id ||
          !(allowed_mask & (1U << i))) {
        continue;
      }

      bool already_used = false;
      for (const auto &entry : g_crtc_by_connector) {
        if (entry.second == resources->crtcs[i]) {
          already_used = true;
          break;
        }
      }
      if (!already_used) {
        selected_index = i;
        break;
      }
    }
  }

  // 若原 CRTC 不可用，選第一個相容且尚未使用的 CRTC。
  if (selected_index < 0) {
    for (int i = 0; i < resources->count_crtcs; ++i) {
      if (!(allowed_mask & (1U << i)))
        continue;

      bool already_used = false;
      for (const auto &entry : g_crtc_by_connector) {
        if (entry.second == resources->crtcs[i]) {
          already_used = true;
          break;
        }
      }
      if (!already_used) {
        selected_index = i;
        break;
      }
    }
  }

  if (selected_index >= 0) {
    *crtc_id = resources->crtcs[selected_index];
    g_crtc_by_connector[connector_id] = *crtc_id;
  }

  pthread_mutex_unlock(&g_crtc_lock);
  return selected_index;
}

static int reservePlaneForCrtc(int fd, uint32_t crtc_id)
{
  pthread_mutex_lock(&g_plane_lock);

  auto existing = g_plane_by_crtc.find(crtc_id);
  if (existing != g_plane_by_crtc.end()) {
    int result = static_cast<int>(existing->second);
    pthread_mutex_unlock(&g_plane_lock);
    return result;
  }

  drmModeResPtr resources = drmModeGetResources(fd);
  drmModePlaneResPtr planes = drmModeGetPlaneResources(fd);
  if (!resources || !planes) {
    if (planes)
      drmModeFreePlaneResources(planes);
    if (resources)
      drmModeFreeResources(resources);
    pthread_mutex_unlock(&g_plane_lock);
    return -1;
  }

  int crtc_index = -1;
  for (int i = 0; i < resources->count_crtcs; ++i) {
    if (resources->crtcs[i] == crtc_id) {
      crtc_index = i;
      break;
    }
  }

  int selected = -1;
  if (crtc_index >= 0) {
    for (uint32_t plane_index = 0; plane_index < planes->count_planes; ++plane_index) {
      drmModePlanePtr plane = drmModeGetPlane(fd, planes->planes[plane_index]);
      bool compatible = plane && (plane->possible_crtcs & (1U << crtc_index));
      bool already_used = false;

      for (const auto &entry : g_plane_by_crtc) {
        if (entry.second == plane_index) {
          already_used = true;
          break;
        }
      }

      if (plane)
        drmModeFreePlane(plane);

      if (compatible && !already_used) {
        selected = static_cast<int>(plane_index);
        g_plane_by_crtc[crtc_id] = plane_index;
        break;
      }
    }
  }

  drmModeFreePlaneResources(planes);
  drmModeFreeResources(resources);
  pthread_mutex_unlock(&g_plane_lock);
  return selected;
}

static int setPlaneRotation(int fd, uint32_t plane_index, bool rotate_180)
{
  drmModePlaneResPtr planes = drmModeGetPlaneResources(fd);
  if (!planes || plane_index >= planes->count_planes) {
    if (planes)
      drmModeFreePlaneResources(planes);
    return -1;
  }

  uint32_t plane_id = planes->planes[plane_index];
  drmModeFreePlaneResources(planes);

  uint64_t rotation = rotate_180 ? DRM_MODE_ROTATE_180 : DRM_MODE_ROTATE_0;

  pthread_mutex_lock(&g_rotation_lock);
  auto configured = g_rotation_by_plane.find(plane_id);
  if (configured != g_rotation_by_plane.end()) {
    int result = (configured->second == rotation) ? 0 : -1;
    pthread_mutex_unlock(&g_rotation_lock);
    return result;
  }

  drmModeObjectPropertiesPtr properties =
      drmModeObjectGetProperties(fd, plane_id, DRM_MODE_OBJECT_PLANE);
  if (!properties) {
    g_rotation_by_plane[plane_id] = UINT64_MAX;
    pthread_mutex_unlock(&g_rotation_lock);
    cerr << "[DRM] 無法讀取 plane " << plane_id << " properties" << endl;
    return -1;
  }

  uint32_t rotation_property_id = 0;
  for (uint32_t i = 0; i < properties->count_props; ++i) {
    drmModePropertyPtr property = drmModeGetProperty(fd, properties->props[i]);
    if (property) {
      if (!strcmp(property->name, "rotation"))
        rotation_property_id = property->prop_id;
      drmModeFreeProperty(property);
    }
    if (rotation_property_id)
      break;
  }
  drmModeFreeObjectProperties(properties);

  int ret = -1;
  if (rotation_property_id) {
    ret = drmModeObjectSetProperty(fd, plane_id, DRM_MODE_OBJECT_PLANE,
                                   rotation_property_id, rotation);
  }

  if (ret == 0) {
    g_rotation_by_plane[plane_id] = rotation;
    cout << "[DRM] plane " << plane_id << " rotation="
         << (rotate_180 ? 180 : 0) << endl;
  } else {
    g_rotation_by_plane[plane_id] = UINT64_MAX;
    cerr << "[DRM] plane " << plane_id
         << " 不支援 rotation=" << (rotate_180 ? 180 : 0)
         << "；請用 modetest -p 確認 rotation property" << endl;
  }

  pthread_mutex_unlock(&g_rotation_lock);
  return ret;
}

struct NvBufDrmParams
{
  uint32_t num_planes;
  uint32_t pitch[4];
  uint32_t offset[4];
  uint32_t pixel_format;
};

struct NvBOFormat {
  uint32_t drm_format;
  int num_buffers;
  struct {
    int w;  // width divisor from overall fb_width (luma size)
    int h;  // height divisor from overall fb_height (luma size)
    int bpp;
  } buffers[3];
};

const NvBOFormat NvBOFormats[] = {
    // drm fourcc type     #buffers  w1 h1 bpp1   w2 h2 bpp2  w3 h3 bpp3
    {DRM_FORMAT_RGB332,    1,      {{1, 1, 8},   {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_BGR233,    1,      {{1, 1, 8},   {0, 0, 0},  {0, 0, 0}}},

    {DRM_FORMAT_XRGB4444,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_ARGB4444,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_XBGR4444,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_ABGR4444,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_RGBX4444,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_RGBA4444,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_BGRX4444,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_BGRA4444,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_XRGB1555,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_ARGB1555,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_XBGR1555,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_ABGR1555,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_RGBX5551,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_RGBA5551,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_BGRX5551,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_BGRA5551,  1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_RGB565,    1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_BGR565,    1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},

    {DRM_FORMAT_RGB888,    1,      {{1, 1, 24},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_BGR888,    1,      {{1, 1, 24},  {0, 0, 0},  {0, 0, 0}}},

    {DRM_FORMAT_XRGB8888,  1,      {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_ARGB8888,  1,      {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_XBGR8888,  1,      {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_ABGR8888,  1,      {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_RGBX8888,  1,      {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_RGBA8888,  1,      {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_BGRX8888,  1,      {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_BGRA8888,  1,      {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},

    {DRM_FORMAT_ARGB2101010,1,     {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_ABGR2101010,1,     {{1, 1, 32},  {0, 0, 0},  {0, 0, 0}}},

    {DRM_FORMAT_YUYV,      1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_YVYU,      1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_UYVY,      1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},
    {DRM_FORMAT_VYUY,      1,      {{1, 1, 16},  {0, 0, 0},  {0, 0, 0}}},

    {DRM_FORMAT_NV12,      2,      {{1, 1, 8},   {2, 2, 16}, {0, 0, 0}}},
    {DRM_FORMAT_NV21,      2,      {{1, 1, 8},   {2, 2, 16}, {0, 0, 0}}},
    {DRM_FORMAT_NV16,      2,      {{1, 1, 8},   {2, 1, 16}, {0, 0, 0}}},
    {DRM_FORMAT_NV61,      2,      {{1, 1, 8},   {2, 1, 16}, {0, 0, 0}}},
    {DRM_FORMAT_YUV410,    3,      {{1, 1, 8},   {4, 4, 8},  {4, 4, 8}}},
    {DRM_FORMAT_YVU410,    3,      {{1, 1, 8},   {4, 4, 8},  {4, 4, 8}}},
    {DRM_FORMAT_YUV411,    3,      {{1, 1, 8},   {4, 1, 8},  {4, 1, 8}}},
    {DRM_FORMAT_YVU411,    3,      {{1, 1, 8},   {4, 1, 8},  {4, 1, 8}}},
    {DRM_FORMAT_YUV420,    3,      {{1, 1, 8},   {2, 2, 8},  {2, 2, 8}}},
    {DRM_FORMAT_YVU420,    3,      {{1, 1, 8},   {2, 2, 8},  {2, 2, 8}}},
    {DRM_FORMAT_YUV422,    3,      {{1, 1, 8},   {2, 1, 8},  {2, 1, 8}}},
    {DRM_FORMAT_YVU422,    3,      {{1, 1, 8},   {2, 1, 8},  {2, 1, 8}}},
    {DRM_FORMAT_YUV444,    3,      {{1, 1, 8},   {1, 1, 8},  {1, 1, 8}}},
    {DRM_FORMAT_YVU444,    3,      {{1, 1, 8},   {1, 1, 8},  {1, 1, 8}}},
};

static int NvBufGetDrmParams(NvBufSurface *nvbuf_surface, NvBufDrmParams *dParams)
{
  unsigned int i;

  if (nvbuf_surface == NULL || dParams == NULL)
    goto error;

  memset(dParams, 0 , sizeof(NvBufDrmParams));

  dParams->num_planes = nvbuf_surface->surfaceList[0].planeParams.num_planes;
  for (i = 0; i < nvbuf_surface->surfaceList[0].planeParams.num_planes; i++) {
    dParams->pitch[i] = nvbuf_surface->surfaceList[0].planeParams.pitch[i];
    dParams->offset[i] = nvbuf_surface->surfaceList[0].planeParams.offset[i];
  }

  switch (nvbuf_surface->surfaceList[0].colorFormat) {
    case NVBUF_COLOR_FORMAT_YUV420:
      dParams->pixel_format = DRM_FORMAT_YUV420;
      break;
    case NVBUF_COLOR_FORMAT_YVU420:
      dParams->pixel_format = DRM_FORMAT_YVU420;
      break;
    case NVBUF_COLOR_FORMAT_NV12:
      dParams->pixel_format = DRM_FORMAT_NV12;
      break;
    case NVBUF_COLOR_FORMAT_NV21:
      dParams->pixel_format = DRM_FORMAT_NV21;
      break;
    case NVBUF_COLOR_FORMAT_UYVY:
      dParams->pixel_format = DRM_FORMAT_UYVY;
      break;
    case NVBUF_COLOR_FORMAT_NV12_10LE_2020:
      dParams->pixel_format = DRM_FORMAT_TEGRA_P010_2020;
      break;
    case NVBUF_COLOR_FORMAT_NV12_10LE_709:
      dParams->pixel_format = DRM_FORMAT_TEGRA_P010_709;
      break;
    case NVBUF_COLOR_FORMAT_NV12_10LE:
      dParams->pixel_format = DRM_FORMAT_P010;
      break;
        // 記憶體 A,R,G,B -> 暫存器 B:G:R:A
    case NVBUF_COLOR_FORMAT_ARGB:
      dParams->pixel_format = DRM_FORMAT_BGRA8888;
      break;
      
    // 記憶體 R,G,B,A -> 暫存器 A:B:G:R
    case NVBUF_COLOR_FORMAT_RGBA:
      dParams->pixel_format = DRM_FORMAT_ABGR8888;
      //dParams->pixel_format = DRM_FORMAT_XBGR8888;  // <--- 這裡改用 XBGR8888
      break;
      
    // 記憶體 A,B,G,R -> 暫存器 R:G:B:A
    case NVBUF_COLOR_FORMAT_ABGR:
      dParams->pixel_format = DRM_FORMAT_RGBA8888;
      break;
      
    // 記憶體 B,G,R,A -> 暫存器 A:R:G:B
    case NVBUF_COLOR_FORMAT_BGRA:
      dParams->pixel_format = DRM_FORMAT_ARGB8888;
      break;


    case NVBUF_COLOR_FORMAT_INVALID:
    default:
      goto error;
  }
  return 0;

  error:
  ERROR_MSG("Error in transforming buffer information ");
  return -1;
}

static int get_format_info(uint32_t drm_format, NvBOFormat *bo)
{
  unsigned int i;
  for (i = 0; i < sizeof(NvBOFormats) / sizeof(NvBOFormats[0]); i++) {
    if (NvBOFormats[i].drm_format == drm_format) {
      *bo = NvBOFormats[i];
      return 1;
    }
  }
  return 0;
}

NvDrmRenderer::NvDrmRenderer(const char *name, uint32_t w, uint32_t h,
                    uint32_t w_x, uint32_t w_y, uint32_t aconn, uint32_t acrtc,
                    struct drm_tegra_hdr_metadata_smpte_2086 metadata,
                    bool streamHDR)
        :NvElement(name, valid_fields)
{
  drmModeRes* drm_res_info = NULL;
  drmModeConnector* drm_conn_info = NULL;
  drmModeEncoder* drm_enc_info = NULL;
  drmModeCrtc* drm_crtc_info = NULL;
  uint32_t crtc_mask;
  int i;
  conn = aconn;
  crtc = acrtc;
  width = w;
  height = h;
  offset_x = w_x;
  offset_y = w_y;
  stop_thread = false;
  flipPending = false;
  renderingStarted = false;
  is_nvidia_drm = false;
  activeFd = flippedFd = -1;
  last_fb = 0;
  int ret =0;
  log_level = LOG_LEVEL_ERROR;
  last_render_time.tv_sec = 0;
  render_thread = 0;
  hdrBlobId = 0;
  hdrBlobCreated = false;
  pthread_mutex_init(&enqueue_lock, NULL);
  pthread_cond_init(&enqueue_cond, NULL);
  pthread_mutex_init(&dequeue_lock, NULL);
  pthread_mutex_init(&render_lock, NULL);
  pthread_cond_init(&render_cond, NULL);
  pthread_cond_init(&dequeue_cond, NULL);
  drmVersion *version;
  DIR *dir;
  struct dirent *dent;

  drm_fd = -1;

  pthread_mutex_lock(&g_drm_device_lock);
  if (g_shared_drm_master_fd >= 0)
    drm_fd = dup(g_shared_drm_master_fd);
  pthread_mutex_unlock(&g_drm_device_lock);

  if (drm_fd >= 0) {
    drm_res_info = drmModeGetResources(drm_fd);
    if (!drm_res_info) {
      close(drm_fd);
      drm_fd = -1;
    }
  } else {
    dir = opendir("/dev/dri");
    if (!dir) {
      COMP_ERROR_MSG("No dri device");
      goto error;
    }

    while ((dent = readdir(dir))) {
      char path[265];

      if (strncmp(dent->d_name, "card", 4))
        continue;

      snprintf(path, sizeof(path), "/dev/dri/%s", dent->d_name);

      drm_fd = open(path, O_RDWR|O_CLOEXEC);
      if (drm_fd < 0)
        continue;

      drm_res_info = drmModeGetResources(drm_fd);
      if (!drm_res_info) {
        COMP_WARN_MSG("Couldn't obtain DRM-KMS resources ");
        close(drm_fd);
        drm_fd = -1;
        continue;
      }

      // Jetson 可能同時存在 render-only 與真正負責顯示的 DRM card。
      // 只接受至少有一個 connected connector 與 CRTC 的 card。
      if (drm_res_info->count_crtcs < 1 ||
          countConnectedConnectors(drm_fd, drm_res_info) < 1) {
        drmModeFreeResources(drm_res_info);
        drm_res_info = NULL;
        close(drm_fd);
        drm_fd = -1;
        continue;
      }

      if (crtc >= drm_res_info->count_crtcs) {
        COMP_WARN_MSG("Requested crtc index " << crtc << " exceeds count " << drm_res_info->count_crtcs);
        drmModeFreeResources(drm_res_info);
        drm_res_info = NULL;
        close(drm_fd);
        drm_fd = -1;
        continue;
      }
      break;
    }
    closedir(dir);

    if (drm_fd >= 0) {
      pthread_mutex_lock(&g_drm_device_lock);
      if (g_shared_drm_master_fd < 0)
        g_shared_drm_master_fd = dup(drm_fd);
      pthread_mutex_unlock(&g_drm_device_lock);
    }
  }

  if (drm_fd == -1)
  {
    COMP_ERROR_MSG("Couldn't obtain DRM-KMS resources ");
    goto error;
  }

  if (crtc >= drm_res_info->count_crtcs) {
    COMP_ERROR_MSG("Requested crtc index " << crtc << " exceeds count " << drm_res_info->count_crtcs);
    goto error;
  }

  COMP_DEBUG_MSG("Obtained device information ");
  crtc_mask = (crtc >= 0) ? (1<<crtc) : ((1<<drm_res_info->count_crtcs)-1);

  version = drmGetVersion(drm_fd);
  if (version == NULL) {
    COMP_ERROR_MSG("Failed to get drm version\n");
    goto error;
  }

  if (!strcmp(version->name, "nvidia-drm")) {
    is_nvidia_drm = true;
  }
  drmFreeVersion(version);

  // conn 現在代表「第幾個已連接輸出」，而不是 DRM resources 陣列索引。
  // main.cpp 固定傳 0 與 1，因此即使 resources[0] 是 disconnected，也會
  // 自動選到實際的第一與第二個 connected connector。
  {
    int requested_connected_index = (conn >= 0) ? conn : 0;
    int connected_index = 0;
    int resource_index = -1;

    for (i = 0; i < drm_res_info->count_connectors; ++i) {
      drmModeConnectorPtr candidate =
          drmModeGetConnector(drm_fd, drm_res_info->connectors[i]);
      if (!candidate)
        continue;

      if (candidate->connection == DRM_MODE_CONNECTED &&
          candidate->count_modes > 0) {
        if (connected_index == requested_connected_index) {
          drm_conn_info = candidate;
          drm_conn_id = drm_res_info->connectors[i];
          resource_index = i;
          break;
        }
        ++connected_index;
      }
      drmModeFreeConnector(candidate);
    }

    if (!drm_conn_info) {
      COMP_ERROR_MSG("Unable to find connected DRM output "
                     << requested_connected_index << "; found "
                     << connected_index << " connected output(s)");
      goto error;
    }
    conn = resource_index;
  }
  COMP_DEBUG_MSG("Obtained connector information\n");
  // If there is already an encoder attached to the connector, choose
  //   it unless not compatible with crtc/plane
  drm_enc_id = drm_conn_info->encoder_id;
  drm_enc_info = drmModeGetEncoder(drm_fd, drm_enc_id);
  if (drm_enc_info) {
    if (!(drm_enc_info->possible_crtcs & crtc_mask)) {
      drmModeFreeEncoder(drm_enc_info);
      drm_enc_info = NULL;
    }
  }

  // If we didn't have a suitable encoder, find one
  if (!drm_enc_info) {
    for (i=0; i<drm_conn_info->count_encoders; ++i) {
      drm_enc_id = drm_conn_info->encoders[i];
      drm_enc_info = drmModeGetEncoder(drm_fd, drm_enc_id);
      if (drm_enc_info) {
        if (crtc_mask & drm_enc_info->possible_crtcs) {
          crtc_mask &= drm_enc_info->possible_crtcs;
          break;
        }
        drmModeFreeEncoder(drm_enc_info);
        drm_enc_info = NULL;
      }
    }
    if (i == drm_conn_info->count_encoders) {
      COMP_ERROR_MSG("Unable to find suitable encoder ");
      goto error;
    }
  }
  COMP_DEBUG_MSG("Obtained encoder information ");

  // 自動選擇相容且未被另一個輸出使用的 CRTC。
  drm_crtc_id = 0;
  crtc = reserveCrtcForConnector(drm_res_info, drm_enc_info, drm_conn_id,
                                 crtc_mask, &drm_crtc_id);
  if (crtc < 0) {
    COMP_ERROR_MSG("Unable to find an unused CRTC for connector " << drm_conn_id);
    goto error;
  }

  cout << "[DRM] " << name
       << ": connector index=" << conn << " (id=" << drm_conn_id << ")"
       << ", crtc index=" << crtc << " (id=" << drm_crtc_id << ")"
       << ", rotation=" << (offset_y ? 180 : 0) << endl;

  if (streamHDR && hdrSupported()) {
    ret = setHDRMetadataSmpte2086(metadata);
    if(ret!=0)
      COMP_DEBUG_MSG("Error while getting HDR mastering display data\n");
  }
  else {
    COMP_DEBUG_MSG("APP_INFO : HDR not supported \n");
  }
  // Query info for crtc
  drm_crtc_info = drmModeGetCrtc(drm_fd, drm_crtc_id);
  if (!drm_crtc_info) {
    COMP_ERROR_MSG("Unable to obtain info for crtc " << drm_crtc_id);
    goto error;
  }

  COMP_DEBUG_MSG("Obtained crtc information\n");

#if 0
  if ((drm_conn_info->encoder_id != drm_enc_id) ||
      (drm_enc_info->crtc_id != drm_crtc_id) ||
      !drm_crtc_info->mode_valid) {

    drmModeSetCrtc(drm_fd, drm_crtc_id, -1, 0, 0, &drm_conn_id, 1, NULL);
  }
#endif

  if (is_nvidia_drm)
  {
    drmModeModeInfoPtr mode;
    mode = NULL;
    int area = 0;

    // 雙螢幕的大 framebuffer 不能拿來當單一 connector 的 mode。優先尋找
    // configureDrmOutputSize() 指定的單片面板 mode，確保 DRM plane 只裁切、
    // 不縮放。single 模式同樣會指定完整 framebuffer 的尺寸。
    if (g_output_width && g_output_height) {
      int best_refresh = 0;
      for (int i = 0; i < drm_conn_info->count_modes; ++i) {
        drmModeModeInfoPtr current_mode = &(drm_conn_info)->modes[i];
        if (current_mode->hdisplay == g_output_width &&
            current_mode->vdisplay == g_output_height) {
          // 優先挑選 120Hz 模式；若無則挑選符合解析度中最高刷新率
          if (current_mode->vrefresh == 120) {
            mode = current_mode;
            best_refresh = 120;
            break;
          }
          if (current_mode->vrefresh > best_refresh) {
            best_refresh = current_mode->vrefresh;
            mode = current_mode;
          }
        }
      }
    } else {
      for (int i = 0; i < drm_conn_info->count_modes; ++i) {
        drmModeModeInfoPtr current_mode = &(drm_conn_info)->modes[i];
        int current_area = current_mode->hdisplay * current_mode->vdisplay;
        if (current_area > area) {
          mode = current_mode;
          area = current_area;
        }
      }
    }

    if (!mode) {
      COMP_ERROR_MSG("Connector " << drm_conn_id << " has no exact "
                     << g_output_width << "x" << g_output_height
                     << " mode; refusing DRM scaling");
      cerr << "[DRM 支援模式列表] Connector " << drm_conn_id << " 目前支援的 Modes ("
           << drm_conn_info->count_modes << " 個):" << endl;
      for (int m = 0; m < drm_conn_info->count_modes; ++m) {
        cerr << "  -> Mode [" << m << "]: "
             << drm_conn_info->modes[m].hdisplay << "x"
             << drm_conn_info->modes[m].vdisplay << " @"
             << drm_conn_info->modes[m].vrefresh << "Hz" << endl;
      }
      goto error;
    }
    NvDrmFB fb;
    createDumbFB(mode->hdisplay, mode->vdisplay, DRM_FORMAT_ARGB8888, &fb);
    ret = drmModeSetCrtc(drm_fd, drm_crtc_id, fb.fb_id, 0, 0, &drm_conn_id, 1, mode);
    if (ret) {
      COMP_ERROR_MSG("Failed to set connector " << drm_conn_id
                     << " on CRTC " << drm_crtc_id);
      goto error;
    }
    cout << "[DRM] 已成功套用 CRTC Mode: " << mode->hdisplay << "x" << mode->vdisplay
         << " @" << mode->vrefresh << "Hz" << endl;
  }
  
  setFPS(30);

  pthread_create(&render_thread, NULL, renderThread, this);

  pthread_setname_np(render_thread, "DrmRenderer");


error_crtc:
  drmModeFreeCrtc(drm_crtc_info);

error_enc:
  drmModeFreeEncoder(drm_enc_info);

error_conn:
  drmModeFreeConnector(drm_conn_info);

error_res:
  drmModeFreeResources(drm_res_info);
  return;

error:
  is_in_error = 1;

  if (drm_fd != -1) {
      drmClose(drm_fd);
      drm_fd = -1;
  }

  if (drm_crtc_info)
    goto error_crtc;

  if (drm_enc_info)
    goto error_enc;

  if (drm_conn_info)
    goto error_conn;

  if (drm_res_info)
    goto error_res;

  return;
}

int
NvDrmRenderer::drmUtilCloseGemBo (int fd, uint32_t bo_handle)
{
  struct drm_gem_close gemCloseArgs;

  memset (&gemCloseArgs, 0, sizeof (gemCloseArgs));
  gemCloseArgs.handle = bo_handle;
  drmIoctl (fd, DRM_IOCTL_GEM_CLOSE, &gemCloseArgs);
  return 1;
}

void NvDrmRenderer::page_flip_handler(int drm_fd, unsigned int frame,
                                      unsigned int sec, unsigned int usec, void *data)
{
  NvDrmRenderer *renderer = (NvDrmRenderer *) data;
  int fd;
  int ret;

  pthread_mutex_lock(&renderer->dequeue_lock);
  if (renderer->activeFd != -1) {
    renderer->freeBuffers.push(renderer->activeFd);
    renderer->activeFd = -1;
  }
  if (renderer->flippedFd != -1)
  {
    renderer->activeFd = renderer->flippedFd;
    renderer->flippedFd = -1;
  }
  pthread_cond_signal(&renderer->dequeue_cond);
  pthread_mutex_unlock(&renderer->dequeue_lock);

  pthread_mutex_lock(&renderer->enqueue_lock);
  if (renderer->pendingBuffers.empty()) {
    renderer->flipPending = false;
    pthread_mutex_unlock(&renderer->enqueue_lock);
    return;
  } else {
    fd = (int)renderer->pendingBuffers.front();
    renderer->pendingBuffers.pop();

    if (fd == -1) {
      // drmModeSetCrtc with a ZERO FD will walk through the path that
      // disable the windows.
      // Note: drmModePageFlip doesn't support this trick.
      ret = drmModeSetCrtc(drm_fd, renderer->drm_crtc_id,
              ZERO_FD, 0, 0, &renderer->drm_conn_id, 1, NULL);
      if (ret) {
        std::cout << "Failed to disable windows before exiting" << std::endl;
        pthread_mutex_unlock(&renderer->enqueue_lock);
        return;
      }

      // EOS buffer. Release last buffer held.
      renderer->stop_thread = true;
      pthread_mutex_lock(&renderer->dequeue_lock);
      renderer->freeBuffers.push(renderer->activeFd);
      pthread_cond_signal(&renderer->dequeue_cond);
      pthread_mutex_unlock(&renderer->dequeue_lock);

      renderer->flipPending = false;
      pthread_mutex_unlock(&renderer->enqueue_lock);
      return;
    }
    pthread_mutex_unlock(&renderer->enqueue_lock);
    renderer->renderInternal(fd);
  }
}

void *
NvDrmRenderer::renderThread(void *arg)
{
  NvDrmRenderer *renderer = (NvDrmRenderer *) arg;
  int ret;

  pthread_mutex_lock(&renderer->enqueue_lock);
  while (renderer->pendingBuffers.empty()) {
    if (renderer->stop_thread) {
      pthread_mutex_unlock(&renderer->enqueue_lock);
      return NULL;
    }
    pthread_cond_wait(&renderer->enqueue_cond, &renderer->enqueue_lock);
  }

  int fd = (int)renderer->pendingBuffers.front();
  renderer->pendingBuffers.pop();
  pthread_mutex_unlock(&renderer->enqueue_lock);

  ret = renderer->renderInternal(fd);
  if (ret < 0) {
    renderer->is_in_error = 1;
    return NULL;
  }
  renderer->renderingStarted = true;

  while (!renderer->stop_thread) {
    if (renderer->activeFd == -1 &&
        renderer->flippedFd == -1)
    {
      pthread_mutex_lock(&renderer->enqueue_lock);
      if (renderer->pendingBuffers.empty())
      {
        pthread_cond_wait(&renderer->enqueue_cond, &renderer->enqueue_lock);
      }
      pthread_mutex_unlock(&renderer->enqueue_lock);
    }
    page_flip_handler (renderer->drm_fd, 0, 0, 0, renderer);
  }
  return NULL;
}

bool NvDrmRenderer::hdrSupported()
{
    uint32_t i;
    bool hdr_supported = 0;
    drmModeObjectProperties *props;
    drmModePropertyRes **props_info;

    props = drmModeObjectGetProperties(drm_fd, drm_crtc_id, DRM_MODE_OBJECT_CRTC);
    props_info = (drmModePropertyRes **) calloc(props->count_props, sizeof(props_info));
    for (i = 0; i < props->count_props; i++) {
        props_info[i] = drmModeGetProperty(drm_fd, props->props[i]);
    }

    for (i = 0; i < props->count_props; i++) {
        if (strcmp(props_info[i]->name, "HDR_SUPPORTED") == 0) {
            hdr_supported = props_info[i]->values[0];
            break;
        }
    }

    drmModeFreeObjectProperties(props);
    drmModeFreeProperty(*props_info);
    free(props_info);

    return hdr_supported;
}

int NvDrmRenderer::setHDRMetadataSmpte2086(struct drm_tegra_hdr_metadata_smpte_2086 metadata)
{
    int prop_id = -1;
    uint32_t i;
    drmModeObjectProperties *props;
    drmModePropertyRes **props_info;

    if (hdrBlobCreated) {
        drmModeDestroyPropertyBlob(drm_fd, hdrBlobId);
        hdrBlobCreated = 0;
    }

    if (drmModeCreatePropertyBlob(drm_fd, &metadata, sizeof(metadata), &hdrBlobId) != 0) {
        return -1;
    }

    hdrBlobCreated = 1;

    props = drmModeObjectGetProperties(drm_fd, drm_crtc_id, DRM_MODE_OBJECT_CRTC);
    props_info = (drmModePropertyRes **) calloc(props->count_props, sizeof(props_info));
    for (i = 0; i < props->count_props; i++) {
        props_info[i] = drmModeGetProperty(drm_fd, props->props[i]);
    }

    for (i = 0; i < props->count_props; i++) {
        if (strcmp(props_info[i]->name, "HDR_METADATA_SMPTE_2086_ID") == 0) {
            prop_id = props_info[i]->prop_id;
            break;
        }
    }

    free(props_info);
    if (prop_id < 0) {
        return -1;
    }

    return drmModeObjectSetProperty(drm_fd, drm_crtc_id, DRM_MODE_OBJECT_CRTC, prop_id, hdrBlobId);
}

NvDrmRenderer::~NvDrmRenderer()
{
  uint32_t fb;

  stop_thread = true;
  pthread_mutex_lock(&enqueue_lock);
  pthread_cond_broadcast(&enqueue_cond);
  pthread_mutex_unlock(&enqueue_lock);
  if (render_thread)
    pthread_join(render_thread, NULL);
  pthread_mutex_destroy(&enqueue_lock);
  pthread_cond_destroy(&enqueue_cond);

  pthread_mutex_lock(&dequeue_lock);
  pthread_cond_broadcast(&dequeue_cond);
  pthread_mutex_unlock(&dequeue_lock);
  pthread_mutex_destroy(&dequeue_lock);
  pthread_cond_destroy(&dequeue_cond);
  pthread_mutex_destroy(&render_lock);
  pthread_cond_destroy(&render_cond);

  if (drm_fd != -1) {
    for (auto map_entry = map_list.begin();
        map_entry != map_list.end(); ++map_entry) {
      fb = (uint32_t) map_entry->second;
      drmModeRmFB(drm_fd, fb);
    }

    if(last_fb)
      drmModeRmFB(drm_fd, last_fb);

    int plane_index = reservePlaneForCrtc(drm_fd, drm_crtc_id);
    if (plane_index >= 0)
      setPlane(static_cast<uint32_t>(plane_index),
               0, 0, 0, 0, 0, 0, 0, 0, 0);

    if (hdrBlobCreated) {
        drmModeDestroyPropertyBlob(drm_fd, hdrBlobId);
        hdrBlobCreated = 0;
    }

    drmClose(drm_fd);
  }
}

int
NvDrmRenderer::dequeBuffer()
{
  int fd = -1;

//  if (stop_thread)
//    return fd;

//  usleep(15000);

  pthread_mutex_lock(&dequeue_lock);
  while (freeBuffers.empty()) {
    if (stop_thread) {
      pthread_mutex_unlock(&dequeue_lock);
      return fd;
    }
    pthread_cond_wait (&dequeue_cond, &dequeue_lock);
  }

  fd = (int) freeBuffers.front();
  freeBuffers.pop();
  pthread_mutex_unlock(&dequeue_lock);

  return fd;
}

int
NvDrmRenderer::enqueBuffer(int fd)
{
  int ret = -1;
  int tmpFd;

  if (is_in_error)
    return ret;

  pthread_mutex_lock(&enqueue_lock);
  pendingBuffers.push(fd);

  if (renderingStarted && !flipPending) {
    tmpFd = (int) pendingBuffers.front();
    pendingBuffers.pop();

    if (tmpFd == -1) {
      // drmModeSetCrtc with a ZERO FD will walk through the path that
      // disable the windows.
      // Note: drmModePageFlip doesn't support this trick.
      ret = drmModeSetCrtc(drm_fd, drm_crtc_id,
              ZERO_FD, 0, 0, &drm_conn_id, 1, NULL);
      if (ret) {
        COMP_ERROR_MSG("Failed to disable windows before exiting ");
        pthread_mutex_unlock(&enqueue_lock);
        return ret;
      }

      // This is EOS and it is assumed to be last buffer.
      // No buffer will be processed after this.
      // Release last buffer held.
      stop_thread = true;
      pthread_mutex_lock(&dequeue_lock);
      if (activeFd != -1)
        freeBuffers.push(activeFd);
      pthread_cond_signal(&dequeue_cond);
      pthread_mutex_unlock(&dequeue_lock);

      pthread_mutex_unlock(&enqueue_lock);
      return 0;
    }
    pthread_mutex_unlock(&enqueue_lock);
    ret = renderInternal(tmpFd);
  } else {
    ret = 0;
    pthread_cond_signal(&enqueue_cond);
    pthread_mutex_unlock(&enqueue_lock);
  }
  return ret;
}

int
NvDrmRenderer::renderInternal(int fd)
{
  int ret;
  uint32_t i;
  uint32_t handle;
  uint32_t fb;
  uint32_t bo_handles[4] = {0};
  uint32_t flags = 0;
  bool frame_is_late = false;

  NvBufDrmParams dParams;
  struct drm_tegra_gem_set_tiling args;
  auto map_entry = map_list.find (fd);
  if (map_entry != map_list.end()) {
    fb = (uint32_t) map_entry->second;
  } else {
    // Create a new FB.
    NvBufSurface *nvbuf_surf = 0;
    NvBufSurfaceFromFd(fd, (void**)(&nvbuf_surf));
    if (nvbuf_surf == NULL) {
      COMP_ERROR_MSG("NvBufSurfaceFromFd Failed ");
      goto error;
    }

    ret = NvBufGetDrmParams(nvbuf_surf, &dParams);
    if (ret < 0) {
      COMP_ERROR_MSG("Failed to convert to DRM params ");
      goto error;
    }

   for (i = 0; i < dParams.num_planes; i++) {
     ret = drmPrimeFDToHandle(drm_fd, fd, &handle);
     if (ret)
     {
       COMP_ERROR_MSG("Failed to import buffer object. ");
       goto error;
     }

     if (!is_nvidia_drm) {
       memset(&args, 0, sizeof(args));
       args.handle = handle;
       args.mode = DRM_TEGRA_GEM_TILING_MODE_PITCH;
       args.value = 1;

       ret = drmIoctl(drm_fd, DRM_IOCTL_TEGRA_GEM_SET_TILING, &args);
       if (ret < 0)
       {
         COMP_ERROR_MSG("Failed to set tiling parameters ");
         goto error;
       }
     }
     bo_handles[i] = handle;
   }

   if (is_nvidia_drm) {
      static uint64_t modifiers[NVBUF_MAX_PLANES] = { 0 };
      uint64_t hm = 0;
      for (hm = 0; hm < dParams.num_planes; hm++) {
        modifiers[hm] = DRM_FORMAT_MOD_LINEAR;
        //modifiers[hm] = DRM_FORMAT_MOD_NVIDIA_BLOCK_LINEAR_2D(0, 1, 2, 0x06, 0x01);
      }
      if (drmModeAddFB2WithModifiers (drm_fd, width, height,
              dParams.pixel_format, bo_handles, dParams.pitch, dParams.offset,
              modifiers, &fb,
              DRM_MODE_FB_MODIFIERS)) {
        COMP_ERROR_MSG ("Failed to create frame buffer\n");
        goto error;
      }
   } else {
     ret = drmModeAddFB2(drm_fd, width, height, dParams.pixel_format, bo_handles,
                        dParams.pitch, dParams.offset, &fb, flags);

    if (ret)
    {
      COMP_ERROR_MSG("Failed to create fb ");
      goto error;
    }
   }

    // 每個 renderer 接收的已經是 CUDA 分離完成的單片 W x H buffer。
    // offset_y 在本專案版本中只作為第二片面板旋轉 180 度的旗標。
    drmModeCrtcPtr active_crtc = drmModeGetCrtc(drm_fd, drm_crtc_id);
    if (!active_crtc || !active_crtc->mode_valid) {
      if (active_crtc)
        drmModeFreeCrtc(active_crtc);
      COMP_ERROR_MSG("Unable to obtain active CRTC mode");
      goto error;
    }

    uint32_t output_width = active_crtc->mode.hdisplay;
    uint32_t output_height = active_crtc->mode.vdisplay;
    drmModeFreeCrtc(active_crtc);

    if (output_width != width || output_height != height) {
      COMP_ERROR_MSG("DRM output mode does not match the panel buffer: mode="
                     << output_width << "x" << output_height
                     << ", buffer=" << width << "x" << height);
      goto error;
    }

    int plane_index = reservePlaneForCrtc(drm_fd, drm_crtc_id);
    if (plane_index < 0) {
      COMP_ERROR_MSG("No unused DRM plane is compatible with CRTC " << drm_crtc_id);
      goto error;
    }

    // 若此 plane 沒有 rotation property，仍保留未旋轉輸出並只提示一次。
    setPlaneRotation(drm_fd, static_cast<uint32_t>(plane_index), offset_y != 0);

    ret = setPlane(static_cast<uint32_t>(plane_index), fb,
                   0, 0, output_width, output_height,
                   0, 0,
                   output_width << 16, output_height << 16);
    if(ret) {
      COMP_ERROR_MSG("FAILED TO SET PLANE ");
      goto error;
    }

    /* TODO:
     * We get new FDs from camera consumer. Don't do mapping until
     * we can resolve that.
     */
//    map_list.insert(std::make_pair(fd, fb));
  }

  if (last_render_time.tv_sec != 0)
  {
    pthread_mutex_lock(&render_lock);
    last_render_time.tv_sec += render_time_sec;
    last_render_time.tv_nsec += render_time_nsec;
    last_render_time.tv_sec += last_render_time.tv_nsec / 1000000000UL;
    last_render_time.tv_nsec %= 1000000000UL;

    if (isProfilingEnabled())
    {
        struct timeval cur_time;
        gettimeofday(&cur_time, NULL);
        if ((cur_time.tv_sec * 1000000.0 + cur_time.tv_usec) >
                (last_render_time.tv_sec * 1000000.0 +
                 last_render_time.tv_nsec / 1000.0))
        {
            frame_is_late = true;
        }
    }

    pthread_cond_timedwait(&render_cond, &render_lock,
                           &last_render_time);
    pthread_mutex_unlock(&render_lock);
  }
  else
  {
    struct timeval now;

    pthread_mutex_lock(&render_lock);
    gettimeofday(&now, NULL);
    last_render_time.tv_sec = now.tv_sec;
    last_render_time.tv_nsec = now.tv_usec * 1000L;
    pthread_mutex_unlock(&render_lock);
  }

  pthread_mutex_lock(&dequeue_lock);
  if (flippedFd != -1)
  {
    pthread_cond_wait (&dequeue_cond, &dequeue_lock);
  }
  flippedFd = fd;
  pthread_mutex_unlock(&dequeue_lock);
  flipPending = true;

  /* TODO:
   * Don't create/remove fb for each frame but maintain mapping.
   * We will do that once new FD for each frame from consumer is resolved.
   */

  for (i = 0; i < dParams.num_planes; i++)
  {
    drmUtilCloseGemBo (drm_fd,bo_handles[i]);
  }

   if(last_fb)
    drmModeRmFB(drm_fd, last_fb);

  last_fb = fb;

  profiler.finishProcessing(0, frame_is_late);
  return 0;

error:
  COMP_ERROR_MSG("Error in rendering frame ");
  return -1;
}

int
NvDrmRenderer::createDumbBO(int width, int height, int bpp, NvDrmBO *bo)
{
  struct drm_mode_create_dumb creq;
  struct drm_mode_destroy_dumb dreq;
  struct drm_mode_map_dumb mreq;
  int ret;
  uint8_t* map = NULL;

  /* create dumb buffer */
  memset(&creq, 0, sizeof(creq));
  creq.width = width;
  creq.height = height;
  creq.bpp = bpp;
  ret = drmIoctl(drm_fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq);
  if (ret < 0) {
    COMP_ERROR_MSG("cannot create dumb buffer\n");
    return 0;
  }

  /* prepare buffer for memory mapping */
  memset(&mreq, 0, sizeof(mreq));
  mreq.handle = creq.handle;
  ret = drmIoctl(drm_fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq);
  if (ret) {
    COMP_ERROR_MSG("cannot map dumb buffer\n");
    ret = -errno;
    goto err_destroy;
  }

  if (is_nvidia_drm) {
    map = (uint8_t*)mmap(0, creq.size, PROT_READ | PROT_WRITE, MAP_SHARED, drm_fd,
                         mreq.offset);

    if (map == MAP_FAILED) {
      COMP_ERROR_MSG("cannot mmap dumb buffer\n");
      return 0;
    }
  } else {
    map = (uint8_t *) (mreq.offset);
  }

  /* clear the buffer object */
  memset(map, 0x00, creq.size);

  bo->bo_handle = creq.handle;
  bo->width = width;
  bo->height = height;
  bo->pitch = creq.pitch;
  bo->data = map;

  return 1;

err_destroy:
  memset(&dreq, 0, sizeof(dreq));
  dreq.handle = creq.handle;
  drmIoctl(drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
  return 0;
}

int
NvDrmRenderer::setFPS(float fps)
{
  uint64_t render_time_usec;

  if (fps == 0)
  {
    COMP_WARN_MSG("Fps 0 is not allowed. Not changing fps");
    return -1;
  }
  pthread_mutex_lock(&render_lock);
  this->fps = fps;

  render_time_usec = 1000000L / fps;
  render_time_sec = render_time_usec / 1000000;
  render_time_nsec = (render_time_usec % 1000000) * 1000L;
  pthread_mutex_unlock(&render_lock);
  return 0;
}

bool NvDrmRenderer::enableUniversalPlanes (int enable)
{
  return !drmSetClientCap(drm_fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, enable);
}

uint32_t
NvDrmRenderer::createDumbFB(uint32_t width, uint32_t height,
                            uint32_t drm_format, NvDrmFB *fb)
{
  int buf_count;
  int i = 0;
  struct drm_mode_destroy_dumb dreq;
  int ret;

  struct NvBOFormat boFormat = {0};
  if (!get_format_info(drm_format, &boFormat)) {
    COMP_ERROR_MSG("Can't make a FB of type " << drm_format);
    return 0;
  }
  buf_count = boFormat.num_buffers;

  uint32_t buf_id = 0;
  uint32_t bo_handles[4] = {0};
  uint32_t pitches[4] = {0};
  uint32_t offsets[4] = {0};

  /* create dumb buffers */
  for (i = 0; i < buf_count; i++) {
    NvDrmBO *bo = &(fb->bo[i]);
    ret = createDumbBO(width / boFormat.buffers[i].w,
                       height / boFormat.buffers[i].h,
                       boFormat.buffers[i].bpp, bo);
    if (ret < 0) {
      COMP_ERROR_MSG("cannot create dumb buffer ");
      return 0;
    }
    bo_handles[i] = fb->bo[i].bo_handle;
    pitches[i] = fb->bo[i].pitch;
    offsets[i] = 0;
  }

  /* create framebuffer object for the dumb-buffer */
  ret = drmModeAddFB2(drm_fd, width, height, drm_format, bo_handles,
                      pitches, offsets, &buf_id, 0);
  if (ret) {
    COMP_ERROR_MSG("cannot create framebuffer ");
    goto err_destroy;
  }

  fb->fb_id = buf_id;
  fb->width = width;
  fb->height = height;
  fb->format = drm_format;

  return 1;

err_destroy:
  for (i = 0; i < buf_count; i++) {
    memset(&dreq, 0, sizeof(dreq));
    dreq.handle = fb->bo[i].bo_handle;
    drmIoctl(drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
  }

  return 0;
}

int NvDrmRenderer::removeFB(uint32_t fb_id)
{
  return drmModeRmFB(drm_fd, fb_id);
}

int NvDrmRenderer::setPlane(uint32_t pl_index,
                            uint32_t fb_id,
                            uint32_t crtc_x,
                            uint32_t crtc_y,
                            uint32_t crtc_w,
                            uint32_t crtc_h,
                            uint32_t src_x,
                            uint32_t src_y,
                            uint32_t src_w,
                            uint32_t src_h)
{
  int ret = -1;
  drmModePlaneResPtr pl = NULL;
  drmModePlanePtr plane = NULL;
  pl = drmModeGetPlaneResources(drm_fd);
  if (pl) {
    if (pl_index < pl->count_planes) {
      plane = drmModeGetPlane(drm_fd, pl->planes[pl_index]);

      if (plane) {
       ret = drmModeSetPlane(drm_fd, plane->plane_id, drm_crtc_id,
                        fb_id, 0, crtc_x, crtc_y, crtc_w,
                        crtc_h, src_x, src_y,
                        src_w, src_h);

        drmModeFreePlane(plane);
      }
    } else {
      ret = -EINVAL;
    }
    drmModeFreePlaneResources(pl);
    return ret;
  }

  COMP_ERROR_MSG("No plane resource available ");
  return ret;
}

int NvDrmRenderer::getPlaneCount()
{
  drmModePlaneResPtr pl = NULL;
  int count = 0;
  pl = drmModeGetPlaneResources(drm_fd);
  if (pl) {
    count = pl->count_planes;
    drmModeFreePlaneResources(pl);
  }
  return count;
}

int32_t NvDrmRenderer::getPlaneIndex(uint32_t crtc_index,
                                     int32_t* plane_index)
{
  drmModePlaneResPtr pl = NULL;
  uint32_t count = 0;

  if (!plane_index)
    return 0;

  pl = drmModeGetPlaneResources(drm_fd);
  if (pl) {
    for (uint32_t i = 0; i < pl->count_planes; i++) {
      drmModePlanePtr plane;
      plane = drmModeGetPlane(drm_fd, pl->planes[i]);
      plane_index[i] = -1;

      if (plane) {
        //Find the plane is with the given crtc
        if (plane->possible_crtcs & (1 << crtc_index)) {
          plane_index[count] = i;
          count++;
        }
        drmModeFreePlane(plane);
      }
    }
    drmModeFreePlaneResources(pl);
  }

  return count;
}

int NvDrmRenderer::getCrtcCount()
{
  drmModeResPtr resPtr = NULL;
  int count = 0;
  resPtr = drmModeGetResources(drm_fd);
  if (resPtr) {
    count = resPtr->count_crtcs;
    drmModeFreeResources(resPtr);
  }
  return count;
}

int NvDrmRenderer::getEncoderCount()
{
  drmModeResPtr resPtr = NULL;
  int count = 0;
  resPtr = drmModeGetResources(drm_fd);
  if (resPtr) {
    count = resPtr->count_encoders;
    drmModeFreeResources(resPtr);
  }
  return count;
}

NvDrmRenderer *
NvDrmRenderer::createDrmRenderer(const char *name, uint32_t width,
                               uint32_t height, uint32_t w_x, uint32_t w_y,
                               uint32_t connector, uint32_t crtc,
                               struct drm_tegra_hdr_metadata_smpte_2086 metadata,
                               bool streamHDR)
{
  if (!width || ! height) {
    width = 640;
    height = 480;
  }

  NvDrmRenderer* renderer = new NvDrmRenderer(name, width, height, w_x, w_y, connector, crtc, metadata, streamHDR);
  if (renderer && renderer->isInError())
  {
    delete renderer;
    return NULL;
  }
  return renderer;
}
