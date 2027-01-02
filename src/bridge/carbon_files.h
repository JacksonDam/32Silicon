#ifndef S32_CARBON_FILES_H
#define S32_CARBON_FILES_H

#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <time.h>

enum {
    S32_VOLUME_REFNUM = -100,
    S32_ROOT_PARENT_ID = 1,
    S32_ROOT_ID = 2,
    S32_FIRST_NODE_ID = 16,
    S32_MAC_NAME_MAX = 63,
    S32_VOLUME_NAME_MAX = 27,
};

enum {
    S32_ERR_IO = -36,
    S32_ERR_NAME = -37,
    S32_ERR_EOF = -39,
    S32_ERR_POS = -40,
    S32_ERR_TOO_MANY = -42,
    S32_ERR_NOT_FOUND = -43,
    S32_ERR_LOCKED = -45,
    S32_ERR_BUSY = -47,
    S32_ERR_DUPLICATE = -48,
    S32_ERR_PARAM = -50,
    S32_ERR_REFNUM = -51,
    S32_ERR_PERMISSION = -54,
    S32_ERR_WRITE_PERMISSION = -61,
    S32_ERR_NO_VOLUME = -35,
    S32_ERR_DIR_NOT_FOUND = -120,
    S32_ERR_BAD_MOVE = -122,
    S32_ERR_NOT_A_FILE = -1302,
    S32_ERR_BAD_FSREF = -1401,
};

void s32_canonical(const char *in, char *out, size_t size);
void s32_parent_path(const char *path, char *out, size_t size);
const char *s32_base_name(const char *path);
const char *s32_disk_name(const char *root, char *name, size_t size); /* of a disk mounted outside /Volumes; the last part of any other path */
void s32_join(char *out, size_t size, const char *directory, const char *name);
int16_t s32_errno_oserr(int e);

uint32_t s32_path_hash(const char *path);
uint32_t s32_node_id(const char *canonical_path);
uint32_t s32_path_node(const char *path);
const char *s32_node_path(uint32_t id);
uint32_t s32_parent_node(const char *canonical_path);
void s32_node_moved(const char *from, const char *to);
void s32_copy_begins(int begins); /* 1 before and 0 after a call that starts a file operation */
int s32_rename(const char *from, const char *to);
int16_t s32_delete_path(const char *path, int busy_check);
void s32_set_lock(const char *path, int locked);
void s32_set_dates(const char *path, int which, struct timespec created, struct timespec modified);

const char *s32_fsref_path(uint32_t ref);
uint32_t s32_bad_fsref(uint32_t ref);
void s32_fsref_store(uint32_t ref, const char *path);
void s32_fsref_store_exact(uint32_t ref, const char *path);

struct s32_fork {
    int fd;
    uint32_t node;
    uint8_t resource;
    int8_t permission;
    uint8_t writable;
};

int16_t s32_fork_open(int fd, uint32_t node, int resource, int8_t permission);
int s32_fork_info(int16_t refnum, struct s32_fork *out);
int s32_fork_fd(int16_t refnum);
int16_t s32_fork_close(int16_t refnum);
int16_t s32_fork_at_index(int index);
int s32_node_open_forks(uint32_t node);
int16_t s32_open_fork(const char *path, int resource, int8_t permission, int16_t *refnum);
int s32_fd_writable(int fd);
int s32_open_fork_path(const char *path, int resource, int8_t permission, int *fd);
int16_t s32_set_position(int fd, uint16_t mode, int64_t offset);
int16_t s32_move_mark(int fd, uint16_t mode, int64_t offset);
int16_t s32_position_write(int fd, uint16_t mode, int64_t offset);
int32_t s32_resize_fork(int fd, off_t size);

struct gcall;
void s32_pb_async(uint32_t pb, int32_t (*fn)(uint32_t pb));
void s32_pb_call(struct gcall *c, int32_t (*fn)(uint32_t pb), int async);

int s32_finder_info_read(const char *path, uint8_t info[32]);
int s32_finder_info_write(const char *path, const uint8_t info[32]);
char *s32_mime_for_name(const char *name);
uint32_t s32_type_for_name(const char *name);
void s32_swap_fields(uint8_t *out, const uint8_t *in, const char *sizes);
uint64_t s32_resource_fork_size(const char *path);
int s32_is_locked(const struct stat *st);

uint32_t s32_mac_seconds(time_t t);
time_t s32_unix_seconds(uint32_t mac);
void s32_utc_store(uint8_t *at, struct timespec t);
struct timespec s32_utc_load(const uint8_t *at);

int s32_folder_path(int16_t domain, uint32_t type, int create, char *out, size_t size);
int s32_folder_lookup(int16_t domain, uint32_t type, char *out, size_t size);

struct s32_volume {
    uint8_t mac_name[32];
    uint64_t total_bytes, free_bytes;
    uint32_t block_size;
    time_t created, modified;
    uint64_t files, folders;
    int locked, hfs;
};

/* The mounted volumes: the startup disk and what is mounted in /Volumes. The root folder of each is directory 2 and its parent 1.
   vref 0 is the volume of the default directory. */
int s32_volume_get(int16_t vref, struct s32_volume *v);
int16_t s32_volume_at(uint32_t index); /* from 1; 0 for none */
int16_t s32_other_volume(uint32_t index, int hidden); /* the same without the startup disk */
int16_t s32_default_volume(void);
void s32_volume_name(const char *root, uint8_t out[S32_VOLUME_NAME_MAX + 1]);
int16_t s32_volume_of(const char *canonical_path);
const char *s32_volume_path(int16_t vref);
const char *s32_volumes_folder(void); /* with the slash at its end */
uint32_t s32_dir_id(const char *canonical_path);
uint32_t s32_parent_dir_id(const char *canonical_path);
/* For a caller who named the volume and is told only a directory. In a search of the startup disk the root of another one, in /Volumes,
   is not directory 2: that would be the startup disk's root again. */
uint32_t s32_dir_id_on(int16_t vref, const char *canonical_path);
uint32_t s32_parent_dir_id_on(int16_t vref, const char *canonical_path);
int s32_is_volume_root(const char *canonical_path);
int s32_volume_ok(int16_t vref);
void s32_flush_disks(void);
int16_t s32_allocate(int16_t refnum, uint32_t count_at);
void s32_unicode_name_store(uint32_t out, const char *path);

void s32_mac_name(const char *path, uint8_t out[S32_MAC_NAME_MAX + 1]);
int s32_spec_store(uint32_t spec, const char *path);
int16_t s32_spec_path(uint32_t spec, char *out, size_t size);
int16_t s32_resolve(int16_t vref, int32_t dir, const uint8_t *name, char *out, size_t size);
int16_t s32_resolve_guest(int16_t vref, int32_t dir, uint32_t name, char *out, size_t size);
void s32_pascal_from_guest(uint32_t address, uint8_t out[256]);

uint32_t s32_handle_from_bytes(const void *bytes, uint32_t size);

int s32_alias_file_target(const char *path, char *out, size_t size, int *is_directory);
uint8_t *s32_alias_record(const char *path, const char *from, uint32_t *size);
int s32_alias_record_target(const uint8_t *bytes, uint32_t size, const char *from, char *out, size_t room);
int16_t s32_application_resource_file(void);
uint32_t carbon_get_resource_loaded(uint32_t type, int16_t id);
void s32_res_error_set(int16_t err);
void s32_resource_handle_gone(uint32_t handle);
int s32_flipped_by_program(uint32_t type, int16_t id, void *data, uint32_t length, int native); /* 0 if it installed no CoreEndian flipper */
void s32_flip_as_macos(uint32_t type, int16_t id, void *data, uint32_t length, int native);
uint8_t *s32_resource_stored(uint32_t type, int16_t id, uint32_t *size);
int64_t s32_local_from_unix(int64_t t);
int64_t s32_unix_from_local(int64_t local);
void s32_fill_cat_info(uint32_t pb, const char *path, const struct stat *st);
const char *s32_iterator_path(uint32_t handle);
void s32_fill_catalog(uint32_t info, uint32_t which, const char *path, const struct stat *st);
int s32_resource_fork_read(const char *path, uint32_t type, int16_t *id, uint8_t name[256], uint8_t **bytes,
                           uint32_t *size);
int16_t s32_resource_fork_create(const char *path);
int16_t s32_resource_fork_open(const char *path, int8_t permission, int make_current);
int s32_is_resource_file(int16_t refnum);
int16_t s32_resource_file_close(int16_t refnum);
int16_t s32_resource_file_put(int16_t refnum, uint32_t type, int16_t *id, const uint8_t *name, const void *bytes,
                              uint32_t size, int replace);
int16_t s32_resource_file_remove(int16_t refnum, uint32_t type, int16_t id);
int s32_resource_read(const char *path, int resource_fork, uint32_t type, int16_t id, uint8_t **bytes, uint32_t *size);
uint32_t s32_desktop_icon(uint32_t creator, uint32_t type, uint8_t icon_type, uint8_t *out, uint32_t room);

#endif
