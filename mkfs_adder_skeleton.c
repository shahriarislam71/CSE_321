#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>
#include <time.h>
#include <getopt.h>
#include <unistd.h>

#define BS 4096u
#define INODE_SIZE 128u
#define ROOT_INO 1u
#define DIRECT_MAX 12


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
    uint8_t tmp[INODE_SIZE]; 
    memcpy(tmp, ino, INODE_SIZE);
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
int parse_arguments(int argc, char *argv[], char **input_name, char **output_name, char **file_name) {
    static struct option long_options[] = {
        {"input", required_argument, 0, 'i'},
        {"output", required_argument, 0, 'o'},
        {"file", required_argument, 0, 'f'},
        {0, 0, 0, 0}
    };
    
    int opt;
    while ((opt = getopt_long(argc, argv, "i:o:f:", long_options, NULL)) != -1) {
        switch (opt) {
            case 'i':
                *input_name = optarg;
                break;
            case 'o':
                *output_name = optarg;
                break;
            case 'f':
                *file_name = optarg;
                break;
            default:
                fprintf(stderr, "Usage: %s --input <file> --output <file> --file <file>\n", argv[0]);
                return -1;
        }
    }
    
    if (*input_name == NULL || *output_name == NULL || *file_name == NULL) {
        fprintf(stderr, "Error: All arguments are required\n");
        fprintf(stderr, "Usage: %s --input <file> --output <file> --file <file>\n", argv[0]);
        return -1;
    }
    
    return 0;
}

// Function to read the file to be added
int read_file_to_add(const char *filename, uint8_t **content, uint64_t *size) {
    FILE *file = fopen(filename, "rb");
    if (!file) {
        perror("Failed to open file");
        return -1;
    }
    
    fseek(file, 0, SEEK_END);
    *size = ftell(file);
    fseek(file, 0, SEEK_SET);
    
    *content = malloc(*size);
    if (!*content) {
        fclose(file);
        fprintf(stderr, "Error: Memory allocation failed\n");
        return -1;
    }
    
    size_t bytes_read = fread(*content, 1, *size, file);
    fclose(file);
    
    if (bytes_read != *size) {
        free(*content);
        fprintf(stderr, "Error: Failed to read entire file\n");
        return -1;
    }
    
    return 0;
}

// Function to find a free inode
uint64_t find_free_inode(uint8_t *inode_bitmap, uint64_t inode_count) {
    for (uint64_t i = 0; i < inode_count; i++) {
        uint64_t byte_index = i / 8;
        uint8_t bit_mask = 1 << (i % 8);
        
        if (!(inode_bitmap[byte_index] & bit_mask)) {
            return i + 1; 
        }
    }
    
    return 0; 
}

// Function to find free data blocks
int find_free_data_blocks(uint8_t *data_bitmap, uint64_t data_blocks, uint64_t needed, uint32_t *blocks) {
    uint64_t found = 0;
    
    for (uint64_t i = 0; i < data_blocks && found < needed; i++) {
        uint64_t byte_index = i / 8;
        uint8_t bit_mask = 1 << (i % 8);
        
        if (!(data_bitmap[byte_index] & bit_mask)) {
            blocks[found++] = i;
        }
    }
    
    return (found == needed) ? 0 : -1;
}

// Function to add a file to the file system
int add_file_to_fs(const char *input_name, const char *output_name, const char *file_name) {
    // Open input image
    FILE *input = fopen(input_name, "rb");
    if (!input) {
        perror("Failed to open input image");
        return -1;
    }
    
    // Read superblock
    superblock_t sb;
    if (fread(&sb, sizeof(sb), 1, input) != 1) {
        fprintf(stderr, "Error: Failed to read superblock\n");
        fclose(input);
        return -1;
    }
    
    // Verify magic number
    if (sb.magic != 0x4D565346) {
        fprintf(stderr, "Error: Not a valid MiniVSFS image\n");
        fclose(input);
        return -1;
    }
    
    // Read inode bitmap
    uint8_t *inode_bitmap = malloc(BS);
    if (!inode_bitmap) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        fclose(input);
        return -1;
    }
    
    fseek(input, sb.inode_bitmap_start * BS, SEEK_SET);
    if (fread(inode_bitmap, BS, 1, input) != 1) {
        fprintf(stderr, "Error: Failed to read inode bitmap\n");
        fclose(input);
        free(inode_bitmap);
        return -1;
    }
    
    // Read data bitmap
    uint8_t *data_bitmap = malloc(BS);
    if (!data_bitmap) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        fclose(input);
        free(inode_bitmap);
        return -1;
    }
    
    fseek(input, sb.data_bitmap_start * BS, SEEK_SET);
    if (fread(data_bitmap, BS, 1, input) != 1) {
        fprintf(stderr, "Error: Failed to read data bitmap\n");
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        return -1;
    }
    
    // Read root inode
    inode_t root_inode;
    fseek(input, sb.inode_table_start * BS, SEEK_SET);
    if (fread(&root_inode, sizeof(inode_t), 1, input) != 1) {
        fprintf(stderr, "Error: Failed to read root inode\n");
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        return -1;
    }
    
    // Read root directory entries
    dirent64_t *root_entries = malloc(BS);
    if (!root_entries) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        return -1;
    }
    
    fseek(input, root_inode.direct[0] * BS, SEEK_SET);
    if (fread(root_entries, BS, 1, input) != 1) {
        fprintf(stderr, "Error: Failed to read root directory entries\n");
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        free(root_entries);
        return -1;
    }
    
    // Read the file to add
    uint8_t *file_content = NULL;
    uint64_t file_size = 0;
    if (read_file_to_add(file_name, &file_content, &file_size) != 0) {
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        free(root_entries);
        return -1;
    }
    
    // Calculate needed blocks
    uint64_t needed_blocks = (file_size + BS - 1) / BS;
    if (needed_blocks > DIRECT_MAX) {
        fprintf(stderr, "Error: File too large to be stored with direct blocks\n");
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        free(root_entries);
        free(file_content);
        return -1;
    }
    
    // Find a free inode
    uint64_t free_inode = find_free_inode(inode_bitmap, sb.inode_count);
    if (free_inode == 0) {
        fprintf(stderr, "Error: No free inodes available\n");
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        free(root_entries);
        free(file_content);
        return -1;
    }
    
    // Find free data blocks
    uint32_t free_blocks[DIRECT_MAX];
    if (find_free_data_blocks(data_bitmap, sb.data_region_blocks, needed_blocks, free_blocks) != 0) {
        fprintf(stderr, "Error: Not enough free data blocks\n");
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        free(root_entries);
        free(file_content);
        return -1;
    }
    
    // Mark inode as allocated
    uint64_t inode_index = free_inode - 1;
    uint64_t byte_index = inode_index / 8;
    uint8_t bit_mask = 1 << (inode_index % 8);
    inode_bitmap[byte_index] |= bit_mask;
    
    // Mark data blocks as allocated
    for (uint64_t i = 0; i < needed_blocks; i++) {
        uint64_t block_index = free_blocks[i];
        byte_index = block_index / 8;
        bit_mask = 1 << (block_index % 8);
        data_bitmap[byte_index] |= bit_mask;
    }
    
    // Create file inode
    inode_t file_inode = {
        .mode = 0x8000, 
        .links = 1,
        .uid = 0,
        .gid = 0,
        .size_bytes = file_size,
        .atime = time(NULL),
        .mtime = time(NULL),
        .ctime = time(NULL),
        .proj_id = 1234 
    };
    
    // Set direct blocks
    for (uint64_t i = 0; i < needed_blocks; i++) {
        file_inode.direct[i] = sb.data_region_start + free_blocks[i];
    }
    
    inode_crc_finalize(&file_inode);
    
    // Create directory entry for the new file
    uint64_t entries_count = root_inode.size_bytes / sizeof(dirent64_t);
    if (entries_count >= (BS / sizeof(dirent64_t))) {
        fprintf(stderr, "Error: Root directory is full\n");
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        free(root_entries);
        free(file_content);
        return -1;
    }
    
    dirent64_t *new_entry = &root_entries[entries_count];
    new_entry->inode_no = free_inode;
    new_entry->type = 1;
    
    // Extract just the filename from the path
    const char *filename_only = strrchr(file_name, '/');
    if (filename_only == NULL) {
        filename_only = file_name;
    } else {
        filename_only++; 
    }
    
    strncpy(new_entry->name, filename_only, sizeof(new_entry->name) - 1);
    new_entry->name[sizeof(new_entry->name) - 1] = '\0';
    dirent_checksum_finalize(new_entry);
    
    // Update root inode
    root_inode.size_bytes += sizeof(dirent64_t);
    root_inode.mtime = time(NULL);
    inode_crc_finalize(&root_inode);
    
    // Create output image
    FILE *output = fopen(output_name, "wb");
    if (!output) {
        perror("Failed to create output image");
        fclose(input);
        free(inode_bitmap);
        free(data_bitmap);
        free(root_entries);
        free(file_content);
        return -1;
    }
    
    // Copy input image to output
    fseek(input, 0, SEEK_SET);
    uint8_t buffer[BS];
    size_t bytes_read;
    while ((bytes_read = fread(buffer, 1, BS, input)) > 0) {
        fwrite(buffer, 1, bytes_read, output);
    }
    
    // Update inode bitmap in output
    fseek(output, sb.inode_bitmap_start * BS, SEEK_SET);
    fwrite(inode_bitmap, BS, 1, output);
    
    // Update data bitmap in output
    fseek(output, sb.data_bitmap_start * BS, SEEK_SET);
    fwrite(data_bitmap, BS, 1, output);
    
    // Update root inode in output
    fseek(output, sb.inode_table_start * BS, SEEK_SET);
    fwrite(&root_inode, sizeof(inode_t), 1, output);
    
    // Update root directory entries in output
    fseek(output, root_inode.direct[0] * BS, SEEK_SET);
    fwrite(root_entries, BS, 1, output);
    
    // Write file inode to output
    fseek(output, (sb.inode_table_start * BS) + (inode_index * sizeof(inode_t)), SEEK_SET);
    fwrite(&file_inode, sizeof(inode_t), 1, output);
    
    // Write file content to output
    for (uint64_t i = 0; i < needed_blocks; i++) {
        uint64_t block_address = sb.data_region_start + free_blocks[i];
        uint64_t block_offset = block_address * BS;
        uint64_t bytes_to_write = (i == needed_blocks - 1) ? 
            (file_size % BS) : BS;
        if (bytes_to_write == 0) bytes_to_write = BS;
        
        fseek(output, block_offset, SEEK_SET);
        fwrite(file_content + (i * BS), 1, bytes_to_write, output);
    }
    
    // Clean up
    fclose(input);
    fclose(output);
    free(inode_bitmap);
    free(data_bitmap);
    free(root_entries);
    free(file_content);
    
    return 0;
}


int main(int argc, char *argv[]) {
    crc32_init();
    
    char *input_name = NULL;
    char *output_name = NULL;
    char *file_name = NULL;
    
    if (parse_arguments(argc, argv, &input_name, &output_name, &file_name) != 0) {
        return 1;
    }
    
    // Check if input file exists
    if (access(input_name, F_OK) != 0) {
        perror("Input file does not exist");
        return 1;
    }
    
    // Check if file to add exists
    if (access(file_name, F_OK) != 0) {
        perror("File to add does not exist");
        return 1;
    }
    
    if (add_file_to_fs(input_name, output_name, file_name) != 0) {
        return 1;
    }
    
    printf("Successfully added %s to %s\n", file_name, output_name);
    return 0;
}