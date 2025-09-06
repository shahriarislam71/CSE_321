// Build: gcc -O2 -std=c17 -Wall -Wextra mkfs_minivsfs.c -o mkfs_builder
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>
#include <time.h>
#include <assert.h>
#include <getopt.h>  

#define BS 4096u              
#define INODE_SIZE 128u
#define ROOT_INO 1u
#define DIRECT_MAX 12          

uint64_t g_random_seed = 0; // This should be replaced by seed value from the CLI.


#pragma pack(push, 1)
typedef struct {
    uint32_t magic;              
    uint32_t version;            
    uint32_t block_size;         
    uint32_t flags;             
    uint64_t total_blocks;
    uint64_t inode_count;
    uint64_t inode_bitmap_start;
    uint64_t inode_bitmap_blocks;
    uint64_t data_bitmap_start;
    uint64_t data_bitmap_blocks;
    uint64_t inode_table_start;
    uint64_t inode_table_blocks;
    uint64_t data_region_start;
    uint64_t data_region_blocks;
    uint64_t root_inode;         
    uint64_t mtime_epoch;
    uint32_t checksum;
} superblock_t;
#pragma pack(pop)
_Static_assert(sizeof(superblock_t) == 116, "superblock must fit in one block");

#pragma pack(push,1)
typedef struct {
    uint16_t mode;
    uint16_t links;
    uint32_t uid;
    uint32_t gid;
    uint64_t size_bytes;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t direct[12];
    uint32_t reserved_0;
    uint32_t reserved_1;
    uint32_t reserved_2;
    uint32_t proj_id;
    uint32_t uid16_gid16;
    uint64_t xattr_ptr;
    uint64_t inode_crc;
} inode_t;
#pragma pack(pop)
_Static_assert(sizeof(inode_t)==INODE_SIZE, "inode size mismatch");

#pragma pack(push,1)
typedef struct {
    uint32_t inode_no;
    uint8_t type;
    char name[58];
    uint8_t checksum;
} dirent64_t;
#pragma pack(pop)
_Static_assert(sizeof(dirent64_t)==64, "dirent size mismatch");

// ==========================DO NOT CHANGE THIS PORTION=========================
// These functions are there for your help. You should refer to the specifications to see how you can use them.
// ====================================CRC32====================================
uint32_t CRC32_TAB[256];
void crc32_init(void){
    for (uint32_t i=0;i<256;i++){
        uint32_t c=i;
        for(int j=0;j<8;j++) c = (c&1)?(0xEDB88320u^(c>>1)):(c>>1);
        CRC32_TAB[i]=c;
    }
}
uint32_t crc32(const void* data, size_t n){
    const uint8_t* p=(const uint8_t*)data; uint32_t c=0xFFFFFFFFu;
    for(size_t i=0;i<n;i++) c = CRC32_TAB[(c^p[i])&0xFF] ^ (c>>8);
    return c ^ 0xFFFFFFFFu;
}
// ====================================CRC32====================================

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
static uint32_t superblock_crc_finalize(superblock_t *sb) {
    sb->checksum = 0;
    uint32_t s = crc32((void *) sb, BS - 4);
    sb->checksum = s;
    return s;
}

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
void inode_crc_finalize(inode_t* ino){
    uint8_t tmp[INODE_SIZE]; memcpy(tmp, ino, INODE_SIZE);
    // zero crc area before computing
    memset(&tmp[120], 0, 8);
    uint32_t c = crc32(tmp, 120);
    ino->inode_crc = (uint64_t)c; // low 4 bytes carry the crc
}

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
void dirent_checksum_finalize(dirent64_t* de) {
    const uint8_t* p = (const uint8_t*)de;
    uint8_t x = 0;
    for (int i = 0; i < 63; i++) x ^= p[i];   // covers ino(4) + type(1) + name(58)
    de->checksum = x;
}



// Function to parse command line arguments
int parse_arguments(int argc, char *argv[], char **image_name, uint64_t *size_kib, uint64_t *inodes) {
    static struct option long_options[] = {
        {"image", required_argument, 0, 'i'},
        {"size-kib", required_argument, 0, 's'},
        {"inodes", required_argument, 0, 'n'},
        {0, 0, 0, 0}
    };
    
    int opt;
    while ((opt = getopt_long(argc, argv, "i:s:n:", long_options, NULL)) != -1) {
        switch (opt) {
            case 'i':
                *image_name = optarg;
                break;
            case 's':
                *size_kib = atoll(optarg);
                if (*size_kib < 180 || *size_kib > 4096 || (*size_kib % 4 != 0)) {
                    fprintf(stderr, "Error: size-kib must be between 180 and 4096 and multiple of 4\n");
                    return -1;
                }
                break;
            case 'n':
                *inodes = atoll(optarg);
                if (*inodes < 128 || *inodes > 512) {
                    fprintf(stderr, "Error: inodes must be between 128 and 512\n");
                    return -1;
                }
                break;
            default:
                return -1;
        }
    }
    
    if (*image_name == NULL || *size_kib == 0 || *inodes == 0) {
        fprintf(stderr, "Error: All arguments are required\n");
        fprintf(stderr, "Usage: %s --image <file> --size-kib <180-4096> --inodes <128-512>\n", argv[0]);
        return -1;
    }
    
    return 0;
}

// Function to initialize the file system
int initialize_filesystem(const char *image_name, uint64_t size_kib, uint64_t inodes) {
    // Calculate various parameters
    uint64_t total_blocks = size_kib * 1024 / BS;
    uint64_t inode_table_blocks = (inodes * INODE_SIZE + BS - 1) / BS;
    uint64_t data_region_blocks = total_blocks - 4 - inode_table_blocks; 
    
    
    superblock_t sb = {
        .magic = 0x4D565346,
        .version = 1,
        .block_size = BS,
        .flags = 0,
        .total_blocks = total_blocks,
        .inode_count = inodes,
        .inode_bitmap_start = 1,
        .inode_bitmap_blocks = 1,
        .data_bitmap_start = 2,
        .data_bitmap_blocks = 1,
        .inode_table_start = 3,
        .inode_table_blocks = inode_table_blocks,
        .data_region_start = 3 + inode_table_blocks,
        .data_region_blocks = data_region_blocks,
        .root_inode = 1,
        .mtime_epoch = time(NULL)
    };
    superblock_crc_finalize(&sb);
    
    uint8_t *inode_bitmap = calloc(BS, 1);
    if (!inode_bitmap) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        return -1;
    }
    inode_bitmap[0] = 0x01; 
    
    
    uint8_t *data_bitmap = calloc(BS, 1);
    if (!data_bitmap) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        free(inode_bitmap);
        return -1;
    }
    data_bitmap[0] = 0x01; 
    
    // Create and initialize inode table
    inode_t *inode_table = calloc(inode_table_blocks * BS, 1);
    if (!inode_table) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        free(inode_bitmap);
        free(data_bitmap);
        return -1;
    }
    
    // Initialize root inode
    inode_t *root_inode = &inode_table[0];
    root_inode->mode = 0x4000; 
    root_inode->links = 2;     
    root_inode->uid = 0;
    root_inode->gid = 0;
    root_inode->size_bytes = 2 * sizeof(dirent64_t);
    root_inode->atime = time(NULL);
    root_inode->mtime = time(NULL);
    root_inode->ctime = time(NULL);
    root_inode->direct[0] = sb.data_region_start; 
    root_inode->proj_id = 1234; 
    inode_crc_finalize(root_inode);
    
    // Create and initialize root directory entries
    dirent64_t *root_entries = calloc(BS, 1);
    if (!root_entries) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        free(inode_bitmap);
        free(data_bitmap);
        free(inode_table);
        return -1;
    }
    
    
    dirent64_t *self_entry = &root_entries[0];
    self_entry->inode_no = 1;
    self_entry->type = 2; 
    strncpy(self_entry->name, ".", sizeof(self_entry->name));
    dirent_checksum_finalize(self_entry);
    
   
    dirent64_t *parent_entry = &root_entries[1];
    parent_entry->inode_no = 1;
    parent_entry->type = 2;
    strncpy(parent_entry->name, "..", sizeof(parent_entry->name));
    dirent_checksum_finalize(parent_entry);
    
    // Write everything to the image file
    FILE *img = fopen(image_name, "wb");
    if (!img) {
        perror("Failed to create image file");
        free(inode_bitmap);
        free(data_bitmap);
        free(inode_table);
        free(root_entries);
        return -1;
    }
    
    // Write superblock
    fwrite(&sb, sizeof(sb), 1, img);
    // Pad superblock to block size
    uint8_t zero = 0;
    for (size_t i = sizeof(sb); i < BS; i++) {
        fwrite(&zero, 1, 1, img);
    }
    
    // Write inode bitmap
    fwrite(inode_bitmap, BS, 1, img);
    
    // Write data bitmap
    fwrite(data_bitmap, BS, 1, img);
    
    // Write inode table
    fwrite(inode_table, inode_table_blocks * BS, 1, img);
    
    // Write root directory data
    fwrite(root_entries, BS, 1, img);
    
    // Fill the rest with zeros
    uint64_t remaining_blocks = total_blocks - (4 + inode_table_blocks);
    uint8_t *zeros = calloc(BS, 1);
    if (!zeros) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        fclose(img);
        free(inode_bitmap);
        free(data_bitmap);
        free(inode_table);
        free(root_entries);
        return -1;
    }
    
    for (uint64_t i = 0; i < remaining_blocks; i++) {
        fwrite(zeros, BS, 1, img);
    }
    
    // Clean up
    free(inode_bitmap);
    free(data_bitmap);
    free(inode_table);
    free(root_entries);
    free(zeros);
    fclose(img);
    
    return 0;
}


int main(int argc, char *argv[]) {
    crc32_init();
    
    char *image_name = NULL;
    uint64_t size_kib = 0;
    uint64_t inodes = 0;
    
    if (parse_arguments(argc, argv, &image_name, &size_kib, &inodes) != 0) {
        return 1;
    }
    
    if (initialize_filesystem(image_name, size_kib, inodes) != 0) {
        return 1;
    }
    
    printf("Successfully created MiniVSFS image: %s\n", image_name);
    printf("Size: %" PRIu64 " KiB, Inodes: %" PRIu64 "\n", size_kib, inodes);
    return 0;
}