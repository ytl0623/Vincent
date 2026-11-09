#include "gpu_cal.cuh"
#include <math.h>
#include <stdint.h>

__constant__ int gpu_demura_levels[DEMURA_LEVELS];

void init_gpu_demura_levels(int* host_levels) {
    cudaMemcpyToSymbol(gpu_demura_levels, host_levels, sizeof(int) * DEMURA_LEVELS);
}

__device__ unsigned char interpolation(unsigned short x1, unsigned short y1, unsigned short x2, unsigned short x3, unsigned short y3) {
    float x1_f = (float)x1;
    float x2_f = (float)x2;
    float x3_f = (float)x3;
    float y1_f = (float)y1;
    float y3_f = (float)y3;
    float y2_f = y1_f + ( (x2_f - x1_f) / (x3_f - x1_f) ) * (y3_f - y1_f);
    
    y2_f = (y2_f <= 0.0f) ? 0.0f : (y2_f >= 255.0f) ? 255.0f : y2_f;
    return (unsigned char)roundf(y2_f);
}
__device__ unsigned char pixel_level(unsigned char *d_R, unsigned char *d_G, unsigned char *d_B, 
                                     unsigned char pixel_value, unsigned char main_color, int sub_pixel_idx, int w, int h) {
    
    int panel_res = w * h * DEMURA_COLORS;
    int level = 0;
    
    // 修復: 將原本未宣告的 color_levels 替換為 gpu_demura_levels
    if(pixel_value <= gpu_demura_levels[0]) level = 0;
    else if(pixel_value <= gpu_demura_levels[1]) level = 1;
    else if(pixel_value <= gpu_demura_levels[2]) level = 2;					
    else if(pixel_value <= gpu_demura_levels[3]) level = 3;			
    else if(pixel_value <= gpu_demura_levels[4]) level = 4;			
    else if(pixel_value <= gpu_demura_levels[5]) level = 5;
    else if(pixel_value <= gpu_demura_levels[6]) level = 6;
    else if(pixel_value <= 255) level = 7;
    
    switch (main_color) {
        case REF_R:  
            return interpolation( 
                    (level==0) ? 0.0f : gpu_demura_levels[level-1],
                    (level==0) ? 0.0f : d_R[((level-1)*panel_res)+sub_pixel_idx],
                    pixel_value,
                    (level==7) ? 255.0f : gpu_demura_levels[level],
                    (level==7) ? (d_R[((level-1)*panel_res)+sub_pixel_idx] * (255.0f / (float)gpu_demura_levels[level-1])) : d_R[(level*panel_res)+sub_pixel_idx]
                    );
        case REF_G:  
            return interpolation( 
                    (level==0) ? 0.0f : gpu_demura_levels[level-1],
                    (level==0) ? 0.0f : d_G[((level-1)*panel_res)+sub_pixel_idx],
                    pixel_value,
                    (level==7) ? 255.0f : gpu_demura_levels[level],
                    (level==7) ? (d_G[((level-1)*panel_res)+sub_pixel_idx] * (255.0f / (float)gpu_demura_levels[level-1])) : d_G[(level*panel_res)+sub_pixel_idx]
                    );
        case REF_B:  
            return interpolation( 
                    (level==0) ? 0.0f : gpu_demura_levels[level-1],
                    (level==0) ? 0.0f : d_B[((level-1)*panel_res)+sub_pixel_idx],
                    pixel_value,
                    (level==7) ? 255.0f : gpu_demura_levels[level],
                    (level==7) ? (d_B[((level-1)*panel_res)+sub_pixel_idx] * (255.0f / (float)gpu_demura_levels[level-1])) : d_B[(level*panel_res)+sub_pixel_idx]
                    );
    }
    return 1;
}

__global__ void dg_cal(int *DG, unsigned char *in_frame, int pitch, int w, int h) {
    int thread_idx = threadIdx.x + blockIdx.x * blockDim.x;
    
    if (thread_idx < (w * h)) {
        int x = thread_idx % w;
        int y = thread_idx / w;
        int frame_pixel_idx = y * pitch + x * 4; //frame_pixel_idx(ARGB)
    
        //float scale = (bit_depth == 10) ? 4 : 16; //4096-?1024 : 4096->256
        // 整數四捨五入位移優化 (取代耗時的 float 除法與 roundf)
        int R_index = in_frame[frame_pixel_idx+FRAME_R]*4;
        int r_val = (DG[R_index*DEMURA_COLORS+REF_R] + 8) >> 4;
        in_frame[frame_pixel_idx+FRAME_R] = (unsigned char)((r_val < 0) ? 0 : (r_val > 255) ? 255 : r_val);

        int G_index = in_frame[frame_pixel_idx+FRAME_G]*4;
        int g_val = (DG[G_index*DEMURA_COLORS+REF_G] + 8) >> 4;
        in_frame[frame_pixel_idx+FRAME_G] = (unsigned char)((g_val < 0) ? 0 : (g_val > 255) ? 255 : g_val);

        int B_index = in_frame[frame_pixel_idx+FRAME_B]*4;
        int b_val = (DG[B_index*DEMURA_COLORS+REF_B] + 8) >> 4;
        in_frame[frame_pixel_idx+FRAME_B] = (unsigned char)((b_val < 0) ? 0 : (b_val > 255) ? 255 : b_val);
    }
}

__global__ void dg_cal_dual(const int *DG_L, const int *DG_R, unsigned char *in_frame, int pitch, int w, int h, int split_x) {
    int thread_idx = threadIdx.x + blockIdx.x * blockDim.x;
    
    if (thread_idx < (w * h)) {
        int x = thread_idx % w;
        int y = thread_idx / w;
        int frame_pixel_idx = y * pitch + x * 4; //frame_pixel_idx(ARGB)

        // 雙片模式：左半部 (0 <= x < split_x) 使用 DG_L (Panel 0/上片)
        //          右半部 (split_x <= x < w) 使用 DG_R (Panel 1/下片)
        const int *DG = (x < split_x) ? DG_L : DG_R;
    
        //float scale = (bit_depth == 10) ? 4 : 16; //4096-?1024 : 4096->256
        // 整數四捨五入位移優化 (取代耗時的 float 除法與 roundf)
        int R_index = in_frame[frame_pixel_idx+FRAME_R]*4;
        int r_val = (DG[R_index*DEMURA_COLORS+REF_R] + 8) >> 4;
        in_frame[frame_pixel_idx+FRAME_R] = (unsigned char)((r_val < 0) ? 0 : (r_val > 255) ? 255 : r_val);

        int G_index = in_frame[frame_pixel_idx+FRAME_G]*4;
        int g_val = (DG[G_index*DEMURA_COLORS+REF_G] + 8) >> 4;
        in_frame[frame_pixel_idx+FRAME_G] = (unsigned char)((g_val < 0) ? 0 : (g_val > 255) ? 255 : g_val);

        int B_index = in_frame[frame_pixel_idx+FRAME_B]*4;
        int b_val = (DG[B_index*DEMURA_COLORS+REF_B] + 8) >> 4;
        in_frame[frame_pixel_idx+FRAME_B] = (unsigned char)((b_val < 0) ? 0 : (b_val > 255) ? 255 : b_val);
    }
}

__global__ void cdmc_cal(unsigned char *d_R, unsigned char *d_G, unsigned char *d_B, unsigned char *in_frame, int pitch, int w, int h) {
    int thread_idx = threadIdx.x + blockIdx.x * blockDim.x;

    if(thread_idx < (w * h)) { 
        int x = thread_idx % w;
        int y = thread_idx / w;
        int frame_pixel_idx = y * pitch + x * 4; //input frame_pixel_idx(ARGB)
        int ref_pixel_idx = thread_idx * 3; //ref_pixel_idx(RGB)
        
        // int sub_pixel_sum_R = 0, sub_pixel_sum_G = 0, sub_pixel_sum_B = 0;

        // // Method 0(Original)
        // sub_pixel_sum_R += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_R, w, h); 
        // sub_pixel_sum_R += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_R, w, h); 
        // sub_pixel_sum_R += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_R, w, h); 
        
        // sub_pixel_sum_G += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_G, w, h); 
        // sub_pixel_sum_G += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_G, w, h); 
        // sub_pixel_sum_G += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_G, w, h); 
        
        // sub_pixel_sum_B += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_B, w, h); 
        // sub_pixel_sum_B += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_B, w, h); 
        // sub_pixel_sum_B += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_B, w, h); 
        
        // in_frame[frame_pixel_idx+FRAME_R] = (sub_pixel_sum_R < 0) ? 0 : (sub_pixel_sum_R > 255) ? 255 : (unsigned char)sub_pixel_sum_R;
        // in_frame[frame_pixel_idx+FRAME_G] = (sub_pixel_sum_G < 0) ? 0 : (sub_pixel_sum_G > 255) ? 255 : (unsigned char)sub_pixel_sum_G;
        // in_frame[frame_pixel_idx+FRAME_B] = (sub_pixel_sum_B < 0) ? 0 : (sub_pixel_sum_B > 255) ? 255 : (unsigned char)sub_pixel_sum_B;
        // //in_frame[frame_pixel_idx+FRAME_A] = 0;


        // Method 1(Gamma)
        // Get R, G, B compensation value
        float tR[3];
        tR[0] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_R, w, h); 
        tR[1] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_R, w, h); 
        tR[2] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_R, w, h); 
        float tG[3];
        tG[0] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_G, w, h); 
        tG[1] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_G, w, h); 
        tG[2] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_G, w, h); 
        float tB[3];
        tB[0] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_B, w, h); 
        tB[1] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_B, w, h); 
        tB[2] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_B, w, h); 
        
        //Gray to Lum
        float tGamma = 2.2f;
        // R
        float tR_Lum = 0;
        tR_Lum += pow(tR[0] / 255.0f, tGamma);
        tR_Lum += pow(tR[1] / 255.0f, tGamma);
        tR_Lum += pow(tR[2] / 255.0f, tGamma);
        float tG_Lum = 0;
        tG_Lum += pow(tG[0] / 255.0f, tGamma);
        tG_Lum += pow(tG[1] / 255.0f, tGamma);
        tG_Lum += pow(tG[2] / 255.0f, tGamma);
        float tB_Lum = 0;
        tB_Lum += pow(tB[0] / 255.0f, tGamma);
        tB_Lum += pow(tB[1] / 255.0f, tGamma);
        tB_Lum += pow(tB[2] / 255.0f, tGamma);

        float tIvtGma = 1.0f / tGamma;
        float tR_Rslt = pow(tR_Lum, tIvtGma) * 255.0f;
        float tG_Rslt = pow(tG_Lum, tIvtGma) * 255.0f;
        float tB_Rslt = pow(tB_Lum, tIvtGma) * 255.0f;

        tR_Rslt += 0.5f;
        tG_Rslt += 0.5f;
        tB_Rslt += 0.5f;

        in_frame[frame_pixel_idx+FRAME_R] = (tR_Rslt < 0) ? 0 : (tR_Rslt > 255) ? 255 : (unsigned char)tR_Rslt;
        in_frame[frame_pixel_idx+FRAME_G] = (tG_Rslt < 0) ? 0 : (tG_Rslt > 255) ? 255 : (unsigned char)tG_Rslt;
        in_frame[frame_pixel_idx+FRAME_B] = (tB_Rslt < 0) ? 0 : (tB_Rslt > 255) ? 255 : (unsigned char)tB_Rslt;
        //in_frame[frame_pixel_idx+FRAME_A] = 0;


        // // Method 2(Gamma Left/Right)
        // if(x < w / 2) {
        //     sub_pixel_sum_R += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_R, w, h); 
        //     sub_pixel_sum_R += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_R, w, h); 
        //     sub_pixel_sum_R += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_R, w, h); 
            
        //     sub_pixel_sum_G += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_G, w, h); 
        //     sub_pixel_sum_G += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_G, w, h); 
        //     sub_pixel_sum_G += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_G, w, h); 
            
        //     sub_pixel_sum_B += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_B, w, h); 
        //     sub_pixel_sum_B += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_B, w, h); 
        //     sub_pixel_sum_B += pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_B, w, h); 
            
        //     in_frame[frame_pixel_idx+FRAME_R] = (sub_pixel_sum_R < 0) ? 0 : (sub_pixel_sum_R > 255) ? 255 : (unsigned char)sub_pixel_sum_R;
        //     in_frame[frame_pixel_idx+FRAME_G] = (sub_pixel_sum_G < 0) ? 0 : (sub_pixel_sum_G > 255) ? 255 : (unsigned char)sub_pixel_sum_G;
        //     in_frame[frame_pixel_idx+FRAME_B] = (sub_pixel_sum_B < 0) ? 0 : (sub_pixel_sum_B > 255) ? 255 : (unsigned char)sub_pixel_sum_B;
        //     //in_frame[frame_pixel_idx+FRAME_A] = 0;
        // }
        // else {
        //     // Get R, G, B compensation value
        //     float tR[3];
        //     tR[0] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_R, w, h); 
        //     tR[1] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_R, w, h); 
        //     tR[2] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_R, w, h); 
        //     float tG[3];
        //     tG[0] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_G, w, h); 
        //     tG[1] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_G, w, h); 
        //     tG[2] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_G, w, h); 
        //     float tB[3];
        //     tB[0] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_R], REF_R, ref_pixel_idx+REF_B, w, h); 
        //     tB[1] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_G], REF_G, ref_pixel_idx+REF_B, w, h); 
        //     tB[2] = pixel_level(d_R, d_G, d_B, in_frame[frame_pixel_idx+FRAME_B], REF_B, ref_pixel_idx+REF_B, w, h); 
            
        //     //Gray to Lum
        //     float tGamma = 2.2f;
        //     // R
        //     float tR_Lum = 0;
        //     tR_Lum += pow(tR[0] / 255.0f, tGamma);
        //     tR_Lum += pow(tR[1] / 255.0f, tGamma);
        //     tR_Lum += pow(tR[2] / 255.0f, tGamma);
        //     float tG_Lum = 0;
        //     tG_Lum += pow(tG[0] / 255.0f, tGamma);
        //     tG_Lum += pow(tG[1] / 255.0f, tGamma);
        //     tG_Lum += pow(tG[2] / 255.0f, tGamma);
        //     float tB_Lum = 0;
        //     tB_Lum += pow(tB[0] / 255.0f, tGamma);
        //     tB_Lum += pow(tB[1] / 255.0f, tGamma);
        //     tB_Lum += pow(tB[2] / 255.0f, tGamma);

        //     float tIvtGma = 1.0f / tGamma;
        //     float tR_Rslt = pow(tR_Lum, tIvtGma) * 255.0f;
        //     float tG_Rslt = pow(tG_Lum, tIvtGma) * 255.0f;
        //     float tB_Rslt = pow(tB_Lum, tIvtGma) * 255.0f;

        //     tR_Rslt += 0.5f;
        //     tG_Rslt += 0.5f;
        //     tB_Rslt += 0.5f;

        //     in_frame[frame_pixel_idx+FRAME_R] = (tR_Rslt < 0) ? 0 : (tR_Rslt > 255) ? 255 : (unsigned char)tR_Rslt;
        //     in_frame[frame_pixel_idx+FRAME_G] = (tG_Rslt < 0) ? 0 : (tG_Rslt > 255) ? 255 : (unsigned char)tG_Rslt;
        //     in_frame[frame_pixel_idx+FRAME_B] = (tB_Rslt < 0) ? 0 : (tB_Rslt > 255) ? 255 : (unsigned char)tB_Rslt;
        //     //in_frame[frame_pixel_idx+FRAME_A] = 0;
        // }



    }
}

__device__ unsigned char dmc_pixel_level(unsigned char *ref_Grey_bmps, unsigned char pixel_value, int sub_pixel_idx, int w, int h) {
    
    int panel_res = w * h * DEMURA_COLORS;
    int level = 0;
    
    // 修復: 將原本未宣告的 color_levels 替換為 gpu_demura_levels
    if(pixel_value <= gpu_demura_levels[0]) level = 0;
    else if(pixel_value <= gpu_demura_levels[1]) level = 1;
    else if(pixel_value <= gpu_demura_levels[2]) level = 2;					
    else if(pixel_value <= gpu_demura_levels[3]) level = 3;			
    else if(pixel_value <= gpu_demura_levels[4]) level = 4;			
    else if(pixel_value <= gpu_demura_levels[5]) level = 5;
    else if(pixel_value <= gpu_demura_levels[6]) level = 6;
    else if(pixel_value <= 255) level = 7;
    
     
    return interpolation( 
            (level==0) ? 0.0f : gpu_demura_levels[level-1],
            (level==0) ? 0.0f : ref_Grey_bmps[((level-1)*panel_res)+sub_pixel_idx],
            pixel_value,
            (level==7) ? 255.0f : gpu_demura_levels[level],
            (level==7) ? (ref_Grey_bmps[((level-1)*panel_res)+sub_pixel_idx] * (255.0f / (float)gpu_demura_levels[level-1])) : ref_Grey_bmps[(level*panel_res)+sub_pixel_idx]
            );
}

__global__ void dmc_cal(unsigned char *d_ref_W, unsigned char *in_frame, int pitch, int w, int h) {
    int thread_idx = threadIdx.x + blockIdx.x * blockDim.x;

    if(thread_idx < (w * h)) { 
        int x = thread_idx % w;
        int y = thread_idx / w;
        int frame_pixel_idx = y * pitch + x * 4; 
        int ref_pixel_idx = thread_idx * 3;
        
        int sub_pixel_R = 0, sub_pixel_G = 0, sub_pixel_B = 0;

        sub_pixel_R = dmc_pixel_level(d_ref_W, in_frame[frame_pixel_idx+FRAME_R], ref_pixel_idx+REF_R, w, h);     
        sub_pixel_G = dmc_pixel_level(d_ref_W, in_frame[frame_pixel_idx+FRAME_G], ref_pixel_idx+REF_G, w, h);        
        sub_pixel_B = dmc_pixel_level(d_ref_W, in_frame[frame_pixel_idx+FRAME_B], ref_pixel_idx+REF_B, w, h); 
        
        in_frame[frame_pixel_idx+FRAME_R] = (sub_pixel_R < 0) ? 0 : (sub_pixel_R > 255) ? 255 : (unsigned char)sub_pixel_R;
        in_frame[frame_pixel_idx+FRAME_G] = (sub_pixel_G < 0) ? 0 : (sub_pixel_G > 255) ? 255 : (unsigned char)sub_pixel_G;
        in_frame[frame_pixel_idx+FRAME_B] = (sub_pixel_B < 0) ? 0 : (sub_pixel_B > 255) ? 255 : (unsigned char)sub_pixel_B;
        //in_frame[frame_pixel_idx+FRAME_A] = 0;
    }
}

// 支援 90度、180度、270度旋轉並直接寫入目標 DRM Buffer (RGBA 4-bytes uint32_t)
__global__ void rotate_crop_kernel(
    const unsigned char * __restrict__ d_src, int src_pitch,
    int src_x_offset, int src_y_offset,
    int slice_w, int slice_h,
    unsigned char * __restrict__ d_dst, int dst_pitch,
    int dst_w, int dst_h,
    RotationMode rot_mode)
{
    int x_dst = blockIdx.x * blockDim.x + threadIdx.x;
    int y_dst = blockIdx.y * blockDim.y + threadIdx.y;

    if (x_dst >= dst_w || y_dst >= dst_h) return;

    int x_src_rel = 0;
    int y_src_rel = 0;

    if (rot_mode == ROTATION_CW_90) {
        // 順時針 90 度 (Clockwise 90°)
        // x_dst = slice_h - 1 - y_src_rel
        // y_dst = x_src_rel
        x_src_rel = y_dst;
        y_src_rel = slice_h - 1 - x_dst;
    } else if (rot_mode == ROTATION_CW_270) {
        // 順時針 270 度 (Clockwise 270° / 逆時針 90°)
        // x_dst = y_src_rel
        // y_dst = slice_w - 1 - x_src_rel
        x_src_rel = slice_w - 1 - y_dst;
        y_src_rel = x_dst;
    } else if (rot_mode == ROTATION_CW_180) {
        x_src_rel = slice_w - 1 - x_dst;
        y_src_rel = slice_h - 1 - y_dst;
    } else { // ROTATION_NONE
        x_src_rel = x_dst;
        y_src_rel = y_dst;
    }

    int x_src = src_x_offset + x_src_rel;
    int y_src = src_y_offset + y_src_rel;

    const uint32_t *src_row = reinterpret_cast<const uint32_t *>(d_src + y_src * src_pitch);
    uint32_t *dst_row = reinterpret_cast<uint32_t *>(d_dst + y_dst * dst_pitch);

    dst_row[x_dst] = src_row[x_src];
}

cudaError_t cuda_rotate_crop_rgba(
    const unsigned char *d_src, int src_pitch,
    int src_x_offset, int src_y_offset,
    int slice_w, int slice_h,
    unsigned char *d_dst, int dst_pitch,
    int dst_w, int dst_h,
    RotationMode rot_mode)
{
    dim3 block(32, 16);
    dim3 grid((dst_w + block.x - 1) / block.x,
              (dst_h + block.y - 1) / block.y);

    rotate_crop_kernel<<<grid, block>>>(
        d_src, src_pitch,
        src_x_offset, src_y_offset,
        slice_w, slice_h,
        d_dst, dst_pitch,
        dst_w, dst_h,
        rot_mode);

    return cudaGetLastError();
}
