#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "config.h"

void copy_string(char *dest, const char *src) {
    int j = 0;
    for (int i = 0; src[i] != '\0'; i++) {
        if (src[i] != '"' && src[i] != '\n' && src[i] != '\r') {
            dest[j++] = src[i];
        }
    }
    dest[j] = '\0';
}

int parse_config_csv(const char *filepath, ConfigData *config) {
    FILE *file = fopen(filepath, "r");
    if (file == NULL) {
        printf("con無法開啟檔案: %s\n", filepath);
        return -1;
    }

    char line[1024]; 
    memset(config, 0, sizeof(ConfigData)); 

    while (fgets(line, sizeof(line), file)) {
        char *key = strtok(line, ",");
        if (!key) continue;
      
        if (strcmp(key, "panel_width") == 0) {
            char *val = strtok(NULL, ",");
            if (val) config->panel_width = atoi(val);
        } else if (strcmp(key, "panel_height") == 0 ) {
            char *val = strtok(NULL, ",");
            if (val) config->panel_height = atoi(val);
        } else if (strcmp(key, "demura_levels") == 0) {
            char *val;
            while ((val = strtok(NULL, ",")) != NULL) {
                config->demura_levels[config->level_count++] = atoi(val);
            }
        } else if (strcmp(key, "demura_file_name_header") == 0) {
            char *val;
            while ((val = strtok(NULL, ",")) != NULL && config->header_count < DEMURA_COLORS+1) {
                copy_string(config->demura_file_name_header[config->header_count++], val);
            }
            if(config->header_count == DEMURA_COLORS){
                config->enable_cdmc = true;
            }else if(config->header_count == DEMURA_COLORS+1){
                config->enable_cdmc = true;
                config->enable_dmc = true;
            }
        } else if (strcmp(key, "demura_bmp_folder_path") == 0) {
            char *val = strtok(NULL, ",");
            if (val) copy_string(config->demura_bmp_folder_path, val);
        } else if (strcmp(key, "dg_csv_path") == 0) {
            char *val;
            while ((val = strtok(NULL, ",")) != NULL && config->dg_count < MAX_DG_PATHS) {
                char clean_val[MAX_STR_LEN];
                copy_string(clean_val, val);
                if (strlen(clean_val) > 0) {
                    copy_string(config->dg_csv_path[config->dg_count++], clean_val);
                }
            }
            if (config->dg_count > 0) {
                config->enable_dg = true;
                printf("[Config] 偵測到 DG 設定 (%d 個路徑):\n", config->dg_count);
                for (int i = 0; i < config->dg_count; i++) {
                    printf("  [%d] %s\n", i, config->dg_csv_path[i]);
                }
            }
        } else if (strcmp(key, "file_ext") == 0) {
            char *val = strtok(NULL, ",");
            if (val) copy_string(config->file_ext, val);
        }
    }
    fclose(file);
    if (strlen(config->demura_bmp_folder_path) == 0) {
        config->enable_cdmc = false;
        config->enable_dmc = false;
    }
    return 0;
}

int parse_DG_csv(const char *filepath, int *DG){
    FILE *file = fopen(filepath, "r");
    if (file == NULL) {
        printf("dg無法開啟檔案: %s\n", filepath);
        return -1;
    }

    char line[1024]; 

    if (!fgets(line, sizeof(line), file) || !fgets(line, sizeof(line), file)) {
        fclose(file);
        return -1;
    }
    
    int row=0,column=0;

    while (fgets(line, sizeof(line), file) && row < 1024) {
       
        char *ignore = strtok(line, ",");
        if (ignore == NULL) continue;
        
        for(int i=1;i<6;i++) ignore = strtok(NULL, ",");

        strtok(NULL, ","); // index
        int r_DG = atoi(strtok(NULL, ","));
        int g_DG = atoi(strtok(NULL, ","));
        int b_DG = atoi(strtok(NULL, ","));
        DG[column++]= (r_DG < 0) ? 0 : r_DG;
        DG[column++]= (g_DG < 0) ? 0 : g_DG;
        DG[column++]= (b_DG < 0) ? 0 : b_DG;
        
        row++;
    }
    fclose(file);
   
    return 0;
}
