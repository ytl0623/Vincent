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

//===========
#include <iomanip>
#include <cstdlib>

//=========== catch
#include <signal.h> // 加入 signal 標頭檔

// 新增全域變數做為觸發開關
volatile sig_atomic_t g_trigger_dump = 0;

// 新增訊號處理函式
void handle_sigusr1(int sig) {
    g_trigger_dump = 1; // 收到指令時將開關打開
}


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
};

// 處理 GStreamer 送來的每一幀硬體影像

static GstFlowReturn new_sample_callback(GstAppSink *appsink, gpointer data) {
    context_t *ctx = (context_t *)data;
    static int dec_num = 0;

    GstSample *sample = gst_app_sink_pull_sample(appsink);
    if (!sample) return GST_FLOW_ERROR;

    GstBuffer *buffer = gst_sample_get_buffer(sample);
    GstMapInfo map;
    
    // 映射 GstBuffer 取得底層的 NvBufSurface (NVMM)
    if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        NvBufSurface *cuda_surf = (NvBufSurface *)map.data;

        if (cuda_surf && NvBufSurfaceMapEglImage(cuda_surf, 0) == 0) {
            CUgraphicsResource pResource;
            // 將 NvBufSurface 註冊給 CUDA
            cuGraphicsEGLRegisterImage(&pResource, cuda_surf->surfaceList[0].mappedAddr.eglImage, CU_GRAPHICS_MAP_RESOURCE_FLAGS_NONE);
            
            CUeglFrame eglFrame;
            cuGraphicsResourceGetMappedEglFrame(&eglFrame, pResource, 0, 0);


            // 執行自定義 CUDA 運算
            //gpu_process(eglFrame, NULL, CDMC_swi);
            //gpu_process(eglFrame, ctx->panel_width, ctx->panel_height, NULL, CDMC_swi);
            gpucal_process(eglFrame, NULL);
            cudaDeviceSynchronize(); 

            // ===== 指令觸發截取程式碼 =====
            if (g_trigger_dump) { 
                int pitch = eglFrame.pitch;
                int h = ctx->panel_height;
                int w = ctx->panel_width;
                unsigned char* h_data = (unsigned char*)malloc(pitch * h);
                
                // 從 GPU 拉回運算完的畫面
                cudaMemcpy(h_data, eglFrame.frame.pPitch[0], pitch * h, cudaMemcpyDeviceToHost);
                
                FILE *f = fopen("dp_output_dump.raw", "wb");
                if (f) {
                    fwrite(h_data, 1, pitch * h, f);
                    fclose(f);
                    cout << "\n[Debug] 收到截取指令！成功儲存當下畫面至 dp_output_dump.raw" << endl;
                }
                free(h_data);
                
                // 重置標記，準備接收下一次指令
                g_trigger_dump = 0; 
            }

            cuGraphicsUnregisterResource(pResource);
            NvBufSurfaceUnMapEglImage(cuda_surf, 0);

            // 準備 DRM 顯示 (將處理完的 ARGB 轉換為 DRM 需要的 NV12)
            int active_render_fd;
            if (dec_num < ctx->numRenderBuffers) {
                active_render_fd = ctx->render_fd[dec_num++];
            } else {
                active_render_fd = ctx->drm_renderer->dequeBuffer();
            }
            
            /*
            NvBufSurf::NvCommonTransformParams transform_params = {0};
            transform_params.src_top = 0;
            transform_params.src_left = 0;
            transform_params.src_width = ctx->panel_width;
            transform_params.src_height = ctx->panel_height;
            
            // 明確指定目的 (Destination) 的起始點與長寬
            transform_params.dst_top = 0;
            transform_params.dst_left = 0;
            transform_params.dst_width = ctx->panel_width;
            transform_params.dst_height = ctx->panel_height;
            
            // 關鍵：加入 CROP_SRC 與 CROP_DST 標籤，強制硬體不要自己推斷位移
            transform_params.flag = (NvBufSurfTransform_Transform_Flag)
                                    (NVBUFSURF_TRANSFORM_FILTER | 
                                     NVBUFSURF_TRANSFORM_CROP_SRC | 
                                     NVBUFSURF_TRANSFORM_CROP_DST);
            
            transform_params.filter = NvBufSurfTransformInter_Nearest;

            // 透過 NvBufSurfTransform 從 GStreamer NVMM FD 轉換至 DRM FD
            NvBufSurf::NvTransform(&transform_params, (int)cuda_surf->surfaceList[0].bufferDesc, active_render_fd);
            */

            NvBufSurface *dst_surf = nullptr;
            if (NvBufSurfaceFromFd(active_render_fd, (void**)(&dst_surf)) == 0) {
                NvBufSurfaceCopy(cuda_surf, dst_surf);
            }

            // 推送給螢幕顯示 (Zero-copy 直出)
            ctx->drm_renderer->enqueBuffer(active_render_fd);
        }
        gst_buffer_unmap(buffer, &map);
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
} 

int main(int argc, char *argv[]) {

    //=========== catch
    signal(SIGUSR1, handle_sigusr1);

    if (argc < 2) {
        cerr << "用法: " << argv[0] << " <config.csv>" << endl;
        cerr << "範例: " << argv[0] << " config.csv" << endl;
        return -1;
    }

    const char *config_path = argv[1];
    
    //setenv("CDMC_CONFIG_PATH", config_path, 1);
    setenv("__GL_SYNC_TO_VBLANK", "0", 1);
    
    gst_init(&argc, &argv);
    init_process(config_path);
    ConfigData config;
    parse_config_csv(config_path, &config); 
    
    context_t ctx = {0};
    ctx.panel_width = config.panel_width;
    ctx.panel_height = config.panel_height;


    cout << "[系統] 準備依據 config.csv 啟動虛擬桌面..." << endl;
    string command = "./start_desktop.sh " + to_string(ctx.panel_width) + " " + to_string(ctx.panel_height);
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
    cParams.colorFormat = NVBUF_COLOR_FORMAT_RGBA;  
    cParams.width = ctx.panel_width;
    cParams.height = ctx.panel_height;
    cParams.memtag = NvBufSurfaceTag_VIDEO_CONVERT;
    cParams.memType = NVBUF_MEM_SURFACE_ARRAY;
    cParams.layout = NVBUF_LAYOUT_PITCH;

    for (int i = 0; i < ctx.numRenderBuffers; i++) {
        NvBufSurf::NvAllocate(&cParams, 1, &ctx.render_fd[i]);
    }

    cout << "[模式] Xorg Dummy 桌面擷取 -> CUDA 運算 -> DRM 輸出" << endl;
    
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

    // 阻塞等待 EOS 或錯誤
    GstBus *bus = gst_element_get_bus(pipeline);
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, GST_CLOCK_TIME_NONE, (GstMessageType)(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    gst_message_unref(msg);
    gst_object_unref(bus);

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    
    ctx.drm_renderer->enqueBuffer(-1);
    delete ctx.drm_renderer;
    deinit_process();

    cout << "程式正常結束。" << endl;
    return 0;
}