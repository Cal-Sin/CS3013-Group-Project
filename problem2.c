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
    int fat[NUM_BLOCKS]; // Array of 4096 block allocation entries. 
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
 */
static int is_formatted(const filesystem_t *fs)
{
    return fs->disk != NULL && fs->superblock.magic == MAGIC;
}

/*
 * Safely close the virtual disk file stream if it is open.
 * Input: pointer to filesystem state.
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
 * Layout: block 0 is superblock, blocks 1 - 64 is File_Allocation_Table and blocks 65 - 88 is entries.
 * Input: pointer to filesystem state.
 */
static int save_metadata(filesystem_t *fs)
{
    fseek(fs->disk, 0, SEEK_SET);
    fwrite(&fs->superblock, sizeof(fs->superblock), 1, fs->disk);

    fseek(fs->disk, BLOCK_SIZE, SEEK_SET);
    fwrite(fs->fat, sizeof(fs->fat), 1, fs->disk);
    fwrite(fs->entries, sizeof(fs->entries), 1, fs->disk);

    return fflush(fs->disk) == 0 ? 0 : -1;
}

/*
 * Open an existing virtual_disk.bin and load its superblock, file allocation table, and metadata.
 * Input: pointer to filesystem state.
 */
static int open_virtual_disk(filesystem_t *fs)
{
    fs->disk = fopen(DISK_FILE, "r+b");

    if (fs->disk == NULL) {
        if (errno != ENOENT) {
            perror(DISK_FILE);
            return -1;
        }
        return 0;
    }

    /* DID: Load the superblock and validate its identifying fields, then reload the
     * file allocation table instead of formatting on restart .*/
    if (fread(&fs->superblock, sizeof(fs->superblock), 1, fs->disk) != 1 ||
        fs->superblock.magic != MAGIC) 
    {
        fprintf(stderr, "Invalid virtual disk \n");
        fs->superblock.magic = 0;
        close_virtual_disk(fs);
        return 0;
    }
    fseek(fs->disk, BLOCK_SIZE, SEEK_SET);
    fread(fs->fat, sizeof(fs->fat), 1, fs->disk); 
    fread(fs->entries, sizeof(fs->entries), 1, fs->disk);
    fs->cwd = 0; 
    return 0;
}

/* ---------- Internal metadata & allocation helpers ---------- */

/*
 * Find a direct child entry by name under a given parent directory.
 * Input: filesystem state, parent metadata index, and target entry name.
 */
static int find_child(const filesystem_t *fs, int parent_id, const char *name)
{
    for (int i = 1; i < MAX_ENTRIES; i++) 
    {
        if (fs->entries[i].type != TYPE_UNUSED &&
            fs->entries[i].parent_id == parent_id &&
            strcmp(fs->entries[i].name, name) == 0) 
            return i;
    }
    return -1; 
}

/*
 * Resolve a path slice of length len into its metadata-table index.
 * Input: filesystem state, path string, and number of characters to inspect.
 */
static int resolve_path_length(const filesystem_t *fs, const char *path, size_t len)
{
    if (len == 0)
        return -1;
    int current = (path[0] == '/') ? 0 : fs->cwd;
    size_t position = 0;
    while (position < len) 
    {
        while (position < len && path[position] == '/') 
        {
            position++;
        }
        if (position >= len) 
        {
            break;
        }

        size_t start = position;
        while (position < len && path[position] != '/') 
        {
            position++;
        }
        size_t component_length = position - start;

        if (fs->entries[current].type != TYPE_DIR) 
        {
            return -1;
        }

        if (component_length == 1 && path[start] == '.') 
        {
            continue;
        }
        if (component_length == 2 && path[start] == '.' && path[start + 1] == '.') 
        {
            current = fs->entries[current].parent_id;
            continue;
        }
        if (component_length > MAX_NAME_LEN) 
        {
            return -1;
        }
        char comp[MAX_NAME_LEN + 1];
        memcpy(comp, path + start, component_length);
        comp[component_length] = '\0';

        current = find_child(fs, current, comp);
        if (current == -1) 
        {
            return -1;
        }
    }

    if (path[len - 1] == '/' && fs->entries[current].type != TYPE_DIR) 
    {
        return -1;
    }
    return current;
}

/*
 * Resolve a NUL-terminated path into its metadata-table index.
 * Input: filesystem state and path string.
 * Returns: metadata index 
 */
static int resolve_path(const filesystem_t *fs, const char *path)
{
    return resolve_path_length(fs, path, strlen(path));
}

/*
 * Resolve the parent directory of a target path and validate its leaf name.
 * Input: filesystem state, target path, and output buffer of size MAX_NAME_LEN + 1.
 * Returns: parent directory's metadata index
 */
static int get_parent(const filesystem_t *fs, const char *path, char *name)
{
    const char *slash = strrchr(path, '/'); /* Find last slash to treat last component as new entry name */
    const char *entry_name = slash ? slash + 1 : path;
    int parent = fs->cwd;

    if (slash == path){
        parent = 0;
    } else if (slash) {
        parent = resolve_path_length(fs, path, slash - path);
    }
    if (strlen(entry_name) > MAX_NAME_LEN || entry_name[0] == '\0' ||
        strcmp(entry_name, ".") == 0 || strcmp(entry_name, "..") == 0){
        return -1;
    }
    if (parent == -1 || fs->entries[parent].type != TYPE_DIR){
        return -1;
    }
    strcpy(name, entry_name);
    return parent;
}

/*
 * Create a new file or directory entry in the metadata table and persist it.
 * Input: filesystem state, target path, and entry type (TYPE_FILE or TYPE_DIR).
 */
static int new_entry(filesystem_t *fs, const char *path, uint8_t type)
{
    char name[MAX_NAME_LEN + 1];
    int parent = get_parent(fs, path, name);

    if (parent == -1) 
    {
        fprintf(stderr, "Invalid path or file system formatting.\n");
        return -1;
    }
    if (find_child(fs, parent, name) != -1) 
    {
        fprintf(stderr, "Already exists.\n");
        return -1;
    }

    for (int i = 1; i < MAX_ENTRIES; i++) 
    {
        if (fs->entries[i].type == TYPE_UNUSED) 
        {
            strcpy(fs->entries[i].name, name);
            fs->entries[i].parent_id = parent;
            fs->entries[i].size = 0;
            fs->entries[i].type = type;
            fs->entries[i].first_block = END_BLOCK;
            return save_metadata(fs);
        }
    }
    fprintf(stderr, "Metadata table is full.\n");
    return -1;
}

/*
 * Count the number of unallocated data blocks in the file allocation table .
 * Input: filesystem state.
 */
static size_t count_free_blocks(const filesystem_t *fs)
{
    size_t free_count = 0;
    for (int i = (int)fs->superblock.data_start; i < NUM_BLOCKS; i++) 
    {
        if (fs->fat[i] == FREE_BLOCK) 
        {
            free_count++;
        }
    }
    return free_count;
}

/*
 * Count the number of blocks in a file's file allocation table chain.
 * Input: filesystem state and starting block index.
 */
static size_t chain_length(const filesystem_t *fs, int block)
{
    size_t count = 0;
    while (block >= 0 && block < NUM_BLOCKS) 
    {
        count++;
        block = fs->fat[block];
    }
    return count;
}

/*
 * Count the direct children of a directory.
 * Input: filesystem state and directory metadata index.
 */
static int count_child(const filesystem_t *fs, int dir_id)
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
 */
static void free_chain(filesystem_t *fs, int block)
{
    while (block >= 0 && block < NUM_BLOCKS) 
    {
        /* Save the next link before overwriting it */
        int next = fs->fat[block];
        fs->fat[block] = FREE_BLOCK;
        block = next;
    }
}

/*
 * Append length bytes to a file.
 * Input: filesystem state, file metadata index, byte buffer, and byte count.
 */
static int append_data(filesystem_t *fs, int id, const char *data, size_t length)
{
    int last = fs->entries[id].first_block;
    if (last != END_BLOCK) {
        while (fs->fat[last] != END_BLOCK) 
        {
            last = fs->fat[last];
        }
    }
    size_t written = 0;
    size_t offset = fs->entries[id].size % BLOCK_SIZE;
    if (last != END_BLOCK && offset != 0 && length != 0) 
    {
        size_t chunk = BLOCK_SIZE - offset;
        if (chunk > length) {
            chunk = length;
        }
        fseek(fs->disk, (long)last * BLOCK_SIZE + (long)offset, SEEK_SET);
        fwrite(data, 1, chunk, fs->disk); 
        written += chunk;
    }

   
    for (int i = (int)fs->superblock.data_start;
         i < NUM_BLOCKS && written < length; i++) 
    {
        if (fs->fat[i] != FREE_BLOCK) {
            continue;
        }

        fs->fat[i] = END_BLOCK;
        if (last == END_BLOCK) {
            fs->entries[id].first_block = i;
        } else {
            fs->fat[last] = i;
        }

        size_t chunk = length - written;
        if (chunk > BLOCK_SIZE) {
            chunk = BLOCK_SIZE;
        }
        fseek(fs->disk, (long)i * BLOCK_SIZE, SEEK_SET);
        fwrite(data + written, 1, chunk, fs->disk);
          
        written += chunk;
        last = i;
    }
    fs->entries[id].size += (uint32_t)length;
    return 0;
}

/* ---------- File-system operations ---------- */

/*
 * Format virtual_disk.bin as a fresh 1 MiB file system with an empty root '/'.
 * Input: pointer to filesystem state.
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

    if (fseek(fs->disk, DISK_SIZE - 1, SEEK_SET) != 0 ||
        fputc(0, fs->disk) == EOF) 
    {
        perror("format");
        close_virtual_disk(fs);
        return -1;
    }

    fs->superblock.magic = MAGIC;
    fs->superblock.block_size = BLOCK_SIZE;
    fs->superblock.total_blocks = NUM_BLOCKS;
    fs->superblock.data_start =
        (uint32_t)(1 + BLOCKS_FOR(sizeof(fs->fat)) + BLOCKS_FOR(sizeof(fs->entries)));

    for (int i = 0; i < NUM_BLOCKS; i++) {
        fs->fat[i] = (i < (int)fs->superblock.data_start) ? RESERVED : FREE_BLOCK;
    }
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
 */
static int fs_create(filesystem_t *fs, const char *path)
{
    /* DID: Reused new_entry with TYPE_FILE to validate the parent and name */
    return new_entry(fs, path, TYPE_FILE);
}

/*
 * Replace the contents of an existing regular file with content.
 * Validates disk space before modifying any blocks or metadata.
 * Input: filesystem state, file path, and new content string.
 */
static int fs_write(filesystem_t *fs, const char *path, const char *content)
{
    int id = resolve_path(fs, path);
    if (id < 0 || fs->entries[id].type != TYPE_FILE)
    {
        fprintf(stderr, "File not found or invalid path.\n");
        return -1;
    }
    size_t size = strlen(content);

    size_t available = count_free_blocks(fs) +
                       chain_length(fs, fs->entries[id].first_block);

    if (BLOCKS_FOR(size) > available)
    {
        fprintf(stderr, "Not enough disk space.\n");
        return -1;
    }

    free_chain(fs, fs->entries[id].first_block);
    fs->entries[id].first_block = END_BLOCK;
    fs->entries[id].size = 0;

    if (append_data(fs, id, content, size) != 0){
        return -1;
    }
    return save_metadata(fs);
}

/*
 * Append content to the end of an existing regular file.
 * Reuses free space in the final block before allocating new blocks.
 * Input: filesystem state, file path, and content string to append.
 */
static int fs_append(filesystem_t *fs, const char *path, const char *content)
{
    /* DID: Check additional capacity and reuse append_data. */
    int id = resolve_path(fs, path);

    if (id < 0 || fs->entries[id].type != TYPE_FILE)
    {
        fprintf(stderr, "File not found or invalid path.\n");
        return -1;
    }

    size_t added = strlen(content);
    size_t old_size = fs->entries[id].size;
    size_t needed = BLOCKS_FOR(old_size + added) - BLOCKS_FOR(old_size);

    if (needed > count_free_blocks(fs))
    {
        fprintf(stderr, "Not enough disk space.\n");
        return -1;
    }

    if (append_data(fs, id, content, added) != 0)
        return -1;

    return save_metadata(fs);
}

/*
 * Read and print the full contents of a regular file from its file allocation table block chain.
 * Input: filesystem state and file path.
 */
static int fs_read(filesystem_t *fs, const char *path)
{
    /* DID: Follow the file allocation table chain and read the recorded file size */
    int id = resolve_path(fs, path);
    if (id == -1 || fs->entries[id].type != TYPE_FILE) {
        fprintf(stderr, "File not found or invalid path.\n");
        return -1;
    }

    int block = fs->entries[id].first_block;
    size_t remaining = fs->entries[id].size;
    char buffer[BLOCK_SIZE];

    while (remaining > 0) {
        size_t chunk = remaining > BLOCK_SIZE ? BLOCK_SIZE : remaining;

        fseek(fs->disk, (long)block * BLOCK_SIZE, SEEK_SET);
        fread(buffer, 1, chunk, fs->disk);
        fwrite(buffer, 1, chunk, stdout);

        remaining -= chunk;
        block = fs->fat[block];
    }
    putchar('\n');
    return 0;
}

/*
 * Delete a regular file, releasing its data blocks and metadata entry.
 * Input: filesystem state and file path.

 */
static int fs_delete(filesystem_t *fs, const char *path)
{
    /* DID: Release the file allocation table chain and clear the metadata entry */ 
    int id = resolve_path(fs, path);
    if (id == -1 || fs->entries[id].type != TYPE_FILE) {
        fprintf(stderr, "File not found or invalid path.\n");
        return -1;
    }

    free_chain(fs, fs->entries[id].first_block);
    memset(&fs->entries[id], 0, sizeof(file_entry_t));
    return save_metadata(fs);
}

/*
 * Create a new empty directory at path.
 * Input: filesystem state and directory path.
 */
static int fs_mkdir(filesystem_t *fs, const char *path)
{
    /* DID: Reused new_entry with TYPE_DIR */
    return new_entry(fs, path, TYPE_DIR);
}


/*
 * Change the current working directory to the directory at path.
 * Input: filesystem state and directory path.
 */
static int fs_cd(filesystem_t *fs, const char *path)
{
    /* DID: Resolve the directory and update cwd. */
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
 */
static void fs_pwd(const filesystem_t *fs)
{
    /* DID: Reconstruct the path using parent IDs */
    int parents[MAX_ENTRIES];
    int count = 0;
    int current = fs->cwd;

    while (current != 0) {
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
 * Remove an empty directory (never root or the current working directory).
 * Input: filesystem state and directory path.
 */
static int fs_rmdir(filesystem_t *fs, const char *path)
{
    /* DID: Validate directory before removing its metadata */
    int id = resolve_path(fs, path);
    if (id == -1 || fs->entries[id].type != TYPE_DIR) {
        fprintf(stderr, "Directory not found or invalid path.\n");
        return -1;
    }

    if (id == 0) {
        fprintf(stderr, "Cannot remove root directory.\n");
        return -1;
    }

    if (id == fs->cwd) {
        fprintf(stderr, "cwd cannot be removed.\n");
        return -1;
    }

    if (count_child(fs, id) > 0) {
        fprintf(stderr, "Directory not empty.\n");
        return -1;
    }
    memset(&fs->entries[id], 0, sizeof(file_entry_t));
    return save_metadata(fs);
}

/*
 * List all direct children of the current working directory.
 * Input: filesystem state.
 */
static int fs_ls(const filesystem_t *fs)
{
    /* DID: Display entries whos parent is cwd */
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
 */
static int fs_stat(filesystem_t *fs, const char *path)
{
    /* DID: Resolve the entry and display its metadata */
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
               chain_length(fs, fs->entries[id].first_block));
    } else {
        printf("Type: DIR\n");
        printf("Direct children: %d\n", count_child(fs, id));
    }
    return 0;
}

/*
 * Display virtual disk block usage.
 * Input: filesystem state.
 */
static int fs_df(const filesystem_t *fs)
{
    /* DID: Calculate used and free blocks including metadata */
    int free_blocks = count_free_blocks(fs);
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

    /* Perform formatting validation */
    if (strcmp(cmd, "format") != 0 && strcmp(cmd, "exit") != 0 && !is_formatted(fs))
    {
        fprintf(stderr, "File system is not formatted.\n");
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
