#include <iostream>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <cuda.h>
#include <cuda_runtime.h>
#include <cudaEGL.h>
#include <gst/gst.h>
#include <gst/app/gstappsink.h>

#include "NvDrmRenderer.h"
#include "NvBufSurface.h"
#include "config.h"
#include "cpu_gpu_bridge.h" 
#include <chrono>
#include <iomanip>
#include <cstdlib>

using namespace std;

// DRM HDR Metadata
struct drm_tegra_hdr_metadata_smpte_2086 {
    uint16_t display_primaries[3][2];
    uint16_t white_point[2];
    uint32_t max_display_mastering_luminance;
    uint32_t min_display_mastering_luminance;
};

struct context_t {
    NvDrmRenderer *drm_renderer;
    int render_fd[4]; 
    int numRenderBuffers;
    int panel_width;
    int panel_height;
    
    // 效能計算
    uint32_t frame_count;
    double total_buffer_time;
    double total_cuda_time;
};

// 處理 GStreamer 送來的每一幀硬體影像
static GstFlowReturn new_sample_callback(GstAppSink *appsink, gpointer data) {
    context_t *ctx = (context_t *)data;
    static int dec_num = 0;

    GstSample *sample = gst_app_sink_pull_sample(appsink);
    if (!sample) return GST_FLOW_ERROR;

    GstBuffer *buffer = gst_sample_get_buffer(sample);
    GstMapInfo map;
    
    // 開始計算取 Buffer 時間
    auto t_start = std::chrono::high_resolution_clock::now();
    
    // 映射 GstBuffer 取得底層的 NvBufSurface (NVMM)
    if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        NvBufSurface *cuda_surf = (NvBufSurface *)map.data;

        if (cuda_surf && NvBufSurfaceMapEglImage(cuda_surf, 0) == 0) {
            CUgraphicsResource pResource;
            // 將 NvBufSurface 註冊給 CUDA
            cuGraphicsEGLRegisterImage(&pResource, cuda_surf->surfaceList[0].mappedAddr.eglImage, CU_GRAPHICS_MAP_RESOURCE_FLAGS_NONE);
            
            CUeglFrame eglFrame;
            cuGraphicsResourceGetMappedEglFrame(&eglFrame, pResource, 0, 0);

            // 結束取 Buffer，開始 CUDA 運算
            auto t_buf_end = std::chrono::high_resolution_clock::now();

            // 執行自定義 CUDA 運算
            gpucal_process(eglFrame, NULL);
            cudaDeviceSynchronize(); 

            // 結束 CUDA 運算
            auto t_cuda_end = std::chrono::high_resolution_clock::now();

            double buf_ms = std::chrono::duration<double, std::milli>(t_buf_end - t_start).count();
            double cuda_ms = std::chrono::duration<double, std::milli>(t_cuda_end - t_buf_end).count();
            double frame_ms = buf_ms + cuda_ms;
            double current_fps = 1000.0 / frame_ms;

            ctx->frame_count++;
            ctx->total_buffer_time += buf_ms;
            ctx->total_cuda_time += cuda_ms;

           cout << "\033[2K\r"
                << "取Buffer: " << fixed << setprecision(2) << buf_ms
                << " ms | CUDA運算: " << cuda_ms << " ms || FPS: " << current_fps 
                << flush;

            cuGraphicsUnregisterResource(pResource);
            NvBufSurfaceUnMapEglImage(cuda_surf, 0);

            // 準備 DRM 顯示 (將處理完的 ARGB 轉換為 DRM 需要的 NV12)
            int active_render_fd;
            if (dec_num < ctx->numRenderBuffers) {
                active_render_fd = ctx->render_fd[dec_num++];
            } else {
                active_render_fd = ctx->drm_renderer->dequeBuffer();
            }

            NvBufSurf::NvCommonTransformParams transform_params = {0};
            transform_params.src_width = ctx->panel_width;
            transform_params.src_height = ctx->panel_height;
            transform_params.dst_width = ctx->panel_width;
            transform_params.dst_height = ctx->panel_height;
            transform_params.flag = NVBUFSURF_TRANSFORM_FILTER;
            transform_params.filter = NvBufSurfTransformInter_Nearest;

            // 透過 NvBufSurfTransform 從 GStreamer NVMM FD 轉換至 DRM FD
            NvBufSurf::NvTransform(&transform_params, (int)cuda_surf->surfaceList[0].bufferDesc, active_render_fd);

            // 推送給螢幕顯示 (Zero-copy 直出)
            ctx->drm_renderer->enqueBuffer(active_render_fd);
        }
        gst_buffer_unmap(buffer, &map);
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
} 

int main(int argc, char *argv[]) {

    freopen("/dev/null", "w", stderr);
    
    // 【加入這行】強制將 GStreamer 的除錯等級降到最低
    setenv("GST_DEBUG", "0", 1);

    if (argc < 2) {
        cerr << "用法: " << argv[0] << " <config.csv>" << endl;
        cerr << "範例: " << argv[0] << " config.csv" << endl;
        return -1;
    }

    const char *config_path = argv[1];
    
    setenv("__GL_SYNC_TO_VBLANK", "0", 1);
    
    gst_init(&argc, &argv);
    init_process(config_path);
    ConfigData config;
    parse_config_csv(config_path, &config); 
    
    context_t ctx = {0};
    ctx.panel_width = config.panel_width;
    ctx.panel_height = config.panel_height;
    ctx.frame_count = 0;
    ctx.total_buffer_time = 0.0;
    ctx.total_cuda_time = 0.0;

    cout << "[系統] 準備依據 config.csv 啟動虛擬桌面..." << endl;
    string command = "/home/vincent/VincentZhu/CDMC/X11_GPU_cal_DP_module/start_desktop.sh " + to_string(ctx.panel_width) + " " + to_string(ctx.panel_height) + " > /dev/null 2>&1";
    int result = system(command.c_str());

    if (result == 0) {
        cout << "[系統] 虛擬桌面已成功啟動，解析度: " << ctx.panel_width << "x" << ctx.panel_height << endl;
    } else {
        cerr << "[錯誤] 虛擬桌面啟動失敗！請確認腳本權限與密碼設定。" << endl;
        return -1; 
    }

    // 建立 DRM 渲染器
    struct drm_tegra_hdr_metadata_smpte_2086 metadata = {0};
    ctx.drm_renderer = NvDrmRenderer::createDrmRenderer("renderer0", ctx.panel_width, ctx.panel_height, 0, 0, -1, 0, metadata, false);
    if (!ctx.drm_renderer) { cerr << "Failed to create DRM renderer" << endl; return -1; }
    ctx.drm_renderer->setFPS(60);

    // 分配 DRM 渲染緩衝區 (NV12 + Pitch Linear)
    ctx.numRenderBuffers = 4;
    NvBufSurf::NvCommonAllocateParams cParams = {0};
    cParams.colorFormat = NVBUF_COLOR_FORMAT_NV12;  
    cParams.width = ctx.panel_width;
    cParams.height = ctx.panel_height;
    cParams.memtag = NvBufSurfaceTag_VIDEO_CONVERT;
    cParams.memType = NVBUF_MEM_SURFACE_ARRAY;
    cParams.layout = NVBUF_LAYOUT_PITCH;

    for (int i = 0; i < ctx.numRenderBuffers; i++) {
        NvBufSurf::NvAllocate(&cParams, 1, &ctx.render_fd[i]);
    }

    cout << "[模式] Xorg Dummy 桌面擷取 -> CUDA 運算 -> DRM 輸出" << endl;
    cout << "Video Resolution: " << ctx.panel_width << "x" << ctx.panel_height << endl;
    
    // 固定的 GStreamer 管線：抓取背景虛擬桌面 DISPLAY=:1
    gchar *pipeline_str = g_strdup_printf(
        "ximagesrc display-name=:1 use-damage=0 ! video/x-raw, framerate=60/1 ! "
        "nvvidconv ! video/x-raw(memory:NVMM), width=%d, height=%d, format=RGBA ! appsink name=mysink sync=true",
        ctx.panel_width, ctx.panel_height
    );

    GstElement *pipeline = gst_parse_launch(pipeline_str, NULL);
    g_free(pipeline_str);
    if (!pipeline) { cerr << "管線建立失敗" << endl; return -1; }

    // 設定 AppSink 回呼函數，將影像引入 C++ 控制流
    GstElement *appsink = gst_bin_get_by_name(GST_BIN(pipeline), "mysink");
    g_object_set(appsink, "emit-signals", TRUE, NULL);
    g_signal_connect(appsink, "new-sample", G_CALLBACK(new_sample_callback), &ctx);
    gst_object_unref(appsink);

    cout << "啟動主運算迴圈..." << endl;
    gst_element_set_state(pipeline, GST_STATE_PLAYING);

    int run_time_seconds = 40; 
    cout << "[系統] 程式將在 " << run_time_seconds << " 秒後自動結算並退出..." << endl;

    // 阻塞等待 EOS 或錯誤，加入超時機制 (GST_SECOND 將秒數轉為奈秒)
    GstBus *bus = gst_element_get_bus(pipeline);
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, run_time_seconds * GST_SECOND, (GstMessageType)(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    
    if (msg == NULL) {
        // 強制加上 \r 確保回到行首
        cout << "\r\n\r[系統] 指定時間 (" << run_time_seconds << " 秒) 已達，準備停止串流...\r\n";
    } else {
        gst_message_unref(msg);
    }
    gst_object_unref(bus);

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    
    ctx.drm_renderer->enqueBuffer(-1);

    // 印出最終統計結果 (全部改用 \r...\r\n 強制排版)
    cout << "\r==================================================\r\n";
    cout << "\r解析度: " << ctx.panel_width << "x" << ctx.panel_height << "\r\n";
    cout << "\r總處理張數: " << ctx.frame_count << " 張\r\n";
    if (ctx.frame_count > 0) {
        cout << "\r平均 取Buffer: " << fixed << setprecision(2) << (ctx.total_buffer_time / ctx.frame_count) << " ms\r\n";
        cout << "\r平均 CUDA運算: " << (ctx.total_cuda_time / ctx.frame_count) << " ms\r\n";
        cout << "\r整體FPS: " << 1000.0 / ((ctx.total_buffer_time + ctx.total_cuda_time) / ctx.frame_count) << " FPS\r\n";
    }
    cout << "\r==================================================\r\n";

    delete ctx.drm_renderer;
    deinit_process();

    cout << "\r程式正常結束。\r\n";
    return 0;
}