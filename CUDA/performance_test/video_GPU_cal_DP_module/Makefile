CXX = g++
NVCC = /usr/local/cuda/bin/nvcc
TARGET_EXE = simple_video_drm

TEGRA_INC = -I/usr/src/jetson_multimedia_api/include \
            -I/usr/src/jetson_multimedia_api/samples/common/classes \
            -I/usr/local/cuda/include

TEGRA_LIB = -L/usr/lib/aarch64-linux-gnu/tegra -lnvbufsurface -lnvbufsurftransform
CUDA_LIB = -L/usr/local/cuda/lib64 -lcudart -lcuda -lEGL -lgpiod

DRM_CFLAGS = $(shell pkg-config --cflags libdrm)
DRM_LIBS = $(shell pkg-config --libs libdrm)

CXXFLAGS = -Wall -fPIC -O3 $(TEGRA_INC) $(DRM_CFLAGS)

# 針對 Jetson Orin Nano 加入 sm_87 架構最佳化
NVCCFLAGS = -O3 -Xcompiler -fPIC $(TEGRA_INC) -gencode arch=compute_87,code=sm_87

LIBS = -ldrm -lv4l2 -lpthread $(TEGRA_LIB) $(DRM_LIBS) $(CUDA_LIB)

# 加入重構後新增的 filter_modules.o
MY_OBJS = gpu_cal.o cpu_gpu_bridge.o bmp_reader.o config.o modules.o

NV_CLASSES = /usr/src/jetson_multimedia_api/samples/common/classes/NvDrmRenderer.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvVideoDecoder.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvV4l2Element.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvV4l2ElementPlane.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvElement.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvElementProfiler.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvBuffer.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvBufSurface.o \
             /usr/src/jetson_multimedia_api/samples/common/classes/NvLogging.o

all: $(TARGET_EXE)

$(TARGET_EXE): main.o $(MY_OBJS)
	$(CXX) -o $@ $^ $(NV_CLASSES) $(LIBS)

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

%.o: %.cu
	$(NVCC) $(NVCCFLAGS) -c $< -o $@

clean:
	rm -f *.o $(TARGET_EXE)