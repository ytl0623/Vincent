#include <iostream>
#include <fstream>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <cuda.h>
#include <cuda_runtime.h>
#include <cudaEGL.h>

#include "NvVideoDecoder.h"
#include "NvDrmRenderer.h"
#include "NvBufSurface.h"

#include "config.h"
#include "cpu_gpu_bridge.h" 

#include <chrono> 
#include <iomanip>

#define CHUNK_SIZE 4000000

using namespace std;

struct drm_tegra_hdr_metadata_smpte_2086 {
    uint16_t display_primaries[3][2];
    uint16_t white_point[2];
    uint32_t max_display_mastering_luminance;
    uint32_t min_display_mastering_luminance;
};

struct context_t {
    NvVideoDecoder *dec;
    NvDrmRenderer *drm_renderer;
    ifstream *in_file;
    pthread_t dec_capture_loop;
    bool got_error;
    bool got_eos;
    int dec_fd[32];
    int cuda_fd[32];  
    int render_fd[32]; 
    int numCapBuffers;
    int numRenderBuffers;
    int panel_width;
    int panel_height;

    // 效能計算
    uint32_t frame_count;
    double total_buffer_time;
    double total_cuda_time;
};

static int read_decoder_input_chunk(ifstream *stream, NvBuffer *buffer) {
    streamsize bytes_to_read = min((size_t)CHUNK_SIZE, (size_t)buffer->planes[0].length);
    stream->read((char *)buffer->planes[0].data, bytes_to_read);
    buffer->planes[0].bytesused = stream->gcount();
    return 0;
}

static void *dec_capture_loop_fcn(void *arg) {
    context_t *ctx = (context_t *)arg;
    struct v4l2_event ev;
    int ret;
    int dec_num = 0;

    // 1. 等待解碼器解析出影片解析度
    do {
        ret = ctx->dec->dqEvent(ev, 50000);
        if (ret < 0 && errno != EAGAIN) { cerr << "Error in event" << endl; ctx->got_error = true; return NULL; }
    } while (ev.type != V4L2_EVENT_RESOLUTION_CHANGE);

    struct v4l2_format format;
    struct v4l2_crop crop;
    ctx->dec->capture_plane.getFormat(format);
    ctx->dec->capture_plane.getCrop(crop);
    cout << "Video Resolution: " << crop.c.width << "x" << crop.c.height << endl;

    // 2. 建立 DRM 渲染器
    struct drm_tegra_hdr_metadata_smpte_2086 metadata = {0};
    ctx->drm_renderer = NvDrmRenderer::createDrmRenderer("renderer0", crop.c.width, crop.c.height, 0, 0, -1, 0, metadata, false);
    if (!ctx->drm_renderer) { cerr << "Failed to create DRM renderer" << endl; ctx->got_error = true; return NULL; }
    ctx->drm_renderer->setFPS(300);

    // ====================================================================
    // 3. 分配解碼緩衝區 (給硬體解碼器: NV12 + Block Linear)
    // ====================================================================
    int min_dec_buffers;
    ctx->dec->getMinimumCapturePlaneBuffers(min_dec_buffers);
    ctx->numCapBuffers = min_dec_buffers + 5;
    
    NvBufSurf::NvCommonAllocateParams cParams = {0};
    cParams.colorFormat = NVBUF_COLOR_FORMAT_NV12;  
    cParams.width = crop.c.width;
    cParams.height = crop.c.height;
    cParams.memtag = NvBufSurfaceTag_VIDEO_DEC;
    cParams.memType = NVBUF_MEM_SURFACE_ARRAY;
    cParams.layout = NVBUF_LAYOUT_BLOCK_LINEAR;     

    for (int i = 0; i < ctx->numCapBuffers; i++) {
        NvBufSurf::NvAllocate(&cParams, 1, &ctx->dec_fd[i]);
    }
    
    // ====================================================================
    // 3.5 分配 CUDA 專用緩衝區 (給演算法: ARGB + Pitch Linear)
    // ====================================================================
    ctx->numRenderBuffers = 4;
    cParams.colorFormat = NVBUF_COLOR_FORMAT_ARGB;  
    cParams.layout = NVBUF_LAYOUT_PITCH;            

    for (int i = 0; i < ctx->numRenderBuffers; i++) {
        NvBufSurf::NvAllocate(&cParams, 1, &ctx->cuda_fd[i]);
    }

    // ====================================================================
    // 3.6 分配 DRM 渲染緩衝區 (給螢幕顯示: 恢復為 NV12 + Pitch Linear)
    // ====================================================================
    cParams.colorFormat = NVBUF_COLOR_FORMAT_NV12;  
    cParams.layout = NVBUF_LAYOUT_PITCH;

    for (int i = 0; i < ctx->numRenderBuffers; i++) {
        NvBufSurf::NvAllocate(&cParams, 1, &ctx->render_fd[i]);
    }

    ctx->dec->capture_plane.reqbufs(V4L2_MEMORY_DMABUF, ctx->numCapBuffers);
    ctx->dec->capture_plane.setStreamStatus(true);

    for (uint32_t i = 0; i < ctx->dec->capture_plane.getNumBuffers(); i++) {
        struct v4l2_buffer v4l2_buf;
        struct v4l2_plane planes[MAX_PLANES];
        memset(&v4l2_buf, 0, sizeof(v4l2_buf));
        memset(planes, 0, sizeof(planes));
        v4l2_buf.index = i;
        v4l2_buf.m.planes = planes;
        v4l2_buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        v4l2_buf.memory = V4L2_MEMORY_DMABUF;
        v4l2_buf.m.planes[0].m.fd = ctx->dec_fd[i];
        ctx->dec->capture_plane.qBuffer(v4l2_buf, NULL);
    }

    NvBufSurf::NvCommonTransformParams transform_params;
    memset(&transform_params, 0, sizeof(transform_params));
    transform_params.src_width = crop.c.width;
    transform_params.src_height = crop.c.height;
    transform_params.dst_width = crop.c.width;
    transform_params.dst_height = crop.c.height;
    transform_params.flag = NVBUFSURF_TRANSFORM_FILTER;
    transform_params.filter = NvBufSurfTransformInter_Nearest;

    // 4. 主顯示與運算迴圈
    while (!ctx->got_error && !ctx->got_eos) {
        struct v4l2_buffer v4l2_buf;
        struct v4l2_plane planes[MAX_PLANES];
        NvBuffer *dec_buffer;
        memset(&v4l2_buf, 0, sizeof(v4l2_buf));
        memset(planes, 0, sizeof(planes));
        v4l2_buf.m.planes = planes;

        if (ctx->dec->capture_plane.dqBuffer(v4l2_buf, &dec_buffer, NULL, 0) == 0) {
            
            // 開始計算取 Buffer 時間
            auto t_start = std::chrono::high_resolution_clock::now();

            int active_render_fd;
            int active_cuda_fd;
            
            if (dec_num < ctx->numRenderBuffers) {
                active_render_fd = ctx->render_fd[dec_num];
                active_cuda_fd = ctx->cuda_fd[dec_num];
                dec_num++;
            } else {
                active_render_fd = ctx->drm_renderer->dequeBuffer();
                active_cuda_fd = ctx->cuda_fd[dec_num % ctx->numRenderBuffers];
                dec_num++;
            }

            // 【第一層轉換】硬體解碼(NV12) -> 給 CUDA 的 ARGB
            NvBufSurf::NvTransform(&transform_params, ctx->dec_fd[v4l2_buf.index], active_cuda_fd);
            
            // ==============================================================
            //  零拷貝 CUDA 處理區塊 
            // ==============================================================
            NvBufSurface *cuda_surf = NULL;
            NvBufSurfaceFromFd(active_cuda_fd, (void**)&cuda_surf);

            if (NvBufSurfaceMapEglImage(cuda_surf, 0) == 0) {
                CUgraphicsResource pResource;
                cuGraphicsEGLRegisterImage(&pResource, cuda_surf->surfaceList[0].mappedAddr.eglImage, CU_GRAPHICS_MAP_RESOURCE_FLAGS_NONE);

                CUeglFrame eglFrame;
                cuGraphicsResourceGetMappedEglFrame(&eglFrame, pResource, 0, 0);

                // 結束取 Buffer，開始 CUDA 運算
                auto t_buf_end = std::chrono::high_resolution_clock::now();

                gpucal_process(eglFrame,  NULL);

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

                cout << "\r取Buffer: " << fixed << setprecision(2) << buf_ms
                     << " ms | CUDA運算: " << cuda_ms << " ms || FPS: " << current_fps << "    " << flush;

                cuGraphicsUnregisterResource(pResource);
                NvBufSurfaceUnMapEglImage(cuda_surf, 0);
            }
            // ==============================================================
            
            // 【第二層轉換】處理完的 ARGB -> 給 DRM 螢幕的 NV12
            NvBufSurf::NvTransform(&transform_params, active_cuda_fd, active_render_fd);

            // 推送給螢幕顯示
            ctx->drm_renderer->enqueBuffer(active_render_fd);
            
            // 將解碼緩衝區還給硬體繼續下一張
            v4l2_buf.m.planes[0].m.fd = ctx->dec_fd[v4l2_buf.index];
            ctx->dec->capture_plane.qBuffer(v4l2_buf, NULL);
        }
    }
    cout << endl;

    ctx->drm_renderer->enqueBuffer(-1);
    return NULL;
}

int main(int argc, char *argv[]) {
    if (argc < 3) {
        cerr << "Usage: " << argv[0] << " <h264/h265_video_file> <config_csv_path>" << endl;
        return -1;
    }
    
    init_process(argv[2]);

    ConfigData config;
    parse_config_csv(argv[2], &config); 

    context_t ctx = {0};
    ctx.panel_width = config.panel_width;
    ctx.panel_height = config.panel_height;
    ctx.frame_count = 0;
    ctx.total_buffer_time = 0.0;
    ctx.total_cuda_time = 0.0;

    ctx.in_file = new ifstream(argv[1]);
    if (!ctx.in_file->is_open()) return -1;

    string video_path = argv[1];
    uint32_t pixfmt = V4L2_PIX_FMT_H264;
    size_t dot_pos = video_path.rfind('.'); 
    if (dot_pos != string::npos) {
        string ext = video_path.substr(dot_pos);
        if (ext == ".265" || ext == ".h265" || ext == ".hevc") {
            pixfmt = V4L2_PIX_FMT_H265; 
        } 
    }

    ctx.dec = NvVideoDecoder::createVideoDecoder("dec0");
    ctx.dec->subscribeEvent(V4L2_EVENT_RESOLUTION_CHANGE, 0, 0);
    ctx.dec->setOutputPlaneFormat(pixfmt, CHUNK_SIZE);
    ctx.dec->setFrameInputMode(1);
    ctx.dec->output_plane.setupPlane(V4L2_MEMORY_MMAP, 10, true, false);
    ctx.dec->output_plane.setStreamStatus(true);

    pthread_create(&ctx.dec_capture_loop, NULL, dec_capture_loop_fcn, &ctx);

    bool read_eos = false; 
    uint32_t i = 0;
    
    while (!read_eos && !ctx.got_error && i < ctx.dec->output_plane.getNumBuffers()) {
        struct v4l2_buffer v4l2_buf;
        struct v4l2_plane planes[MAX_PLANES];
        memset(&v4l2_buf, 0, sizeof(v4l2_buf));
        memset(planes, 0, sizeof(planes));
        
        NvBuffer *buffer = ctx.dec->output_plane.getNthBuffer(i);
        read_decoder_input_chunk(ctx.in_file, buffer);
        
        v4l2_buf.index = i;
        v4l2_buf.m.planes = planes;
        v4l2_buf.m.planes[0].bytesused = buffer->planes[0].bytesused;
        ctx.dec->output_plane.qBuffer(v4l2_buf, NULL);
        
        if (v4l2_buf.m.planes[0].bytesused == 0) read_eos = true;
        i++;
    }

    while (!read_eos && !ctx.got_error) {
        struct v4l2_buffer v4l2_buf;
        struct v4l2_plane planes[MAX_PLANES];
        memset(&v4l2_buf, 0, sizeof(v4l2_buf));
        memset(planes, 0, sizeof(planes));
        v4l2_buf.m.planes = planes;
        
        ctx.dec->output_plane.dqBuffer(v4l2_buf, NULL, NULL, -1);
        NvBuffer *buffer = ctx.dec->output_plane.getNthBuffer(v4l2_buf.index);
        read_decoder_input_chunk(ctx.in_file, buffer);
        
        v4l2_buf.m.planes[0].bytesused = buffer->planes[0].bytesused;
        ctx.dec->output_plane.qBuffer(v4l2_buf, NULL);
        
        if (v4l2_buf.m.planes[0].bytesused == 0) read_eos = true;
    }

    while (ctx.dec->output_plane.getNumQueuedBuffers() > 0 && !ctx.got_error) {
        struct v4l2_buffer v4l2_buf;
        struct v4l2_plane planes[MAX_PLANES];
        memset(&v4l2_buf, 0, sizeof(v4l2_buf));
        memset(planes, 0, sizeof(planes));
        v4l2_buf.m.planes = planes;
        ctx.dec->output_plane.dqBuffer(v4l2_buf, NULL, NULL, -1);
    }

    ctx.got_eos = true;
    pthread_join(ctx.dec_capture_loop, NULL);

    // 印出最終統計結果
    cout << "\n==================================================" << endl;
    cout << "總處理張數: " << ctx.frame_count << " 張" << endl;
    if (ctx.frame_count > 0) {
        cout << "平均 取Buffer: " << fixed << setprecision(2) << (ctx.total_buffer_time / ctx.frame_count) << " ms" << endl;
        cout << "平均 CUDA運算: " << (ctx.total_cuda_time / ctx.frame_count) << " ms" << endl;
        cout << "整體FPS: " << 1000.0 / ((ctx.total_buffer_time + ctx.total_cuda_time) / ctx.frame_count) << " FPS" << endl;
    }
    cout << "==================================================" << endl;

    delete ctx.drm_renderer;
    delete ctx.dec;
    delete ctx.in_file;
    deinit_process();

    cout << "Video playback completed." << endl;
    return 0;
}