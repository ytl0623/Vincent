# 編譯器設定 (針對 Jetson Orin Nano sm_87)
CXX = g++
CC = gcc
NVCC = /usr/local/cuda/bin/nvcc

TARGET_EXE = X11_GPU_cal_DP_module

# Jetson L4T 與 CUDA 標頭
TEGRA_INC = -I/usr/src/jetson_multimedia_api/include \
            -I/usr/src/jetson_multimedia_api/samples/common/classes \
            -I/usr/local/cuda/include

# 引入 GStreamer 與 DRM 標頭/連結庫
GST_CFLAGS = $(shell pkg-config --cflags gstreamer-1.0 gstreamer-app-1.0)
GST_LIBS = $(shell pkg-config --libs gstreamer-1.0 gstreamer-app-1.0)
DRM_CFLAGS = $(shell pkg-config --cflags libdrm)
DRM_LIBS = $(shell pkg-config --libs libdrm)

# 連結庫路徑與依賴
TEGRA_LIB = -L/usr/lib/aarch64-linux-gnu/tegra -lnvbufsurface -lnvbufsurftransform
CUDA_LIB = -L/usr/local/cuda/lib64 -lcudart -lcuda -lEGL -lgpiod

CXXFLAGS = -Wall -fPIC -O3 $(TEGRA_INC) $(DRM_CFLAGS) $(GST_CFLAGS)
NVCCFLAGS = -O3 -gencode arch=compute_80,code=sm_87 -Xcompiler -fPIC $(TEGRA_INC)

LIBS = -ldrm -lv4l2 -lpthread $(TEGRA_LIB) $(DRM_LIBS) $(CUDA_LIB) $(GST_LIBS)

# CUDA 濾鏡與主程式物件檔
MY_OBJS = main.o gpu_cal.o cpu_gpu_bridge.o bmp_reader.o config.o modules.o

# Jetson 官方的 DRM 類別物件
NV_CLASSES = /usr/src/jetson_multimedia_api/samples/common/classes/NvDrmRenderer.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvElement.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvElementProfiler.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvBuffer.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvBufSurface.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvLogging.o

all: $(TARGET_EXE)

$(TARGET_EXE): $(MY_OBJS)
	$(CXX) -o $@ $^ $(NV_CLASSES) $(LIBS)

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

#%.o: %.c
#	$(CC) $(CXXFLAGS) -c $< -o $@

%.o: %.cu
	$(NVCC) $(NVCCFLAGS) -c $< -o $@

clean:
	rm -f *.o $(TARGET_EXE)