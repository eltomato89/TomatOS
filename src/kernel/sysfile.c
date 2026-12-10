/* TomatOS - files and directories as descriptors
*  Desc: open, stat, mkdir, rmdir, unlink, rename, chdir, and the kfile
*        kinds KF_FILE and KF_DIR on top of the FAT driver's open nodes.
*
*  Not written yet: every call answers -TOS_ENOSYS until the FAT driver has
*  open nodes, real error codes and long file names (stream A of v0.8, see
*  docs/posix-milestone.md).
*/
#include <system.h>
#include <proc.h>
#include <sysimpl.h>

int sys_file_open(struct regs *r)   { (void)r; return -TOS_ENOSYS; }
int sys_file_stat(struct regs *r)   { (void)r; return -TOS_ENOSYS; }
int sys_file_mkdir(struct regs *r)  { (void)r; return -TOS_ENOSYS; }
int sys_file_rmdir(struct regs *r)  { (void)r; return -TOS_ENOSYS; }
int sys_file_unlink(struct regs *r) { (void)r; return -TOS_ENOSYS; }
int sys_file_rename(struct regs *r) { (void)r; return -TOS_ENOSYS; }
int sys_file_chdir(struct regs *r)  { (void)r; return -TOS_ENOSYS; }
