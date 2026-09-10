#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "bmp_reader.h"
#include "config.h"

#define COLOR_FORMAT_RGB

#ifdef COLOR_FORMAT_RGB
#define R 0
#define G 1
#define B 2
#endif

int get_next_file(DIR *dir, char *filename, int max_len) {
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_type == 4) continue; 
        strncpy(filename, entry->d_name, max_len - 1);
        filename[max_len - 1] = '\0';
        return 1; 
    }
    return 0; 
}

int read_bmp(const char *filename, unsigned char *bmp_data, int panel_w, int panel_h){
    FILE* file = fopen(filename, "rb");
    if (!file) {
        printf("Can't open file: %s\n", filename);
        return 1;
    }

    int bmp_start_idx, width, height;
    fseek(file, 10, SEEK_SET);
    fread(&bmp_start_idx, 4, 1, file);
    fseek(file, 18, SEEK_SET);
    fread(&width, 4, 1, file);
    fread(&height, 4, 1, file);

    if (panel_w != width || panel_h != height) {
        printf("file: %s\n size not match! Panel: %d*%d, BMP: %d*%d\n", filename, panel_w, panel_h, width, height);
        fclose(file); 
        return 1;    
    }
    
    int row_padded = (width * DEMURA_COLORS + DEMURA_COLORS) & (~DEMURA_COLORS);
    fseek(file, bmp_start_idx, SEEK_SET);
    
    unsigned char* row_buffer = (unsigned char*)malloc(row_padded);
    for (int i = 0; i < height; i++) {
        fread(row_buffer, 1, row_padded, file);

        #ifdef COLOR_FORMAT_RGB
            int offset = (height - 1 - i) * width * DEMURA_COLORS;
            for (int j = 0; j < width; j++) {
                int buf_idx = j * DEMURA_COLORS;
                int out_idx = offset + buf_idx; 
                bmp_data[out_idx + R] = row_buffer[buf_idx + B]; 
                bmp_data[out_idx + G] = row_buffer[buf_idx + G]; 
                bmp_data[out_idx + B] = row_buffer[buf_idx + R]; 
            }
        #endif
    }
    free(row_buffer);
    fclose(file);
    return 0;
}