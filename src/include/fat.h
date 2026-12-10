/* TomatOS - FAT12/FAT16/FAT32 filesystem
*  Desc: Directories, files and long names on a real disk, for the shell, the
*        program loader and the POSIX descriptors in sysfile.c.
*
*  Three formats rather than one, and that is not indecision. FAT12 carries the
*  floppy path, the boot image is FAT16 by construction (see the geometry block
*  in the Makefile, which argues the cluster-count boundaries at length), and
*  FAT32 is what any USB stick larger than 2 GB actually is -- so without it
*  the mass storage driver could only read media this kernel formatted itself.
*
*  Writing is the first thing in this kernel that can DESTROY data. Everything
*  before it was additive: a wrong packet is dropped, a wrong pixel is
*  overwritten, a wrong page faults. A wrong sector write takes a file with it,
*  and on real hardware it takes somebody's file. That shapes what is here --
*  see the notes on the write functions, and the ordering rules at the top of
*  fat.c, which are the difference between a filesystem another operating
*  system will still mount and one it will offer to repair.
*
*  Names are UTF-8 on this side and VFAT long names on the disk, up to 255
*  bytes a component. Lookups ignore case, as FAT always has; a new name keeps
*  the case it was given. Every name also has an 8.3 form, generated where it
*  needs one (README~1.TXT), and a lookup finds a file by either.
*
*  Errors are negative TOS_E* values from <tomatos/abi.h>, the numbers a
*  program sees from errno; fat_last_error() has a sentence for the shell.
*/
#ifndef __FAT_H
#define __FAT_H

#include "typedefs.h"

#define FAT_NAME_MAX  13   /* 8 + '.' + 3 + NUL */

typedef struct
{
    char     name[FAT_NAME_MAX];  /* the 8.3 name, as on the disk; see below */
    uint32_t size;              /* bytes; 0 for a directory */
    uint32_t first_cluster;
    int      is_dir;
    uint32_t ino;               /* the same number stat() reports */
} fat_dirent;

/* Reads the boot sector of the given device and works out the layout.
*  Returns 0 on success, negative if it holds nothing recognisable -- or
*  -TOS_EBUSY, and the old volume stays mounted, while a file on it is open.
*
*  "drive" is a BLOCK DEVICE number now, not an ATA drive -- see blockdev.h.
*  The numbers 0..3 still mean exactly the ATA drives they always did, so
*  nothing that mounted drive 0 has to change; what is new is that 4 and up can
*  be a USB stick, and this file no longer knows the difference. */
extern int fat_mount(int drive);

extern int fat_mounted(void);

/* "FAT12", "FAT16" or "FAT32", or "" when nothing is mounted. */
extern const char *fat_type(void);

/* Volume label from the boot sector, or "" if it has none. */
extern const char *fat_label(void);

/* Volume size, in KIBIBYTES rather than bytes.
*
*  Bytes in 32 bits stop at 4 GB, which was survivable while a volume was a
*  32 MB image or a floppy and is not once a USB stick is in the picture: FAT32
*  exists precisely for media above the 2 GB FAT16 ceiling, so a byte count
*  could not describe the volumes the format is for. Kibibytes carry 4 TB in
*  the same 32 bits, past what a 32-bit LBA can address at all.
*
*  Renamed rather than quietly re-scaled. A function that keeps its name and
*  changes its unit breaks every caller silently, and two of them -- the
*  legacy SYS_FWRITE and SYS_TRUNCATE, retired in v0.8 -- compared a byte
*  offset against this: exactly the arithmetic that would have gone wrong
*  without a word from the compiler.
*
*  Rounded DOWN, both of them. A free count that rounds up says there is room
*  for a file that will not fit. */
extern uint32_t fat_total_kib(void);
extern uint32_t fat_free_kib(void);
extern uint32_t fat_cluster_bytes(void);

/* Entry number index of a directory, "" or "/" meaning the root.
*  Returns 0 when it filled out, 1 when there are no more entries, and a
*  negative value on error. Deleted, long name and volume label entries are
*  skipped, so indices are dense; "." and ".." are included where the disk
*  has them, which is every directory but the root.
*
*  out->name is the 8.3 name and nothing else, eleven bytes at most, which is
*  what this struct always held. fat_readdir_name() adds the name to SHOW:
*  the long name as UTF-8 when the entry has one and it fits into max bytes,
*  the 8.3 name otherwise. Either one finds the file again.
*
*  A loop over 0, 1, 2 ... costs one pass over the directory, not one per
*  index: the place after the last answer is remembered. */
extern int fat_readdir(const char *path, int index, fat_dirent *out);
extern int fat_readdir_name(const char *path, int index, fat_dirent *out,
                            char *name, uint32_t max);

/* Size of a file in bytes. Returns 0 on success. */
extern int fat_size(const char *path, uint32_t *size);

/* Reads at most len bytes from offset. Returns the number of bytes read, or
*  negative on error. A short result means end of file. */
extern int fat_read(const char *path, uint32_t offset, uint32_t len, void *buf);

/* What stat() reports, in FAT's terms. The times are seconds since 1970 UTC,
*  converted from the local time FAT stores; 0 where the disk has none. */
typedef struct
{
    uint32_t ino;               /* where the entry sits; 1 for the root */
    uint32_t size;              /* bytes; a directory's allocated length */
    uint32_t blocks;            /* 512 byte sectors allocated */
    uint32_t blksize;           /* the cluster size */
    int      is_dir;
    int      read_only;         /* the read only attribute */
    int64_t  mtime;
    int64_t  atime;             /* a date only: midnight of that day */
    int64_t  ctime;             /* the creation time - see fat.c */
    uint32_t ctime_nsec;
} fat_stat;

extern int fat_stat_path(const char *path, fat_stat *st);

extern const char *fat_last_error(void);

/* ---------------------------------------------------------------------------
*  Writing
*
*  Non-zero when the mounted volume can be written to at all: something is
*  mounted, the drive answered an identify, and the geometry left room to write
*  back. A caller checks this before offering to save anything, because failing
*  after the user has typed a filename is a worse answer than saying so first. */
extern int fat_writable(void);

/* Creates an empty file. Fails with -TOS_EEXIST if it exists -- overwriting
*  is a decision the caller has to make deliberately, with fat_truncate() or
*  fat_delete().
*
*  Any name Windows would accept is accepted: up to 255 bytes of UTF-8,
*  none of the characters "*:<>?\| or control characters, not ending in a dot
*  or a space. Refused rather than mangled, because a file the caller cannot
*  name again is worse than a file that was not created. */
extern int fat_create(const char *path);

/* Writes len bytes at offset, growing the file and its cluster chain as
*  needed. Writing past the end zero-fills the gap, which is what every
*  filesystem does and what a caller seeking forward expects.
*
*  Returns the number of bytes written -- which can be short when the volume
*  fills up, and a caller has to look at the number rather than assume. 0
*  when nothing landed. A partial write leaves a consistent filesystem: the
*  directory entry and the chain describe exactly the bytes that made it. */
extern int fat_write(const char *path, uint32_t offset, uint32_t len,
                     const void *buf);

/* Sets the file's length. Shrinking releases the clusters past the new end;
*  growing zero-fills. Truncating to 0 is how a caller overwrites a file it
*  did not create. Returns 0 or negative. */
extern int fat_truncate(const char *path, uint32_t size);

/* Removes a file and releases its clusters. Refuses a directory (-TOS_EISDIR,
*  see fat_rmdir()), a read only file (-TOS_EACCES) and a file somebody has
*  open (-TOS_EBUSY). Returns 0 or negative. */
extern int fat_delete(const char *path);

/* Makes an empty directory; removes one that is empty and not open. */
extern int fat_mkdir(const char *path);
extern int fat_rmdir(const char *path);

/* Renames or moves a file or a directory. An existing target is replaced if
*  it is the same kind and, for a directory, empty. Neither may be open
*  (-TOS_EBUSY), and a directory may not move into its own subtree
*  (-TOS_EINVAL). */
extern int fat_rename(const char *from, const char *to);

/* Asks the device to put everything written so far onto the medium. */
extern int fat_flush(void);

/* Bytes actually written to the disk since mount, for a shell that wants to
*  show that something happened. */
extern uint32_t fat_bytes_written(void);

/* ---------------------------------------------------------------------------
*  Open files
*
*  A node is a file or directory somebody holds open. Two opens of one file
*  share a node, and the path-based calls above go through it too, so every
*  caller sees the same size the moment a write lands. A node keeps a cursor
*  into the cluster chain, which is what makes reading or writing a file front
*  to back cost one FAT lookup per cluster.
*
*  While a node is open its file cannot be removed or renamed (-TOS_EBUSY):
*  the node is tied to the place of the directory entry, and that place
*  would go to the next file created. */
typedef struct fat_node fat_node;

#define FAT_OPEN_WRITE   0x01   /* will be written: refuses directories,
                                   read only files and read only volumes */
#define FAT_OPEN_CREATE  0x02   /* create an empty file when there is none */
#define FAT_OPEN_EXCL    0x04   /* with CREATE: fail when there is one */
#define FAT_OPEN_TRUNC   0x08   /* with WRITE: cut a file to length 0 */
#define FAT_OPEN_DIR     0x10   /* must be a directory */

/* Opens path; *out gets a node with one reference. 0 or negative. */
extern int fat_open_node(const char *path, int how, fat_node **out);

/* Gives the reference back. Never fails and may be called from the reaper. */
extern void fat_node_put(fat_node *n);

/* As fat_read(). */
extern int fat_node_read(fat_node *n, uint32_t offset, uint32_t len,
                         void *buf);

/* Writes len bytes at *offset, or at the end with append - *offset then says
*  where that was. Returns the bytes written, or negative when none were. */
extern int fat_node_write(fat_node *n, uint32_t *offset, uint32_t len,
                          const void *buf, int append);

extern int fat_node_truncate(fat_node *n, uint32_t size);
extern int fat_node_stat(fat_node *n, fat_stat *st);
extern uint32_t fat_node_size(fat_node *n);
extern int fat_node_is_dir(fat_node *n);

/* The next name of the directory n at or after entry number *pos, which is
*  advanced past it. "." and ".." are left out. name receives the name to
*  show, as for fat_readdir_name(). Returns 0, 1 at the end, or negative. */
extern int fat_node_readdir(fat_node *n, uint32_t *pos, fat_dirent *out,
                            char *name, uint32_t max);

#endif
