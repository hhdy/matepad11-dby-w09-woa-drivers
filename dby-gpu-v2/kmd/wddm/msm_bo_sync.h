/* msm_bo_sync.h - DBY-W09 GPU v2 Phase 1 WDDM 2.7 MSM Escape / BO / Syncobj Engine */
#ifndef DBY_MSM_BO_SYNC_H
#define DBY_MSM_BO_SYNC_H

#include "dby_escape.h"
#include "msm_drm_k.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DBY_MAX_BOS      1024u
#define DBY_MAX_SYNCOBJS 512u
#define DBY_MAX_QUEUES   64u

typedef struct _DBY_BO_ENTRY {
    __u32 in_use, handle, flink_name, refcount, flags, madv;
    __u64 size, iova, cpu_va, mmap_offset;
    char  name[32];
} DBY_BO_ENTRY;

typedef struct _DBY_SYNCOBJ_ENTRY {
    __u32 in_use, handle, signaled;
    __s32 shared_fd;
    __u64 timeline_point, submitted_point;
} DBY_SYNCOBJ_ENTRY;

typedef struct _DBY_QUEUE_ENTRY {
    __u32 in_use, id, prio, flags, faults;
} DBY_QUEUE_ENTRY;

typedef struct _DBY_MSM_STATE {
    __u32 initialized, next_bo_handle, next_flink_name;
    __u32 next_syncobj_handle, next_syncobj_fd, next_queue_id;
    __u64 next_va_cursor, total_bo_bytes, dontneed_bytes, max_bo_bytes;
    __u32 active_bo_count, stretch_fill;
    __u64 present_serial;
    DBY_BO_ENTRY      bos[DBY_MAX_BOS];
    DBY_SYNCOBJ_ENTRY syncobjs[DBY_MAX_SYNCOBJS];
    DBY_QUEUE_ENTRY   queues[DBY_MAX_QUEUES];
} DBY_MSM_STATE;

typedef struct _DBY_TOPAZ_ALLOC_PARSED {
    __u64 size_aligned;
    __u32 std_type;
    __u32 width, height, pitch, format;
    __u32 bo, bo_offset, kind, flags;
    __u32 rotation;
    __u32 no_copy;
    __u32 is_primary;
    __u32 is_sysmem;
    __u32 compact_vidmm;
} DBY_TOPAZ_ALLOC_PARSED;

void  DbyMsmStateInit(DBY_MSM_STATE *st);
int   DbyMsmHandleEscape(DBY_MSM_STATE *st, struct topazgpu_escape *esc, __u64 now_ns);
int   DbyPresentShouldAccept(__u32 is_redirected_flip, __u32 is_flip, __u32 is_blt,
                             __u32 num_src, __u32 num_dst, __u32 display_ready);
int   DbyParseTopazAlloc(const void *priv, __u32 priv_size, __u64 max_bytes,
                         DBY_TOPAZ_ALLOC_PARSED *out);
__u32 DbyDcvsSelectPerfIndex(__u32 busy_permille, __u32 in_flight, __u32 idle_ms);

#ifdef _KERNEL_MODE
#include <ntddk.h>
BOOLEAN DbyCheckCrashGuardDisabled(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
