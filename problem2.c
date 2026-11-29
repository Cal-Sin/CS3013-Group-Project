/*
 * CS3103 Operating Systems - Problem 2
 * Mini File System Simulator
 */

/* Build on Linux: gcc -std=c11 -Wall -Wextra problem2.c -o minifs */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <errno.h>

#define DISK_FILE       "virtual_disk.bin"
#define DISK_SIZE       (1024 * 1024)
#define BLOCK_SIZE      256
#define NUM_BLOCKS      (DISK_SIZE / BLOCK_SIZE)
#define MAX_ENTRIES     128
#define MAX_NAME_LEN    31
#define MAX_PATH_LEN    256

/* Entry types */
#define TYPE_UNUSED     0
#define TYPE_FILE       1
#define TYPE_DIR        2

/* File_Allocation_Table constants */
#define MAGIC           12345678U // Magic number to identify disks formatted by the simulator.
#define FREE_BLOCK      -1
#define END_BLOCK       -2
#define RESERVED        -3

/* Calculates number of blocks required to store a given number of bytes */
#define BLOCKS_FOR(bytes) (((bytes) + BLOCK_SIZE - 1) / BLOCK_SIZE)

/*
 * Metadata entry for a file or directory stored in virtual_disk.bin.
 * Entry 0 is always the root directory '/' (with parent_id == 0).
 */
typedef struct {
    char name[MAX_NAME_LEN + 1]; /* One name, not the full path. */
    int parent_id;  // Parent directory's metadata-table index. 
    uint32_t size;  // File size in bytes
    uint8_t type;   // Identifies if entry is file, directory or unused 
    /* DID: Added first_block to locate a file's File Allocation Table, set parent_id
     * when creating entries, and persist the entire metadata table using save_metadata */
    int first_block; // index of first allocated data block
} file_entry_t;

/*
 * Superblock stored at block 0 of virtual_disk.bin.
 */
typedef struct {
    uint32_t magic;
    uint32_t block_size;
    uint32_t total_blocks;
    /* DID: Added data_start to record where reserved metadata ends and usable data begins */
    uint32_t data_start;    // Index of first block available for file data.
} superblock_t;

/*
 * File-system state stored in memory while the simulator is running. 
 */
typedef struct {
    FILE *disk; // File pointer used to access virtual_disk.bin.
    superblock_t superblock; 
    /* DID: Replaced current path string with a directory ID, added metadata and 
     * file allocation table arrays. */
    int cwd;    // Metadata index of current working directory.
    file_entry_t entries[MAX_ENTRIES]; // Array of 128 metadata entries.
    int file_allocation_table[NUM_BLOCKS]; // Array of 4096 block allocation entries. 
} filesystem_t;

/* ---------- Utility functions provided in the starter ---------- */

static void trim_newline(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) {
        s[n - 1] = '\0';
        --n;
    }
}

static char *skip_spaces(char *s)
{
    while (*s != '\0' && isspace((unsigned char)*s)) {
        ++s;
    }
    return s;
}

static char *next_token(char **cursor)
{
    char *start = skip_spaces(*cursor);
    char *end;

    if (*start == '\0') {
        *cursor = start;
        return NULL;
    }

    end = start;
    while (*end != '\0' && !isspace((unsigned char)*end)) {
        ++end;
    }

    if (*end != '\0') {
        *end = '\0';
        *cursor = end + 1;
    } else {
        *cursor = end;
    }

    return start;
}

/* Display the assignment's commands at startup; no help command is required. */
static void print_commands(void)
{
    printf("Commands:\n");
    printf("  format\n");
    printf("  create <path>\n");
    printf("  write <path> \"<content>\"\n");
    printf("  append <path> \"<content>\"\n");
    printf("  read <path>\n");
    printf("  delete <path>\n");
    printf("  mkdir <path>\n");
    printf("  rmdir <path>\n");
    printf("  cd <path>\n");
    printf("  pwd\n");
    printf("  ls\n");
    printf("  stat <path>\n");
    printf("  df\n");
    printf("  exit\n");
}

/* ---------- Disk setup ---------- */

/*
 * Check whether the virtual disk is open and holds a valid formatted file system.
 * Input: pointer to filesystem state.
 * Returns: 1 if formatted and ready, 0 otherwise.
 */
static int is_formatted(const filesystem_t *fs)
{
    return fs->disk != NULL && fs->superblock.magic == MAGIC;
}

/*
 * Safely close the virtual disk file stream if it is open.
 * Input: pointer to filesystem state.
 * Side effect: closes fs->disk and resets the pointer to NULL.
 */
static void close_virtual_disk(filesystem_t *fs)
{
    if (fs->disk != NULL) {
        fclose(fs->disk);
        fs->disk = NULL;
    }
}

/*
 * Persist superblock, File Allocation Table, and metadata table to virtual_disk.bin.
 * Layout: [block 0: superblock] [blocks 1..64: File_Allocation_Table] [blocks 65..88: entries].
 * Input: pointer to filesystem state.
 * Returns: 0 on success, -1 on write error.
 */
static int save_metadata(filesystem_t *fs)
{
    if (fseek(fs->disk, 0, SEEK_SET) != 0 ||
        fwrite(&fs->superblock, sizeof(fs->superblock), 1, fs->disk) != 1 ||
        fseek(fs->disk, BLOCK_SIZE, SEEK_SET) != 0 ||
        fwrite(fs->file_allocation_table, sizeof(fs->file_allocation_table), 1, fs->disk) != 1 ||
        fseek(fs->disk, BLOCK_SIZE + (long)sizeof(fs->file_allocation_table), SEEK_SET) != 0 ||
        fwrite(fs->entries, sizeof(fs->entries), 1, fs->disk) != 1 ||
        fflush(fs->disk) != 0) {
        perror("save_metadata");
        return -1;
    }
    return 0;
}

/*
 * Open an existing virtual_disk.bin and load its superblock, file allocation table, and metadata.
 * Input: pointer to filesystem state.
 * Returns: 0 if opened (or absent/unformatted), -1 on unexpected I/O error.
 */
static int open_virtual_disk(filesystem_t *fs)
{
    fs->disk = fopen(DISK_FILE, "r+b");

    if (fs->disk == NULL) {
        /* It is valid for the disk not to exist before 'format' */
        if (errno != ENOENT) {
            perror(DISK_FILE);
            return -1;
        }
        return 0;
    }

    /* DID: Load the superblock and validate its identifying fields, then reload the
     * file allocation table instead of formatting on restart .*/
    if (fread(&fs->superblock, sizeof(fs->superblock), 1, fs->disk) != 1 ||
        fs->superblock.magic != MAGIC ||
        fs->superblock.block_size != BLOCK_SIZE ||
        fs->superblock.total_blocks != NUM_BLOCKS ||
        fs->superblock.data_start >= NUM_BLOCKS) 
    {
        /* Reject invalid header, leave simulator unformatted */
        fprintf(stderr, "Invalid virtual disk \n");
        fs->superblock.magic = 0;
        close_virtual_disk(fs);
        return 0;
    }

    /* Read the two persistent arrays used by save_metadata. Parent 
     * IDs restore directory relationships and file allocation table links restore file locations */
    if (fseek(fs->disk, BLOCK_SIZE, SEEK_SET) != 0 ||
        fread(fs->file_allocation_table, sizeof(fs->file_allocation_table), 1, fs->disk) != 1 ||
        fseek(fs->disk, BLOCK_SIZE + (long)sizeof(fs->file_allocation_table), SEEK_SET) != 0 ||
        fread(fs->entries, sizeof(fs->entries), 1, fs->disk) != 1) 
    {
        fprintf(stderr, "Failure to load file-system metadata.\n");
        fs->superblock.magic = 0;
        close_virtual_disk(fs);
        return 0;
    }
    fs->cwd = 0; 
    return 0;
}

/* ---------- Internal metadata & allocation helpers ---------- */

/*
 * Find a direct child entry by name under a given parent directory.
 * Input: filesystem state, parent metadata index, and target entry name.
 * Returns: metadata index in [1, MAX_ENTRIES - 1], or -1 if not found.
 */
static int find_entry(const filesystem_t *fs, int parent_id, const char *name)
{
    /* Begin at index 1 and search remaining 127 slots */
    for (int i = 1; i < MAX_ENTRIES; i++) 
    {
        if (fs->entries[i].type != TYPE_UNUSED &&
            fs->entries[i].parent_id == parent_id &&
            strcmp(fs->entries[i].name, name) == 0) 
        {
            return i;
        }
    }
    return -1; 
}

/*
 * Resolve a path slice of length len into its metadata-table index.
 * Supports absolute/relative paths, '.', '..', and consecutive slashes.
 * Input: filesystem state, path string, and number of characters to inspect.
 * Returns: metadata index on success, or -1 if invalid or unformatted.
 */
static int resolve_path_len(const filesystem_t *fs, const char *path, size_t len)
{
    /* Invalid if missing or empty path */
    if (!is_formatted(fs) || path == NULL || len == 0) 
    {
        return -1;
    }
    int current = (path[0] == '/') ? 0 : fs->cwd;
    size_t pos = 0;
    while (pos < len) 
    {
        while (pos < len && path[pos] == '/') 
        {
            pos++;
        }
        if (pos >= len) 
        {
            break;
        }

        /* Record the compontent's starting offset and advance to its end */
        size_t start = pos;
        while (pos < len && path[pos] != '/') 
        {
            pos++;
        }
        size_t comp_len = pos - start;

        if (fs->entries[current].type != TYPE_DIR) 
        {
            return -1;
        }

        if (comp_len == 1 && path[start] == '.') 
        {
            continue;
        }
        if (comp_len == 2 && path[start] == '.' && path[start + 1] == '.') 
        {
            current = fs->entries[current].parent_id;
            continue;
        }
        if (comp_len > MAX_NAME_LEN) 
        {
            return -1;
        }

        /* Copy just this component and the C string terminator for stcmp */
        char comp[MAX_NAME_LEN + 1];
        memcpy(comp, path + start, comp_len);
        comp[comp_len] = '\0';

        /* Check component under current directory */
        current = find_entry(fs, current, comp);
        if (current == -1) 
        {
            /* Missing child invalidates the path */
            return -1;
        }
    }

    /* A path with a trailing '/' must refer to a directory. */
    if (path[len - 1] == '/' && fs->entries[current].type != TYPE_DIR) 
    {
        return -1;
    }
    return current;
}

/*
 * Resolve a NUL-terminated path into its metadata-table index.
 * Input: filesystem state and path string.
 * Returns: metadata index on success, or -1 if invalid or not found.
 */
static int resolve_path(const filesystem_t *fs, const char *path)
{
    if (path == NULL) 
    {
        return -1;
    }
    return resolve_path_len(fs, path, strlen(path));
}

/*
 * Resolve the parent directory of a target path and validate its leaf name.
 * Input: filesystem state, target path, and output buffer of size MAX_NAME_LEN + 1.
 * Returns: parent directory's metadata index, or -1 if invalid.
 */
static int resolve_parent(const filesystem_t *fs, const char *path, char *name)
{
    /* Reject invalid inputs before splitting the target into parent and leaf */
    if (!is_formatted(fs) || path == NULL || path[0] == '\0') 
    {
        return -1;
    }
    const char *slash = strrchr(path, '/'); /* Find last slash to treat last component as new entry name */
    const char *entry_name;
    int parent;

    /* If no slash, create the entry in the current directory */
    if (slash == NULL) {
        entry_name = path;
        parent = fs->cwd;
    /* Slash at begininng with no subsequent ones means parent is root */
    } else if (slash == path) {
        entry_name = slash + 1;
        parent = 0;
    /* Resolve only the prefix before the final slash using the shared resolver */
    } else {
        entry_name = slash + 1;
        parent = resolve_path_len(fs, path, (size_t)(slash - path));
    }

    /* Invalid if empty names, oversized ames and reserved names */
    size_t name_len = strlen(entry_name);
    if (name_len == 0 || name_len > MAX_NAME_LEN ||
        strcmp(entry_name, ".") == 0 || strcmp(entry_name, "..") == 0) 
    {
        return -1;
    }

    /* Invalid if no parent exists */
    if (parent == -1 || fs->entries[parent].type != TYPE_DIR) 
    {
        return -1;
    }
    /* Copy validated name into the caller's buffer */
    memcpy(name, entry_name, name_len + 1);
    return parent;
}

/*
 * Create a new file or directory entry in the metadata table and persist it.
 * Input: filesystem state, target path, and entry type (TYPE_FILE or TYPE_DIR).
 * Returns: 0 on success, -1 on error (leaving disk state unchanged).
 */
static int create_entry(filesystem_t *fs, const char *path, uint8_t type)
{
    char name[MAX_NAME_LEN + 1];
    int parent = resolve_parent(fs, path, name);

    if (parent == -1) 
    {
        fprintf(stderr, "Invalid path or file system formatting.\n");
        return -1;
    }

    /* Reject duplicates before changing metadata */
    if (find_entry(fs, parent, name) != -1) 
    {
        fprintf(stderr, "Already exists.\n");
        return -1;
    }

    /* Find first unused metadata slot, leaving root untouched */
    for (int i = 1; i < MAX_ENTRIES; i++) 
    {
        if (fs->entries[i].type == TYPE_UNUSED) 
        {
            /* Store only the name and its parent ID. Start with 0 bytes and 
             * no data chain, then persist the entry */
            strcpy(fs->entries[i].name, name);
            fs->entries[i].parent_id = parent;
            fs->entries[i].size = 0;
            fs->entries[i].type = type;
            fs->entries[i].first_block = END_BLOCK;
            return save_metadata(fs);
        }
    }
    /* If all 127 slots occupied, no metadata change */
    fprintf(stderr, "Metadata table is full.\n");
    return -1;
}

/*
 * Count the number of unallocated data blocks in the file allocation table .
 * Input: filesystem state.
 * Returns: number of blocks marked FREE_BLOCK.
 */
static size_t count_free_blocks(const filesystem_t *fs)
{
    size_t free_count = 0;
    for (int i = (int)fs->superblock.data_start; i < NUM_BLOCKS; i++) 
    {
        if (fs->file_allocation_table[i] == FREE_BLOCK) 
        {
            free_count++;
        }
    }
    return free_count;
}

/*
 * Count the number of blocks in a file's file allocation table chain.
 * Input: filesystem state and starting block index.
 * Returns: number of allocated blocks in the chain.
 */
static size_t count_file_blocks(const filesystem_t *fs, int block)
{
    size_t count = 0;
    /* Continue until a negative sentinal or out-of-range index is reached */
    while (block >= 0 && block < NUM_BLOCKS) 
    {
        count++;
        block = fs->file_allocation_table[block];
    }
    return count;
}

/*
 * Count the direct children of a directory (excluding '.' and '..').
 * Input: filesystem state and directory metadata index.
 * Returns: number of direct child files and subdirectories.
 */
static int count_children(const filesystem_t *fs, int dir_id)
{
    int children = 0;
    for (int i = 1; i < MAX_ENTRIES; i++) 
    {
        if (fs->entries[i].type != TYPE_UNUSED &&
            fs->entries[i].parent_id == dir_id) 
        {
            children++;
        }
    }
    return children;
}

/*
 * Release all data blocks belonging to a file back to FREE_BLOCK.
 * Input: filesystem state and starting block index of the chain.
 * Side effect: clears the file's file allocation table chain entries to FREE_BLOCK.
 */
static void free_data_blocks(filesystem_t *fs, int block)
{
    while (block >= 0 && block < NUM_BLOCKS) 
    {
        /* Save the next link before overwriting it */
        int next = fs->file_allocation_table[block];
        fs->file_allocation_table[block] = FREE_BLOCK;
        block = next;
    }
}

/*
 * Append len bytes to a file, filling any unused tail space in its final block
 * first and allocating additional file allocation table blocks as needed.
 * Precondition: caller has verified enough free blocks exist for len bytes.
 * Input: filesystem state, file metadata index, byte buffer, and byte count.
 * Returns: 0 on success, -1 on disk write failure.
 */
static int append_data(filesystem_t *fs, int id, const char *data, size_t len)
{
    /* Empty append requires no allocation or data writes */
    if (len == 0) {
        return 0;
    }

    /* Locate the final block in the existing chain, if any */
    int last = fs->entries[id].first_block;
    if (last != END_BLOCK) {
        while (fs->file_allocation_table[last] != END_BLOCK) 
        {
            last = fs->file_allocation_table[last];
        }
    }
    size_t written = 0;
    size_t offset = fs->entries[id].size % BLOCK_SIZE;

    /* Fill remaining space in the current final block before allocating new ones */
    if (last != END_BLOCK && offset != 0) 
    {
        size_t chunk = BLOCK_SIZE - offset;
        if (chunk > len) {
            chunk = len;
        }
        /* Convert the block index into a byte offset,
         * then add the occupues tail length to avoid overwriting existing content */
        if (fseek(fs->disk, (long)last * BLOCK_SIZE + (long)offset, SEEK_SET) != 0 ||
            fwrite(data, 1, chunk, fs->disk) != chunk) 
        {
            perror("write data");
            return -1;
        }
        /* Progress the inout offset by the number of bytes already stored */
        written += chunk;
    }

    /* Allocate and write additional data blocks for the remaining bytes */
    for (int i = (int)fs->superblock.data_start;
         i < NUM_BLOCKS && written < len; i++) 
    {
        /* Skip occupied blocks so another file's data is not reused */
        if (fs->file_allocation_table[i] != FREE_BLOCK) {
            continue;
        }

        /* Mark new block as end of the chain. 
         * Empty file update first_block.
         * Otherwise link the old tail to this block.*/
        fs->file_allocation_table[i] = END_BLOCK;
        if (last == END_BLOCK) {
            fs->entries[id].first_block = i;
        } else {
            fs->file_allocation_table[last] = i;
        }

        /* Only write one block of remaining input */
        size_t chunk = len - written;
        if (chunk > BLOCK_SIZE) {
            chunk = BLOCK_SIZE;
        }
        if (fseek(fs->disk, (long)i * BLOCK_SIZE, SEEK_SET) != 0 ||
            fwrite(data + written, 1, chunk, fs->disk) != chunk) {
            perror("write data");
            return -1;
        }
        /* Advance input offset and remember new tail for next allocation */
        written += chunk;
        last = i;
    }
    /* Increase logical file size by the appended byte count */
    fs->entries[id].size += (uint32_t)len;
    return 0;
}

/* ---------- File-system operations ---------- */

/*
 * Format virtual_disk.bin as a fresh 1 MiB file system with an empty root '/'.
 * Input: pointer to filesystem state.
 * Returns: 0 on success, -1 on I/O error.
 */
static int fs_format(filesystem_t *fs)
{
    /* DID: Create a new 1MiB disk, initialise its components,
     * reserve metadata blocks, create root at entry zero and reset cwd 
     * before saving metadata. */
    close_virtual_disk(fs);

    fs->disk = fopen(DISK_FILE, "w+b");
    if (fs->disk == NULL) 
    {
        perror("format");
        return -1;
    }

    /* Extend the virtual disk file to exactly DISK_SIZE bytes */
    if (fseek(fs->disk, DISK_SIZE - 1, SEEK_SET) != 0 ||
        fputc(0, fs->disk) == EOF) 
    {
        perror("format");
        close_virtual_disk(fs);
        return -1;
    }

    /* Initialise superblock and compute where data blocks begin */
    fs->superblock.magic = MAGIC;
    fs->superblock.block_size = BLOCK_SIZE;
    fs->superblock.total_blocks = NUM_BLOCKS;
    fs->superblock.data_start =
        (uint32_t)(1 + BLOCKS_FOR(sizeof(fs->file_allocation_table)) + BLOCKS_FOR(sizeof(fs->entries)));

    /* Mark metadata-reserved blocks as RESERVED and remaining blocks as FREE_BLOCK */
    for (int i = 0; i < NUM_BLOCKS; i++) {
        fs->file_allocation_table[i] = (i < (int)fs->superblock.data_start) ? RESERVED : FREE_BLOCK;
    }

    /* Clear metadata table and create root directory '/' at index 0 */
    memset(fs->entries, 0, sizeof(fs->entries));
    strcpy(fs->entries[0].name, "/");
    fs->entries[0].parent_id = 0;
    fs->entries[0].type = TYPE_DIR;
    fs->entries[0].first_block = END_BLOCK;
    fs->cwd = 0;
    return save_metadata(fs);
}

/*
 * Create a new empty regular file at path.
 * Input: filesystem state and target path.
 * Returns: 0 on success, -1 on invalid path, duplicate name, or full table.
 */
static int fs_create(filesystem_t *fs, const char *path)
{
    /* DID: Reused create_entry with TYPE_FILE to validate the parent and name */
    return create_entry(fs, path, TYPE_FILE);
}

/*
 * Replace the contents of an existing regular file with content.
 * Validates disk space before modifying any blocks or metadata.
 * Input: filesystem state, file path, and new content string.
 * Returns: 0 on success, -1 on error.
 */
static int fs_write(filesystem_t *fs, const char *path, const char *content)
{
    /* DID: Resolve the file, check replacement capacity including its old blocks,
     * release the old chain, write the new contents and save metadata. Insufficient
     * capacity is rejected before any mutation.*/
    int id = resolve_path(fs, path);
    if (id == -1 || fs->entries[id].type != TYPE_FILE) 
    {
        fprintf(stderr, "File not found or invalid path.\n");
        return -1;
    }

    /* strlen counts bytes without terminating null */
    size_t size = strlen(content);
    if (size > DISK_SIZE) /* Reject sizes exceeding entire disk */
    {
        fprintf(stderr, "Not enough disk space.\n");
        return -1;
    }

    size_t needed = BLOCKS_FOR(size); /* Round replacement size up to blocks */
    size_t available = count_free_blocks(fs) +
                       count_file_blocks(fs, fs->entries[id].first_block);

    /* Reject insufficient capacity before realeasing old data */
    if (needed > available) {
        fprintf(stderr, "Not enough disk space.\n");
        return -1;
    }

    /* Safe to replace: release previous blocks, write new content, and persist */
    free_data_blocks(fs, fs->entries[id].first_block);
    fs->entries[id].first_block = END_BLOCK;
    fs->entries[id].size = 0;

    /* Reuse append helper to build replacement chain from scratch */
    if (append_data(fs, id, content, size) != 0) {
        return -1;
    }
    return save_metadata(fs);
}

/*
 * Append content to the end of an existing regular file.
 * Reuses free space in the final block before allocating new blocks.
 * Input: filesystem state, file path, and content string to append.
 * Returns: 0 on success, -1 on error (leaving file unchanged if out of space).
 */
static int fs_append(filesystem_t *fs, const char *path, const char *content)
{
    /* DID: Calculate the extra blocks needed after accounting for the existing tail
     * check free space and reuse append_data to add without replacing exisitng bytes. */
    int id = resolve_path(fs, path);
    if (id == -1 || fs->entries[id].type != TYPE_FILE) 
    {
        fprintf(stderr, "File not found or invalid path.\n");
        return -1;
    }
    size_t added = strlen(content);
    if (added == 0) {
        return 0;
    }
    if (added > DISK_SIZE || fs->entries[id].size > DISK_SIZE - added) {
        fprintf(stderr, "Not enough disk space.\n");
        return -1;
    }

    size_t old_size = fs->entries[id].size;
    size_t needed = BLOCKS_FOR(old_size + added) - BLOCKS_FOR(old_size);
    if (needed > count_free_blocks(fs)) {
        fprintf(stderr, "Not enough disk space.\n");
        return -1;
    }

    if (append_data(fs, id, content, added) != 0) {
        return -1;
    }
    return save_metadata(fs);
}

/*
 * Read and print the full contents of a regular file from its file allocation table block chain.
 * Input: filesystem state and file path.
 * Returns: 0 on success, -1 on error.
 */
static int fs_read(filesystem_t *fs, const char *path)
{
    /* DID: Resolve the file and follow its file allocation chain, 
     * only reading and printing recorded bytes across all allocated blocks.*/
    int id = resolve_path(fs, path);
    if (id == -1 || fs->entries[id].type != TYPE_FILE) {
        fprintf(stderr, "File not found or invalid path.\n");
        return -1;
    }

    /* Begin at first block, trackong exact number of logical bytes left. 
     * Buffer holds one block. */
    int block = fs->entries[id].first_block;
    size_t remaining = fs->entries[id].size;
    char buffer[BLOCK_SIZE];

    /* Loop skips empty files */
    while (remaining > 0) {
        if (block < 0 || block >= NUM_BLOCKS) {
            fprintf(stderr, "Corrupt block chain.\n");
            return -1;
        }

        size_t chunk = (remaining > BLOCK_SIZE) ? BLOCK_SIZE : remaining;
        if (fseek(fs->disk, (long)block * BLOCK_SIZE, SEEK_SET) != 0 ||
            fread(buffer, 1, chunk, fs->disk) != chunk) {
            fprintf(stderr, "File cannot be read.\n");
            return -1;
        }

        /* Output bytes, and follow file allocation table link. */
        fwrite(buffer, 1, chunk, stdout);
        remaining -= chunk;
        block = fs->file_allocation_table[block];
    }
    putchar('\n');
    return 0;
}

/*
 * Delete a regular file, releasing its data blocks and metadata entry.
 * Input: filesystem state and file path.
 * Returns: 0 on success, -1 on error.
 */
static int fs_delete(filesystem_t *fs, const char *path)
{
    /* DID: Resolved and validate the regular file, release every block in its file allocation table
     * chain, clear its metadata slot and persist the changes.*/
    int id = resolve_path(fs, path);
    if (id == -1 || fs->entries[id].type != TYPE_FILE) {
        fprintf(stderr, "File not found or invalid path.\n");
        return -1;
    }

    /* Return the chain th the free pool */
    free_data_blocks(fs, fs->entries[id].first_block);
    memset(&fs->entries[id], 0, sizeof(file_entry_t));
    return save_metadata(fs);
}

/*
 * Create a new empty directory at path.
 * Input: filesystem state and directory path.
 * Returns: 0 on success, -1 on invalid path, duplicate name, or full table.
 */
static int fs_mkdir(filesystem_t *fs, const char *path)
{
    /* DID: Reused create_entry with TYPE_DIR to create an enpty directory
     * with a parent ID and no data blocks. */
    return create_entry(fs, path, TYPE_DIR);
}

/*
 * Remove an empty directory (never root or the current working directory).
 * Input: filesystem state and directory path.
 * Returns: 0 on success, -1 on error.
 */
static int fs_rmdir(filesystem_t *fs, const char *path)
{
    /* DID: Resolve the directory, reject root, the current directory and nonempty directories,
     * then clear its metadata and save the result. */
    int id = resolve_path(fs, path);
    if (id == -1 || fs->entries[id].type != TYPE_DIR) {
        fprintf(stderr, "Directory not found or invalid path.\n");
        return -1;
    }

    /* Index 0 cannot be removed */
    if (id == 0) {
        fprintf(stderr, "Cannot remove root directory.\n");
        return -1;
    }

    /* Prevent cwd from pointing at an unused metadata slot. */
    if (id == fs->cwd) {
        fprintf(stderr, "Cannot remove cwd.\n");
        return -1;
    }

    /* Non empty directories can be removed. */
    if (count_children(fs, id) > 0) {
        fprintf(stderr, "Directory not empty.\n");
        return -1;
    }

    /* Clear the directory slot. */
    memset(&fs->entries[id], 0, sizeof(file_entry_t));
    return save_metadata(fs);
}

/*
 * Change the current working directory to the directory at path.
 * Input: filesystem state and directory path.
 * Returns: 0 on success, -1 on invalid path or non-directory target.
 */
static int fs_cd(filesystem_t *fs, const char *path)
{
    /* DID: Used the shared path resolver to find a directory and update 
     * cwd only after validating its type. */
    int id = resolve_path(fs, path);
    if (id == -1 || fs->entries[id].type != TYPE_DIR) {
        fprintf(stderr, "Directory not found or invalid path.\n");
        return -1;
    }

    fs->cwd = id;
    return 0;
}

/*
 * Print the absolute path of the current working directory using parent links.
 * Input: filesystem state.
 * Side effect: prints the current path to stdout, or an error to stderr.
 */
static void fs_pwd(const filesystem_t *fs)
{
    /* Changed pwd from printing a stroed string to reconstructing the path from 
     * parent IDs. Only if disk is formatted. */
    if (!is_formatted(fs)) {
        fprintf(stderr, "File system is not formatted.\n");
        return;
    }

    /* USe an array as a stacl to hold old IDs when working toward root. */
    int parents[MAX_ENTRIES];
    int count = 0;
    int current = fs->cwd;

    /* Collect the IDs upward, bounded by the metadata table size*/
    while (current != 0 && count < MAX_ENTRIES) {
        parents[count++] = current;
        current = fs->entries[current].parent_id;
    }

    /* Print root first, then traverse the collected IDs in reverse to prodice the 
     * absolute path. */
    putchar('/');
    for (int i = count - 1; i >= 0; i--) {
        printf("%s", fs->entries[parents[i]].name);
        if (i > 0) {
            putchar('/');
        }
    }
    putchar('\n');
}

/*
 * List all direct children of the current working directory.
 * Input: filesystem state.
 * Returns: 0 on success, -1 if unformatted.
 */
static int fs_ls(const filesystem_t *fs)
{
    /* DID: Scan occupied metadata entries whose parent is cwd and display each name and
     * type, including byte size for files.*/
    if (!is_formatted(fs)) {
        fprintf(stderr, "File system is not formatted.\n");
        return -1;
    }

    for (int i = 1; i < MAX_ENTRIES; i++) {
        if (fs->entries[i].type == TYPE_UNUSED ||
            fs->entries[i].parent_id != fs->cwd) {
            continue;
        }

        if (fs->entries[i].type == TYPE_DIR) {
            printf("%s DIR\n", fs->entries[i].name);
        } else {
            printf("%s FILE %u bytes\n",
                   fs->entries[i].name, fs->entries[i].size);
        }
    }
    return 0;
}

/*
 * Display metadata information for a file or directory at path.
 * Input: filesystem state and target path.
 * Returns: 0 on success, -1 on invalid or missing path.
 */
static int fs_stat(filesystem_t *fs, const char *path)
{
    /* DID: Resolve the target and print its name and type, use file allocation table chain
     * count to gather files or direct child count for directories. */
    int id = resolve_path(fs, path);
    if (id == -1) {
        fprintf(stderr, "Entry not found or invalid path.\n");
        return -1;
    }

    printf("Name: %s\n", fs->entries[id].name);

    if (fs->entries[id].type == TYPE_FILE) {
        printf("Type: FILE\n");
        printf("Size: %u bytes\n", fs->entries[id].size);
        printf("Data blocks: %zu\n",
               count_file_blocks(fs, fs->entries[id].first_block));
    } else {
        printf("Type: DIR\n");
        printf("Direct children: %d\n", count_children(fs, id));
    }
    return 0;
}

/*
 * Display block usage statistics for the virtual disk.
 * Reserved metadata blocks count toward used blocks (used + free == NUM_BLOCKS).
 * Input: filesystem state.
 * Returns: 0 on success, -1 if unformatted.
 */
static int fs_df(const filesystem_t *fs)
{
    /* DID: Count the free data blocks and subtract them from total blocks to obtain
     * used blocks, including metadata to then print all requested disk statistics. */
    if (!is_formatted(fs)) {
        fprintf(stderr, "File system is not formatted.\n");
        return -1;
    }

    int free_blocks = (int)count_free_blocks(fs);
    int used_blocks = NUM_BLOCKS - free_blocks;

    printf("Total blocks: %d\n", NUM_BLOCKS);
    printf("Used blocks: %d\n", used_blocks);
    printf("Free blocks: %d\n", free_blocks);
    printf("Metadata-reserved blocks: %u\n", fs->superblock.data_start);
    printf("Block size: %d bytes\n", BLOCK_SIZE);
    return 0;
}

/* ---------- Command interpreter ---------- */

static int require_arg(const char *cmd, const char *arg)
{
    if (arg == NULL || *arg == '\0') {
        fprintf(stderr, "Usage error: %s requires an argument.\n", cmd);
        return 0;
    }
    return 1;
}

/* Reject extra arguments before calling an operation. */
static int no_extra_args(const char *cmd, char *cursor)
{
    if (*skip_spaces(cursor) != '\0') {
        fprintf(stderr, "Usage error: unexpected arguments for %s.\n", cmd);
        return 0;
    }
    return 1;
}

/* Remove only the enclosing quotes; the returned content may be empty. */
static char *quoted_content(const char *cmd, char *cursor)
{
    char *content = skip_spaces(cursor);
    size_t length = strlen(content);
    while (length > 0 && isspace((unsigned char)content[length - 1])) {
        --length;
    }
    if (length < 2 || content[0] != '"' || content[length - 1] != '"') {
        fprintf(stderr, "Usage: %s <path> \"<content>\"\n", cmd);
        return NULL;
    }
    content[length - 1] = '\0';
    return content + 1;
}

static void execute_command(filesystem_t *fs, char *line, int *running)
{
    char *cursor = line;
    char *cmd = next_token(&cursor);
    char *arg;

    if (cmd == NULL) {
        return;
    }

    if (strcmp(cmd, "format") == 0) {
        if (no_extra_args(cmd, cursor)) fs_format(fs);
    } else if (strcmp(cmd, "create") == 0) {
        arg = next_token(&cursor);
        if (require_arg(cmd, arg) && no_extra_args(cmd, cursor)) fs_create(fs, arg);
    } else if (strcmp(cmd, "write") == 0) {
        arg = next_token(&cursor);
        if (require_arg(cmd, arg)) {
            char *content = quoted_content(cmd, cursor);
            if (content != NULL) fs_write(fs, arg, content);
        }
    } else if (strcmp(cmd, "append") == 0) {
        arg = next_token(&cursor);
        if (require_arg(cmd, arg)) {
            char *content = quoted_content(cmd, cursor);
            if (content != NULL) fs_append(fs, arg, content);
        }
    } else if (strcmp(cmd, "read") == 0) {
        arg = next_token(&cursor);
        if (require_arg(cmd, arg) && no_extra_args(cmd, cursor)) fs_read(fs, arg);
    } else if (strcmp(cmd, "delete") == 0) {
        arg = next_token(&cursor);
        if (require_arg(cmd, arg) && no_extra_args(cmd, cursor)) fs_delete(fs, arg);
    } else if (strcmp(cmd, "mkdir") == 0) {
        arg = next_token(&cursor);
        if (require_arg(cmd, arg) && no_extra_args(cmd, cursor)) fs_mkdir(fs, arg);
    } else if (strcmp(cmd, "rmdir") == 0) {
        arg = next_token(&cursor);
        if (require_arg(cmd, arg) && no_extra_args(cmd, cursor)) fs_rmdir(fs, arg);
    } else if (strcmp(cmd, "cd") == 0) {
        arg = next_token(&cursor);
        if (require_arg(cmd, arg) && no_extra_args(cmd, cursor)) fs_cd(fs, arg);
    } else if (strcmp(cmd, "pwd") == 0) {
        if (no_extra_args(cmd, cursor)) fs_pwd(fs);
    } else if (strcmp(cmd, "ls") == 0) {
        if (no_extra_args(cmd, cursor)) fs_ls(fs);
    } else if (strcmp(cmd, "stat") == 0) {
        arg = next_token(&cursor);
        if (require_arg(cmd, arg) && no_extra_args(cmd, cursor)) fs_stat(fs, arg);
    } else if (strcmp(cmd, "df") == 0) {
        if (no_extra_args(cmd, cursor)) fs_df(fs);
    } else if (strcmp(cmd, "exit") == 0) {
        if (no_extra_args(cmd, cursor)) *running = 0;
    } else {
        fprintf(stderr, "Unknown command: %s\n", cmd);
    }
}

int main(void)
{
    filesystem_t fs;
    char *line = NULL;
    size_t line_capacity = 0;
    int running = 1;

    memset(&fs, 0, sizeof(fs));
    fs.cwd = 0;

    if (open_virtual_disk(&fs) != 0) {
        fprintf(stderr, "Failed to initialize the virtual disk.\n");
        return EXIT_FAILURE;
    }

    printf("Mini File System Simulator\n");
    print_commands();

    while (running) {
        printf("minifs> ");
        fflush(stdout);

        /* Read a whole command; no assignment-specific line limit is imposed. */
        if (getline(&line, &line_capacity, stdin) == -1) {
            if (ferror(stdin) || !feof(stdin)) {
                perror("command input");
                free(line);
                close_virtual_disk(&fs);
                return EXIT_FAILURE;
            }
            putchar('\n');
            break;
        }

        trim_newline(line);
        execute_command(&fs, line, &running);
    }

    free(line);
    close_virtual_disk(&fs);
    return EXIT_SUCCESS;
}
