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
#include "gpu_cal.cuh"
#include <chrono>
#include <string>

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

// 專案內部設定函式，實作放在 NvDrmRenderer.cpp。這樣可維持只修改
// .cpp 的需求，不必更動 NVIDIA 的 NvDrmRenderer.h 介面。
void configureDrmOutputSize(uint32_t width, uint32_t height);

// DRM HDR Metadata
struct drm_tegra_hdr_metadata_smpte_2086 {
    uint16_t display_primaries[3][2];
    uint16_t white_point[2];
    uint32_t max_display_mastering_luminance;
    uint32_t min_display_mastering_luminance;
};

static constexpr int MAX_DRM_OUTPUTS = 2;
static constexpr int RENDER_BUFFERS_PER_OUTPUT = 4;

struct drm_output_t {
    NvDrmRenderer *renderer;
    int render_fd[RENDER_BUFFERS_PER_OUTPUT];
    int next_initial_buffer;
    int source_x;
    int source_y;
    int slice_w;
    int slice_h;
    RotationMode rot_mode;
};

struct context_t {
    drm_output_t outputs[MAX_DRM_OUTPUTS];
    int output_count;
    int canvas_width;
    int canvas_height;
    int output_width;
    int output_height;

    // 效能計算
    uint64_t frame_count;
    double batch_buffer_time;
    double batch_cuda_time;
    double batch_drm_time;
};

// 使用 CUDA Kernel 擷取補償畫面的指定區域，並依照指定角度旋轉寫入 DRM buffer。
// 來源與目的都是 RGBA pitch-linear surface。
static bool copy_and_rotate_cuda_region_to_drm_buffer(const CUeglFrame &src_frame,
                                                      int source_x,
                                                      int source_y,
                                                      int slice_w,
                                                      int slice_h,
                                                      int dst_w,
                                                      int dst_h,
                                                      RotationMode rot_mode,
                                                      int dst_fd) {
    NvBufSurface *dst_surface = nullptr;
    if (NvBufSurfaceFromFd(dst_fd, reinterpret_cast<void **>(&dst_surface)) != 0 ||
        !dst_surface) {
        cerr << "[錯誤] NvBufSurfaceFromFd failed, fd=" << dst_fd << endl;
        return false;
    }

    if (NvBufSurfaceMapEglImage(dst_surface, 0) != 0) {
        cerr << "[錯誤] NvBufSurfaceMapEglImage failed, fd=" << dst_fd << endl;
        return false;
    }

    CUgraphicsResource dst_resource = nullptr;
    CUresult cu_result = cuGraphicsEGLRegisterImage(
        &dst_resource,
        dst_surface->surfaceList[0].mappedAddr.eglImage,
        CU_GRAPHICS_MAP_RESOURCE_FLAGS_NONE);
    if (cu_result != CUDA_SUCCESS) {
        NvBufSurfaceUnMapEglImage(dst_surface, 0);
        cerr << "[錯誤] cuGraphicsEGLRegisterImage failed, fd=" << dst_fd << endl;
        return false;
    }

    CUeglFrame dst_frame;
    cu_result = cuGraphicsResourceGetMappedEglFrame(
        &dst_frame, dst_resource, 0, 0);

    bool success = false;
    if (cu_result == CUDA_SUCCESS &&
        src_frame.frameType == CU_EGL_FRAME_TYPE_PITCH &&
        dst_frame.frameType == CU_EGL_FRAME_TYPE_PITCH) {
        cudaError_t copy_result = cuda_rotate_crop_rgba(
            static_cast<const unsigned char *>(src_frame.frame.pPitch[0]),
            src_frame.pitch,
            source_x,
            source_y,
            slice_w,
            slice_h,
            static_cast<unsigned char *>(dst_frame.frame.pPitch[0]),
            dst_frame.pitch,
            dst_w,
            dst_h,
            rot_mode);
        success = (copy_result == cudaSuccess);
        if (!success) {
            cerr << "[錯誤] cuda_rotate_crop_rgba failed: "
                 << cudaGetErrorString(copy_result) << endl;
        }
    } else {
        cerr << "[錯誤] DRM copy 需要 CUDA pitch-linear EGL frame" << endl;
    }

    cuGraphicsUnregisterResource(dst_resource);
    NvBufSurfaceUnMapEglImage(dst_surface, 0);
    return success;
}

// 處理 GStreamer 送來的每一幀硬體影像

static GstFlowReturn new_sample_callback(GstAppSink *appsink, gpointer data) {
    context_t *ctx = (context_t *)data;

    auto t_start = std::chrono::high_resolution_clock::now();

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

            auto t_buf_end = std::chrono::high_resolution_clock::now();

            // 執行自定義 CUDA 運算
            //gpu_process(eglFrame, NULL, CDMC_swi);
            //gpu_process(eglFrame, ctx->panel_width, ctx->panel_height, NULL, CDMC_swi);
            gpucal_process(eglFrame, NULL);
            cudaError_t sync_err = cudaDeviceSynchronize(); 
            if (sync_err != cudaSuccess) {
                cerr << "[錯誤] gpucal_process 執行失敗: " << cudaGetErrorString(sync_err) << endl;
                cudaGetLastError(); // 清除殘留錯誤，避免污染後續旋轉裁切流程
            }

            auto t_cuda_end = std::chrono::high_resolution_clock::now();

            // ===== 指令觸發截取程式碼 =====
            if (g_trigger_dump) { 
                int pitch = eglFrame.pitch;
                int h = ctx->canvas_height;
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

            for (int output_index = 0; output_index < ctx->output_count; ++output_index) {
                drm_output_t &output = ctx->outputs[output_index];
                int active_render_fd;

                if (output.next_initial_buffer < RENDER_BUFFERS_PER_OUTPUT) {
                    active_render_fd = output.render_fd[output.next_initial_buffer++];
                } else {
                    active_render_fd = output.renderer->dequeBuffer();
                }

                if (!copy_and_rotate_cuda_region_to_drm_buffer(
                        eglFrame,
                        output.source_x,
                        output.source_y,
                        output.slice_w,
                        output.slice_h,
                        ctx->output_width,
                        ctx->output_height,
                        output.rot_mode,
                        active_render_fd)) {
                    cerr << "[錯誤] 無法擷取並旋轉補償後畫面的區域給 DRM output "
                         << output_index << endl;
                    continue;
                }

                output.renderer->enqueBuffer(active_render_fd);
            }

            auto t_drm_end = std::chrono::high_resolution_clock::now();

            cuGraphicsUnregisterResource(pResource);
            NvBufSurfaceUnMapEglImage(cuda_surf, 0);

            // 效能計算與即時輸出
            double buf_ms  = std::chrono::duration<double, std::milli>(t_buf_end - t_start).count();
            double cuda_ms = std::chrono::duration<double, std::milli>(t_cuda_end - t_buf_end).count();
            double drm_ms  = std::chrono::duration<double, std::milli>(t_drm_end - t_cuda_end).count();

            ctx->batch_buffer_time += buf_ms;
            ctx->batch_cuda_time   += cuda_ms;
            ctx->batch_drm_time    += drm_ms;
            ctx->frame_count++;

            constexpr int REPORT_INTERVAL = 120; // 每 120 幀（約 1~2 秒）輸出一次區間平均
            if (ctx->frame_count % REPORT_INTERVAL == 0) {
                double avg_buf  = ctx->batch_buffer_time / REPORT_INTERVAL;
                double avg_cuda = ctx->batch_cuda_time / REPORT_INTERVAL;
                double avg_drm  = ctx->batch_drm_time / REPORT_INTERVAL;
                double avg_total = avg_buf + avg_cuda + avg_drm;
                double fps = (avg_total > 0.0) ? (1000.0 / avg_total) : 0.0;

                cout << "[效能監控] 幀數: " << ctx->frame_count 
                     << " | 平均單張: " << fixed << setprecision(2) << avg_total << " ms "
                     << "(取Buffer: " << avg_buf << " ms, "
                     << "CUDA運算: " << avg_cuda << " ms, "
                     << "DRM輸出: " << avg_drm << " ms) | "
                     << "即時FPS: " << fps << endl;

                ctx->batch_buffer_time = 0.0;
                ctx->batch_cuda_time   = 0.0;
                ctx->batch_drm_time    = 0.0;
            }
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
    ctx.canvas_width = config.panel_width;
    ctx.canvas_height = config.panel_height;

    if ((ctx.canvas_width == 1036 && ctx.canvas_height == 660) ||
        (ctx.canvas_width == 1920 && ctx.canvas_height == 1080)) {
        // 單螢幕模式：不旋轉
        ctx.output_count = 1;
        ctx.output_width = ctx.canvas_width;
        ctx.output_height = ctx.canvas_height;
        ctx.outputs[0].source_x = 0;
        ctx.outputs[0].source_y = 0;
        ctx.outputs[0].slice_w = ctx.canvas_width;
        ctx.outputs[0].slice_h = ctx.canvas_height;
        ctx.outputs[0].rot_mode = ROTATION_NONE;

        cout << "[模式] 單螢幕模式 (" << ctx.canvas_width << "x" << ctx.canvas_height
             << ", 不旋轉)：Xorg Dummy 桌面 @ 120Hz -> CUDA 補償 -> DRM 單輸出 @ 120Hz" << endl;
    } else if (ctx.canvas_width == 1320 && ctx.canvas_height == 1036) {
        // 橫向 2W x 1H 雙螢幕模式：
        // 大桌面為 1320x1036，左半部 (660x1036) 順時針轉 90 度輸出至 output 0 (上片: 1036x660)
        // 右半部 (660x1036) 順時針轉 270 度輸出至 output 1 (下片: 1036x660)
        ctx.output_count = 2;
        ctx.output_width = 1036;
        ctx.output_height = 660;

        int slice_w = ctx.canvas_width / 2; // 660
        int slice_h = ctx.canvas_height;     // 1036

        ctx.outputs[0].source_x = 0;
        ctx.outputs[0].source_y = 0;
        ctx.outputs[0].slice_w = slice_w;
        ctx.outputs[0].slice_h = slice_h;
        ctx.outputs[0].rot_mode = ROTATION_CW_90;

        ctx.outputs[1].source_x = slice_w;
        ctx.outputs[1].source_y = 0;
        ctx.outputs[1].slice_w = slice_w;
        ctx.outputs[1].slice_h = slice_h;
        ctx.outputs[1].rot_mode = ROTATION_CW_270;

        cout << "[模式] 橫向 2W x 1H 雙螢幕模式 (1320x1036, 旋轉)：Xorg Dummy 桌面 (" << ctx.canvas_width << "x" << ctx.canvas_height
             << ") @ 120Hz -> CUDA 補償 -> CUDA 切片旋轉 (上片 CW 90°, 下片 CW 270°) -> DRM 雙輸出 ("
             << ctx.output_width << "x" << ctx.output_height << ") @ 120Hz" << endl;
    } else {
        // 通用降級邏輯 (Fallback)
        if ((ctx.canvas_width % 2) == 0 && ctx.canvas_width > ctx.canvas_height) {
            ctx.output_count = 2;
            ctx.output_width = ctx.canvas_height;
            ctx.output_height = ctx.canvas_width / 2;

            int slice_w = ctx.canvas_width / 2;
            int slice_h = ctx.canvas_height;

            ctx.outputs[0].source_x = 0;
            ctx.outputs[0].source_y = 0;
            ctx.outputs[0].slice_w = slice_w;
            ctx.outputs[0].slice_h = slice_h;
            ctx.outputs[0].rot_mode = ROTATION_CW_90;

            ctx.outputs[1].source_x = slice_w;
            ctx.outputs[1].source_y = 0;
            ctx.outputs[1].slice_w = slice_w;
            ctx.outputs[1].slice_h = slice_h;
            ctx.outputs[1].rot_mode = ROTATION_CW_270;

            cout << "[模式] 通用 2W x 1H 雙螢幕模式 (" << ctx.canvas_width << "x" << ctx.canvas_height << ", 旋轉)："
                 << "Xorg Dummy 桌面 -> CUDA 補償 -> CUDA 切片旋轉 (上片 CW 90°, 下片 CW 270°) -> DRM 雙輸出 ("
                 << ctx.output_width << "x" << ctx.output_height << ") @ 120Hz" << endl;
        } else {
            ctx.output_count = 1;
            ctx.output_width = ctx.canvas_width;
            ctx.output_height = ctx.canvas_height;

            ctx.outputs[0].source_x = 0;
            ctx.outputs[0].source_y = 0;
            ctx.outputs[0].slice_w = ctx.canvas_width;
            ctx.outputs[0].slice_h = ctx.canvas_height;
            ctx.outputs[0].rot_mode = ROTATION_NONE;

            cout << "[模式] 通用單螢幕模式 (" << ctx.canvas_width << "x" << ctx.canvas_height << ", 不旋轉)："
                 << "Xorg Dummy 桌面 -> CUDA 補償 -> DRM 單輸出 (不旋轉, "
                 << ctx.output_width << "x" << ctx.output_height << ") @ 120Hz" << endl;
        }
    }

    configureDrmOutputSize(ctx.output_width, ctx.output_height);


    cout << "[系統] 準備依據 config.csv 啟動虛擬桌面 (120Hz)..." << endl;
    string command = "./start_desktop.sh " + to_string(ctx.canvas_width) + " " + to_string(ctx.canvas_height) + " 120";
    int result = system(command.c_str());

    if (result == 0) {
        cout << "[系統] 虛擬桌面已成功啟動，解析度: "
             << ctx.canvas_width << "x" << ctx.canvas_height << " @ 120Hz" << endl;
    } else {
        cerr << "[錯誤] 虛擬桌面啟動失敗！請確認腳本權限與密碼設定。" << endl;
        return -1; 
    }

    // 每個 renderer 接收單片 W x H buffer
    struct drm_tegra_hdr_metadata_smpte_2086 metadata = {0};
    int connector[MAX_DRM_OUTPUTS] = {0, 1};
    int crtc[MAX_DRM_OUTPUTS] = {-1, -1};
    // 旋轉已由 CUDA Kernel 處理，DRM Plane 不需額外硬體旋轉
    bool rotate_180[MAX_DRM_OUTPUTS] = {false, false};

    for (int i = 0; i < ctx.output_count; ++i) {
        string renderer_name = "renderer" + to_string(i);

        ctx.outputs[i].renderer = NvDrmRenderer::createDrmRenderer(
            renderer_name.c_str(),
            ctx.output_width,
            ctx.output_height,
            0,
            rotate_180[i] ? 1 : 0, // 此專案版本以 w_y 傳遞 DRM 旋轉旗標
            connector[i],
            crtc[i],
            metadata,
            false);

        if (!ctx.outputs[i].renderer) {
            cerr << "[錯誤] DRM output " << i << " 建立失敗；connector="
                 << connector[i] << ", crtc=" << crtc[i] << endl;
            return -1;
        }
        ctx.outputs[i].renderer->setFPS(120);
    }

    // 分配 DRM 渲染緩衝區 (NV12 + Pitch Linear)
    NvBufSurf::NvCommonAllocateParams cParams = {0};
    cParams.colorFormat = NVBUF_COLOR_FORMAT_RGBA;  
    cParams.width = ctx.output_width;
    cParams.height = ctx.output_height;
    cParams.memtag = NvBufSurfaceTag_VIDEO_CONVERT;
    cParams.memType = NVBUF_MEM_SURFACE_ARRAY;
    cParams.layout = NVBUF_LAYOUT_PITCH;

    for (int output_index = 0; output_index < ctx.output_count; ++output_index) {
        for (int i = 0; i < RENDER_BUFFERS_PER_OUTPUT; ++i) {
            NvBufSurf::NvAllocate(&cParams, 1, &ctx.outputs[output_index].render_fd[i]);
        }
    }

    
    // 固定的 GStreamer 管線：抓取背景虛擬桌面 DISPLAY=:1 (120 FPS)
    gchar *pipeline_str = g_strdup_printf(
        "ximagesrc display-name=:1 use-damage=0 ! video/x-raw, framerate=120/1 ! "
        "nvvidconv ! video/x-raw(memory:NVMM), width=%d, height=%d, format=RGBA ! appsink name=mysink sync=false max-buffers=1 drop=true",
        ctx.canvas_width, ctx.canvas_height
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
    
    for (int i = 0; i < ctx.output_count; ++i) {
        ctx.outputs[i].renderer->enqueBuffer(-1);
        delete ctx.outputs[i].renderer;
    }
    deinit_process();

    cout << "程式正常結束。" << endl;
    return 0;
}
